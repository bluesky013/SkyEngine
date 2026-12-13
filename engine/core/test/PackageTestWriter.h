//
// Test-only writer for the `.pkg` volume format shared by CoreTest and FrameworkTest.
//

#pragma once

#include <core/crypto/crc32/Crc32.h>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace sky_test {

    struct PackageEntrySpec {
        std::string path;
        std::string payload;
        uint8_t     compression = 0;
        uint32_t    alignment   = 16;
        bool        overrideCrc = false;
        uint32_t    crc         = 0;
        bool        overrideSize = false;
        uint64_t    uncompressedSize = 0;
    };

    struct PackageVolumeOptions {
        uint32_t version           = 1;
        uint64_t packageId         = 0x1234;
        uint32_t volumeIndex       = 1;
        uint32_t volumeCount       = 1;
        bool     validMagic        = true;
        bool     corruptTocCrc     = false;
        uint64_t truncateTailBytes = 0;
        uint64_t extraTocOffset    = 0;
    };

    inline void AppendLE(std::vector<uint8_t> &buf, uint16_t value)
    {
        buf.push_back(static_cast<uint8_t>(value & 0xFF));
        buf.push_back(static_cast<uint8_t>((value >> 8) & 0xFF));
    }

    inline void AppendLE(std::vector<uint8_t> &buf, uint32_t value)
    {
        for (int i = 0; i < 4; ++i) {
            buf.push_back(static_cast<uint8_t>((value >> (8 * i)) & 0xFF));
        }
    }

    inline void AppendLE(std::vector<uint8_t> &buf, uint64_t value)
    {
        for (int i = 0; i < 8; ++i) {
            buf.push_back(static_cast<uint8_t>((value >> (8 * i)) & 0xFF));
        }
    }

    inline uint64_t WritePackageVolume(const std::filesystem::path &path,
                                       const std::vector<PackageEntrySpec> &entries,
                                       const PackageVolumeOptions &opts = {})
    {
        std::vector<uint8_t> bytes(48, 0);
        std::vector<uint8_t> toc;

        for (const auto &entry : entries) {
            const uint32_t align = entry.alignment != 0 ? entry.alignment : 1u;
            while ((bytes.size() % align) != 0) {
                bytes.push_back(0);
            }
            const uint64_t dataOffset = bytes.size();
            bytes.insert(bytes.end(), entry.payload.begin(), entry.payload.end());

            const uint32_t crc = entry.overrideCrc
                                     ? entry.crc
                                     : sky::CalcCrc32(reinterpret_cast<const uint8_t *>(entry.payload.data()), entry.payload.size());
            const uint64_t size   = entry.payload.size();
            const uint64_t uncomp = entry.overrideSize ? entry.uncompressedSize : size;

            AppendLE(toc, static_cast<uint16_t>(entry.path.size()));
            toc.insert(toc.end(), entry.path.begin(), entry.path.end());
            AppendLE(toc, dataOffset);
            AppendLE(toc, size);
            AppendLE(toc, uncomp);
            toc.push_back(entry.compression);
            AppendLE(toc, crc);
            AppendLE(toc, entry.alignment);
        }

        const uint64_t tocOffset = bytes.size() + opts.extraTocOffset;
        const uint32_t tocSize   = static_cast<uint32_t>(toc.size());
        uint32_t       tocCrc    = sky::CalcCrc32(toc.data(), toc.size());
        if (opts.corruptTocCrc) {
            tocCrc ^= 0xFFFFFFFFu;
        }
        bytes.insert(bytes.end(), toc.begin(), toc.end());

        std::vector<uint8_t> header;
        header.reserve(48);
        const char magic[8] = {'S', 'K', 'Y', 'P', 'G', 'K', '1', '\0'};
        const char bad[8]   = {'B', 'A', 'D', 'M', 'A', 'G', 'I', 'C'};
        const char *sig     = opts.validMagic ? magic : bad;
        header.insert(header.end(), sig, sig + 8);
        AppendLE(header, opts.version);
        AppendLE(header, opts.packageId);
        AppendLE(header, opts.volumeIndex);
        AppendLE(header, opts.volumeCount);
        AppendLE(header, static_cast<uint32_t>(entries.size()));
        AppendLE(header, tocOffset);
        AppendLE(header, tocSize);
        AppendLE(header, tocCrc);
        std::copy(header.begin(), header.end(), bytes.begin());

        if (opts.truncateTailBytes > 0) {
            const size_t cut = opts.truncateTailBytes < bytes.size() ? static_cast<size_t>(opts.truncateTailBytes) : bytes.size();
            bytes.resize(bytes.size() - cut);
        }

        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        out.write(reinterpret_cast<const char *>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        return bytes.size();
    }

    inline uint64_t WritePackageVolume(const std::filesystem::path &path, const std::string &entryPath,
                                       const std::string &payload, uint32_t volumeIndex = 1,
                                       uint32_t volumeCount = 1, uint64_t packageId = 0x1234, bool validMagic = true)
    {
        PackageVolumeOptions opts;
        opts.volumeIndex = volumeIndex;
        opts.volumeCount = volumeCount;
        opts.packageId   = packageId;
        opts.validMagic  = validMagic;
        return WritePackageVolume(path, std::vector<PackageEntrySpec>{{.path = entryPath, .payload = payload}}, opts);
    }

} // namespace sky_test
