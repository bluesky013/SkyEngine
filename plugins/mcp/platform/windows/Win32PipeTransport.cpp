//
// Created on 2026/12/15.
//

#include "IMcpTransport.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <bcrypt.h>
#include <sddl.h>

#include <atomic>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace sky::mcp {
namespace {

    // Builds an owner-only DACL so only processes running as the current user SID can open the pipe.
    bool BuildCurrentUserSecurityDescriptor(PSECURITY_DESCRIPTOR &outSd)
    {
        outSd = nullptr;

        HANDLE token = nullptr;
        if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token) == 0) {
            return false;
        }

        DWORD needed = 0;
        GetTokenInformation(token, TokenUser, nullptr, 0, &needed);
        if (needed == 0) {
            CloseHandle(token);
            return false;
        }

        std::vector<uint8_t> buf(needed);
        if (GetTokenInformation(token, TokenUser, buf.data(), needed, &needed) == 0) {
            CloseHandle(token);
            return false;
        }
        CloseHandle(token);

        const auto *tokenUser = reinterpret_cast<const TOKEN_USER *>(buf.data());
        LPSTR       sidString = nullptr;
        if (ConvertSidToStringSidA(tokenUser->User.Sid, &sidString) == 0 || sidString == nullptr) {
            return false;
        }

        const std::string sddl = std::string("D:(A;;GA;;;") + sidString + ")";
        LocalFree(sidString);

        PSECURITY_DESCRIPTOR sd = nullptr;
        if (ConvertStringSecurityDescriptorToSecurityDescriptorA(sddl.c_str(), SDDL_REVISION_1, &sd, nullptr) == 0 ||
            sd == nullptr) {
            return false;
        }
        outSd = sd;
        return true;
    }

    struct Win32ClientConn {
        uint64_t          id       = 0;
        HANDLE            pipe     = INVALID_HANDLE_VALUE;
        HANDLE            writeEvt = nullptr;
        std::atomic<bool> finished{false};
        std::mutex        writeMutex;
        std::thread       readerThread;
    };

    class Win32PipeTransport final : public IMcpTransport {
    public:
        Win32PipeTransport() = default;
        ~Win32PipeTransport() override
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

            if (!BuildCurrentUserSecurityDescriptor(securityDesc)) {
                return McpStatus::Error(McpErrorCode::INTERNAL_ERROR, "failed to build owner-only pipe DACL");
            }

            stopEvent = CreateEventA(nullptr, TRUE, FALSE, nullptr);
            if (stopEvent == nullptr) {
                LocalFree(securityDesc);
                securityDesc = nullptr;
                return McpStatus::Error(McpErrorCode::INTERNAL_ERROR, "failed to create stop event");
            }

            endpointAddress = inEndpointAddress;
            maxPayloadBytes = inMaxPayloadBytes;
            callbacks       = std::move(inCallbacks);

            // Create the initial pipe instance synchronously so callers can connect immediately after Start().
            HANDLE initialPipe = CreatePipeInstance();
            if (initialPipe == INVALID_HANDLE_VALUE) {
                CloseHandle(stopEvent);
                stopEvent = nullptr;
                LocalFree(securityDesc);
                securityDesc = nullptr;
                return McpStatus::Error(McpErrorCode::INTERNAL_ERROR,
                                        "CreateNamedPipe failed for " + endpointAddress);
            }

            running.store(true, std::memory_order_release);
            acceptThread = std::thread([this, initialPipe]() { AcceptLoop(initialPipe); });
            return McpStatus::Success();
        }

        void Stop() override
        {
            if (!running.exchange(false, std::memory_order_acq_rel)) {
                return;
            }
            if (stopEvent != nullptr) {
                SetEvent(stopEvent);
            }
            if (acceptThread.joinable()) {
                acceptThread.join();
            }

            std::vector<std::shared_ptr<Win32ClientConn>> snapshot;
            {
                std::lock_guard<std::mutex> lock(clientsMutex);
                snapshot.reserve(clients.size());
                for (const auto &entry : clients) {
                    snapshot.push_back(entry.second);
                }
                clients.clear();
            }

            for (const auto &conn : snapshot) {
                if (conn->pipe != INVALID_HANDLE_VALUE) {
                    CancelIoEx(conn->pipe, nullptr);
                    DisconnectNamedPipe(conn->pipe);
                }
            }
            for (const auto &conn : snapshot) {
                if (conn->readerThread.joinable()) {
                    conn->readerThread.join();
                }
                if (conn->pipe != INVALID_HANDLE_VALUE) {
                    CloseHandle(conn->pipe);
                    conn->pipe = INVALID_HANDLE_VALUE;
                }
                if (conn->writeEvt != nullptr) {
                    CloseHandle(conn->writeEvt);
                    conn->writeEvt = nullptr;
                }
            }

            if (stopEvent != nullptr) {
                CloseHandle(stopEvent);
                stopEvent = nullptr;
            }
            if (securityDesc != nullptr) {
                LocalFree(securityDesc);
                securityDesc = nullptr;
            }
        }

        bool SendLine(uint64_t clientId, std::string_view line) override
        {
            std::shared_ptr<Win32ClientConn> conn;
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
            std::vector<std::shared_ptr<Win32ClientConn>> snapshot;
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
            std::shared_ptr<Win32ClientConn> conn;
            {
                std::lock_guard<std::mutex> lock(clientsMutex);
                const auto                  it = clients.find(clientId);
                if (it == clients.end()) {
                    return;
                }
                conn = it->second;
            }
            if (conn->pipe != INVALID_HANDLE_VALUE) {
                CancelIoEx(conn->pipe, nullptr);
                DisconnectNamedPipe(conn->pipe);
            }
        }

    private:
        void ReapFinishedClients()
        {
            std::vector<std::shared_ptr<Win32ClientConn>> done;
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
                if (conn->pipe != INVALID_HANDLE_VALUE) {
                    CloseHandle(conn->pipe);
                    conn->pipe = INVALID_HANDLE_VALUE;
                }
                if (conn->writeEvt != nullptr) {
                    CloseHandle(conn->writeEvt);
                    conn->writeEvt = nullptr;
                }
            }
        }

        HANDLE CreatePipeInstance()
        {
            SECURITY_ATTRIBUTES sa{};
            sa.nLength              = sizeof(SECURITY_ATTRIBUTES);
            sa.lpSecurityDescriptor = securityDesc;
            sa.bInheritHandle       = FALSE;

            const DWORD openMode = PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED;
            const DWORD pipeMode = PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS;
            return CreateNamedPipeA(endpointAddress.c_str(),
                                    openMode,
                                    pipeMode,
                                    PIPE_UNLIMITED_INSTANCES,
                                    65536,
                                    65536,
                                    0,
                                    &sa);
        }

        bool WriteLineToConn(Win32ClientConn &conn, std::string_view line)
        {
            std::lock_guard<std::mutex> lock(conn.writeMutex);
            if (conn.pipe == INVALID_HANDLE_VALUE || conn.writeEvt == nullptr) {
                return false;
            }

            std::string framed;
            framed.reserve(line.size() + 1);
            framed.append(line.data(), line.size());
            framed.push_back('\n');

            size_t writtenTotal = 0;
            while (writtenTotal < framed.size()) {
                ResetEvent(conn.writeEvt);
                OVERLAPPED ov{};
                ov.hEvent = conn.writeEvt;

                DWORD      chunkWritten = 0;
                const auto remaining    = static_cast<DWORD>(framed.size() - writtenTotal);
                const BOOL ok           = WriteFile(conn.pipe, framed.data() + writtenTotal, remaining, &chunkWritten, &ov);
                if (ok == 0) {
                    const DWORD err = GetLastError();
                    if (err != ERROR_IO_PENDING) {
                        return false;
                    }
                    HANDLE      waitHandles[2] = {conn.writeEvt, stopEvent};
                    const DWORD waitRes        = WaitForMultipleObjects(2, waitHandles, FALSE, 5000);
                    if (waitRes != WAIT_OBJECT_0) {
                        CancelIoEx(conn.pipe, &ov);
                        return false;
                    }
                    if (GetOverlappedResult(conn.pipe, &ov, &chunkWritten, FALSE) == 0) {
                        return false;
                    }
                }
                if (chunkWritten == 0) {
                    return false;
                }
                writtenTotal += chunkWritten;
            }
            return true;
        }

        void AcceptLoop(HANDLE currentPipe)
        {
            HANDLE connectEvt = CreateEventA(nullptr, TRUE, FALSE, nullptr);
            if (connectEvt == nullptr) {
                CloseHandle(currentPipe);
                return;
            }

            while (running.load(std::memory_order_acquire)) {
                if (currentPipe == INVALID_HANDLE_VALUE) {
                    currentPipe = CreatePipeInstance();
                    if (currentPipe == INVALID_HANDLE_VALUE) {
                        WaitForSingleObject(stopEvent, 50);
                        continue;
                    }
                }

                ResetEvent(connectEvt);
                OVERLAPPED ov{};
                ov.hEvent = connectEvt;

                bool       connected = false;
                const BOOL rc        = ConnectNamedPipe(currentPipe, &ov);
                if (rc != 0) {
                    connected = true;
                } else {
                    const DWORD err = GetLastError();
                    if (err == ERROR_PIPE_CONNECTED) {
                        connected = true;
                    } else if (err == ERROR_IO_PENDING) {
                        HANDLE      handles[2] = {connectEvt, stopEvent};
                        const DWORD waitRes    = WaitForMultipleObjects(2, handles, FALSE, INFINITE);
                        if (waitRes == WAIT_OBJECT_0) {
                            DWORD transferred = 0;
                            connected         = (GetOverlappedResult(currentPipe, &ov, &transferred, FALSE) != 0);
                        } else {
                            CancelIoEx(currentPipe, &ov);
                            CloseHandle(currentPipe);
                            currentPipe = INVALID_HANDLE_VALUE;
                            break;
                        }
                    } else {
                        CloseHandle(currentPipe);
                        currentPipe = INVALID_HANDLE_VALUE;
                        continue;
                    }
                }

                if (!connected || !running.load(std::memory_order_acquire)) {
                    if (currentPipe != INVALID_HANDLE_VALUE) {
                        CloseHandle(currentPipe);
                        currentPipe = INVALID_HANDLE_VALUE;
                    }
                    continue;
                }

                auto conn      = std::make_shared<Win32ClientConn>();
                conn->id       = nextClientId.fetch_add(1, std::memory_order_acq_rel);
                conn->pipe     = currentPipe;
                conn->writeEvt = CreateEventA(nullptr, TRUE, FALSE, nullptr);
                currentPipe    = INVALID_HANDLE_VALUE;

                if (conn->writeEvt == nullptr) {
                    CloseHandle(conn->pipe);
                    conn->pipe = INVALID_HANDLE_VALUE;
                    continue;
                }

                {
                    std::lock_guard<std::mutex> lock(clientsMutex);
                    clients.emplace(conn->id, conn);
                }
                conn->readerThread = std::thread([this, conn]() { ClientReadLoop(conn); });
                ReapFinishedClients();
            }

            if (currentPipe != INVALID_HANDLE_VALUE) {
                CloseHandle(currentPipe);
            }
            CloseHandle(connectEvt);
        }

        void ClientReadLoop(const std::shared_ptr<Win32ClientConn> &conn)
        {
            HANDLE readEvt = CreateEventA(nullptr, TRUE, FALSE, nullptr);
            if (readEvt == nullptr) {
                return;
            }

            std::string buffer;
            bool        discardUntilNewline = false;
            char        chunk[8192];

            while (running.load(std::memory_order_acquire)) {
                ResetEvent(readEvt);
                OVERLAPPED ov{};
                ov.hEvent = readEvt;

                DWORD      bytesRead = 0;
                const BOOL ok        = ReadFile(conn->pipe, chunk, sizeof(chunk), &bytesRead, &ov);
                if (ok == 0) {
                    const DWORD err = GetLastError();
                    if (err == ERROR_IO_PENDING) {
                        HANDLE      handles[2] = {readEvt, stopEvent};
                        const DWORD waitRes    = WaitForMultipleObjects(2, handles, FALSE, INFINITE);
                        if (waitRes != WAIT_OBJECT_0) {
                            CancelIoEx(conn->pipe, &ov);
                            break;
                        }
                        if (GetOverlappedResult(conn->pipe, &ov, &bytesRead, FALSE) == 0) {
                            break;
                        }
                    } else {
                        break;
                    }
                }
                if (bytesRead == 0) {
                    break;
                }

                for (DWORD i = 0; i < bytesRead; ++i) {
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

            CloseHandle(readEvt);
            if (callbacks.onDisconnect) {
                callbacks.onDisconnect(conn->id);
            }
            conn->finished.store(true, std::memory_order_release);
        }

        std::string                                               endpointAddress;
        size_t                                                    maxPayloadBytes = 4u * 1024u * 1024u;
        McpTransportCallbacks                                     callbacks;
        PSECURITY_DESCRIPTOR                                      securityDesc = nullptr;
        HANDLE                                                    stopEvent    = nullptr;
        std::atomic<bool>                                         running{false};
        std::atomic<uint64_t>                                     nextClientId{1};
        std::thread                                               acceptThread;
        std::mutex                                                clientsMutex;
        std::unordered_map<uint64_t, std::shared_ptr<Win32ClientConn>> clients;
    };

} // namespace

    std::unique_ptr<IMcpTransport> CreatePlatformMcpTransport()
    {
        return std::make_unique<Win32PipeTransport>();
    }

    bool GenerateCryptoRandomTokenHex(std::string &outHex)
    {
        uint8_t        raw[32]{};
        const NTSTATUS st = BCryptGenRandom(nullptr, raw, sizeof(raw), BCRYPT_USE_SYSTEM_PREFERRED_RNG);
        if (st != 0) {
            return false;
        }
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
        return R"(\\.\pipe\skyengine-mcp-)" + std::to_string(GetCurrentProcessId()) + "-" + std::to_string(sequence);
    }

    uint64_t GetCurrentProcessIdPortable()
    {
        return static_cast<uint64_t>(GetCurrentProcessId());
    }

} // namespace sky::mcp
