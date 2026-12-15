//
// Created on 2026/12/15.
//

#include "IMcpTransport.h"

#include <cerrno>
#include <cstdint>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include <atomic>
#include <cstdlib>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace sky::mcp {
namespace {

    struct PosixClientConn {
        uint64_t          id = 0;
        int               fd = -1;
        std::atomic<bool> finished{false};
        std::mutex        writeMutex;
        std::thread       readerThread;
    };

    class PosixUdsTransport final : public IMcpTransport {
    public:
        PosixUdsTransport() = default;
        ~PosixUdsTransport() override
        {
            Stop();
        }

        McpStatus Start(const std::string    &inEndpointAddress,
                        size_t                inMaxPayloadBytes,
                        McpTransportCallbacks inCallbacks) override
        {
            if (running.load(std::memory_order_acquire)) {
                return McpStatus::Error(McpErrorCode::CONFLICT_STATE, "transport already running");
            }
            if (inEndpointAddress.empty()) {
                return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "endpoint address is empty");
            }

            sockaddr_un addr{};
            if (inEndpointAddress.size() >= sizeof(addr.sun_path)) {
                return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "unix socket path exceeds sun_path limit");
            }

            if (pipe(wakePipe) != 0) {
                return McpStatus::Error(McpErrorCode::INTERNAL_ERROR, "failed to create wake pipe");
            }

            listenFd = socket(AF_UNIX, SOCK_STREAM, 0);
            if (listenFd < 0) {
                CloseWakePipe();
                return McpStatus::Error(McpErrorCode::INTERNAL_ERROR, "socket(AF_UNIX) failed");
            }

            unlink(inEndpointAddress.c_str());
            addr.sun_family = AF_UNIX;
            std::memcpy(addr.sun_path, inEndpointAddress.data(), inEndpointAddress.size() + 1);

            if (bind(listenFd, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) != 0) {
                close(listenFd);
                listenFd = -1;
                CloseWakePipe();
                return McpStatus::Error(McpErrorCode::INTERNAL_ERROR, "bind(AF_UNIX) failed");
            }

            if (chmod(inEndpointAddress.c_str(), 0600) != 0) {
                close(listenFd);
                listenFd = -1;
                unlink(inEndpointAddress.c_str());
                CloseWakePipe();
                return McpStatus::Error(McpErrorCode::INTERNAL_ERROR, "chmod(0600) on socket failed");
            }

            if (listen(listenFd, 8) != 0) {
                close(listenFd);
                listenFd = -1;
                unlink(inEndpointAddress.c_str());
                CloseWakePipe();
                return McpStatus::Error(McpErrorCode::INTERNAL_ERROR, "listen(AF_UNIX) failed");
            }

            endpointAddress = inEndpointAddress;
            maxPayloadBytes = inMaxPayloadBytes;
            callbacks       = std::move(inCallbacks);

            running.store(true, std::memory_order_release);
            acceptThread = std::thread([this]() { AcceptLoop(); });
            return McpStatus::Success();
        }

        void Stop() override
        {
            if (!running.exchange(false, std::memory_order_acq_rel)) {
                return;
            }
            if (wakePipe[1] >= 0) {
                const char byte = 1;
                (void)write(wakePipe[1], &byte, 1);
            }
            if (acceptThread.joinable()) {
                acceptThread.join();
            }

            std::vector<std::shared_ptr<PosixClientConn>> snapshot;
            {
                std::lock_guard<std::mutex> lock(clientsMutex);
                snapshot.reserve(clients.size());
                for (const auto &entry : clients) {
                    snapshot.push_back(entry.second);
                }
                clients.clear();
            }

            for (const auto &conn : snapshot) {
                if (conn->fd >= 0) {
                    shutdown(conn->fd, SHUT_RDWR);
                }
            }
            for (const auto &conn : snapshot) {
                if (conn->readerThread.joinable()) {
                    conn->readerThread.join();
                }
                if (conn->fd >= 0) {
                    close(conn->fd);
                    conn->fd = -1;
                }
            }

            if (listenFd >= 0) {
                close(listenFd);
                listenFd = -1;
            }
            if (!endpointAddress.empty()) {
                unlink(endpointAddress.c_str());
            }
            CloseWakePipe();
        }

        bool SendLine(uint64_t clientId, std::string_view line) override
        {
            std::shared_ptr<PosixClientConn> conn;
            {
                std::lock_guard<std::mutex> lock(clientsMutex);
                const auto                  it = clients.find(clientId);
                if (it == clients.end()) {
                    return false;
                }
                conn = it->second;
            }
            return WriteLineToConn(*conn, line);
        }

        void BroadcastLine(std::string_view line) override
        {
            std::vector<std::shared_ptr<PosixClientConn>> snapshot;
            {
                std::lock_guard<std::mutex> lock(clientsMutex);
                snapshot.reserve(clients.size());
                for (const auto &entry : clients) {
                    snapshot.push_back(entry.second);
                }
            }
            for (const auto &conn : snapshot) {
                WriteLineToConn(*conn, line);
            }
        }

        void CloseClient(uint64_t clientId) override
        {
            std::shared_ptr<PosixClientConn> conn;
            {
                std::lock_guard<std::mutex> lock(clientsMutex);
                const auto                  it = clients.find(clientId);
                if (it == clients.end()) {
                    return;
                }
                conn = it->second;
            }
            if (conn->fd >= 0) {
                shutdown(conn->fd, SHUT_RDWR);
            }
        }

    private:
        void ReapFinishedClients()
        {
            std::vector<std::shared_ptr<PosixClientConn>> done;
            {
                std::lock_guard<std::mutex> lock(clientsMutex);
                for (auto it = clients.begin(); it != clients.end();) {
                    if (it->second->finished.load(std::memory_order_acquire)) {
                        done.push_back(it->second);
                        it = clients.erase(it);
                    } else {
                        ++it;
                    }
                }
            }
            for (const auto &conn : done) {
                if (conn->readerThread.joinable()) {
                    conn->readerThread.join();
                }
                if (conn->fd >= 0) {
                    close(conn->fd);
                    conn->fd = -1;
                }
            }
        }

        void CloseWakePipe()
        {
            if (wakePipe[0] >= 0) {
                close(wakePipe[0]);
                wakePipe[0] = -1;
            }
            if (wakePipe[1] >= 0) {
                close(wakePipe[1]);
                wakePipe[1] = -1;
            }
        }

        bool WriteLineToConn(PosixClientConn &conn, std::string_view line)
        {
            std::lock_guard<std::mutex> lock(conn.writeMutex);
            if (conn.fd < 0) {
                return false;
            }

            std::string framed;
            framed.reserve(line.size() + 1);
            framed.append(line.data(), line.size());
            framed.push_back('\n');

            size_t writtenTotal = 0;
            while (writtenTotal < framed.size()) {
#ifdef MSG_NOSIGNAL
                const ssize_t n = send(conn.fd, framed.data() + writtenTotal, framed.size() - writtenTotal, MSG_NOSIGNAL);
#else
                const ssize_t n = write(conn.fd, framed.data() + writtenTotal, framed.size() - writtenTotal);
#endif
                if (n < 0) {
                    if (errno == EINTR) {
                        continue;
                    }
                    return false;
                }
                if (n == 0) {
                    return false;
                }
                writtenTotal += static_cast<size_t>(n);
            }
            return true;
        }

        void AcceptLoop()
        {
            while (running.load(std::memory_order_acquire)) {
                pollfd fds[2]{};
                fds[0].fd     = listenFd;
                fds[0].events = POLLIN;
                fds[1].fd     = wakePipe[0];
                fds[1].events = POLLIN;

                const int rc = poll(fds, 2, -1);
                if (rc < 0) {
                    if (errno == EINTR) {
                        continue;
                    }
                    break;
                }
                if ((fds[1].revents & POLLIN) != 0) {
                    break;
                }
                if ((fds[0].revents & POLLIN) == 0) {
                    continue;
                }

                const int clientFd = accept(listenFd, nullptr, nullptr);
                if (clientFd < 0) {
                    continue;
                }
#ifdef SO_NOSIGPIPE
                const int one = 1;
                setsockopt(clientFd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif

                auto conn = std::make_shared<PosixClientConn>();
                conn->id  = nextClientId.fetch_add(1, std::memory_order_acq_rel);
                conn->fd  = clientFd;
                {
                    std::lock_guard<std::mutex> lock(clientsMutex);
                    clients.emplace(conn->id, conn);
                }
                conn->readerThread = std::thread([this, conn]() { ClientReadLoop(conn); });
                ReapFinishedClients();
            }
        }

        void ClientReadLoop(const std::shared_ptr<PosixClientConn> &conn)
        {
            std::string buffer;
            bool        discardUntilNewline = false;
            char        chunk[8192];

            while (running.load(std::memory_order_acquire)) {
                pollfd fds[2]{};
                fds[0].fd     = conn->fd;
                fds[0].events = POLLIN;
                fds[1].fd     = wakePipe[0];
                fds[1].events = POLLIN;

                const int prc = poll(fds, 2, -1);
                if (prc <= 0) {
                    if (prc < 0 && errno == EINTR) {
                        continue;
                    }
                    break;
                }
                if ((fds[1].revents & POLLIN) != 0) {
                    break;
                }

                const ssize_t bytesRead = recv(conn->fd, chunk, sizeof(chunk), 0);
                if (bytesRead <= 0) {
                    if (bytesRead < 0 && errno == EINTR) {
                        continue;
                    }
                    break;
                }

                for (ssize_t i = 0; i < bytesRead; ++i) {
                    const char ch = chunk[i];
                    if (ch == '\n') {
                        if (discardUntilNewline) {
                            discardUntilNewline = false;
                            buffer.clear();
                            if (callbacks.onOversized) {
                                callbacks.onOversized(conn->id);
                            }
                        } else {
                            if (!buffer.empty() && buffer.back() == '\r') {
                                buffer.pop_back();
                            }
                            if (!buffer.empty() && callbacks.onLine) {
                                callbacks.onLine(conn->id, buffer);
                            }
                            buffer.clear();
                        }
                    } else if (!discardUntilNewline) {
                        if (buffer.size() >= maxPayloadBytes) {
                            discardUntilNewline = true;
                            buffer.clear();
                        } else {
                            buffer.push_back(ch);
                        }
                    }
                }
            }

            if (callbacks.onDisconnect) {
                callbacks.onDisconnect(conn->id);
            }
            conn->finished.store(true, std::memory_order_release);
        }

        std::string                                                    endpointAddress;
        size_t                                                         maxPayloadBytes = 4u * 1024u * 1024u;
        McpTransportCallbacks                                          callbacks;
        int                                                            listenFd   = -1;
        int                                                            wakePipe[2] = {-1, -1};
        std::atomic<bool>                                              running{false};
        std::atomic<uint64_t>                                          nextClientId{1};
        std::thread                                                    acceptThread;
        std::mutex                                                     clientsMutex;
        std::unordered_map<uint64_t, std::shared_ptr<PosixClientConn>> clients;
    };

} // namespace

    std::unique_ptr<IMcpTransport> CreatePlatformMcpTransport()
    {
        return std::make_unique<PosixUdsTransport>();
    }

    bool GenerateCryptoRandomTokenHex(std::string &outHex)
    {
        const int fd = open("/dev/urandom", O_RDONLY);
        if (fd < 0) {
            return false;
        }
        uint8_t raw[32]{};
        size_t  filled = 0;
        while (filled < sizeof(raw)) {
            const ssize_t n = read(fd, raw + filled, sizeof(raw) - filled);
            if (n <= 0) {
                if (n < 0 && errno == EINTR) {
                    continue;
                }
                close(fd);
                return false;
            }
            filled += static_cast<size_t>(n);
        }
        close(fd);

        static constexpr char kHex[] = "0123456789abcdef";
        outHex.resize(sizeof(raw) * 2);
        for (size_t i = 0; i < sizeof(raw); ++i) {
            outHex[i * 2]     = kHex[(raw[i] >> 4) & 0x0F];
            outHex[i * 2 + 1] = kHex[raw[i] & 0x0F];
        }
        return true;
    }

    std::string MakeDefaultEndpointAddress(uint64_t sequence)
    {
        const char *tmp = std::getenv("TMPDIR");
        std::string dir = (tmp != nullptr && tmp[0] != '\0') ? std::string(tmp) : std::string("/tmp");
        while (dir.size() > 1 && dir.back() == '/') {
            dir.pop_back();
        }
        return dir + "/skyengine-mcp-" + std::to_string(static_cast<unsigned long>(getuid())) + "-" +
               std::to_string(static_cast<unsigned long>(getpid())) + "-" + std::to_string(sequence) + ".sock";
    }

    uint64_t GetCurrentProcessIdPortable()
    {
        return static_cast<uint64_t>(getpid());
    }

} // namespace sky::mcp
