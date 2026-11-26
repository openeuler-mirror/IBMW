/*
 * Copyright (c) 2025-2026 IB-Robot Group & openEuler Embedded SIG & openharmony-robot sig_RoboFrame.
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#include "record_playback_ext/storage/compression_codec.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <cstring>
#include <fstream>
#include <limits>
#include <utility>
#include <vector>

#include <lz4frame.h>
#include <zstd.h>

#include <fcntl.h>
#include <unistd.h>

#include "base/exception.h"

namespace ibmw::extensions::record_playback_extension {

namespace {

constexpr size_t STREAM_BUFFER_SIZE = 64 * 1024;

std::string ReadFile(const std::filesystem::path& path)
{
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    MW_ASSERT(input.is_open(), "Cannot open '{}' for compression.", path.string());
    const auto end = input.tellg();
    MW_ASSERT(end >= 0, "Cannot determine size of '{}'.", path.string());
    MW_ASSERT(static_cast<uint64_t>(end) <= static_cast<uint64_t>(std::numeric_limits<size_t>::max()),
              "File '{}' is too large to compress.", path.string());
    std::string data(static_cast<size_t>(end), '\0');
    input.seekg(0);
    input.read(data.data(), static_cast<std::streamsize>(data.size()));
    MW_ASSERT(input.good() || input.eof(), "Cannot read '{}'.", path.string());
    MW_ASSERT(static_cast<size_t>(input.gcount()) == data.size(), "Short read from '{}'.", path.string());
    return data;
}

// Closes a file descriptor and removes the temporary file unless released.
struct TemporaryFile {
    int fd = -1;
    std::string path;
    ~TemporaryFile()
    {
        if (fd >= 0) {
            ::close(fd);
        }
        if (!path.empty()) {
            ::unlink(path.c_str());
        }
    }
};

// A new file next to path: O_EXCL neither follows nor reuses a planted link.
TemporaryFile CreateTemporaryFile(const std::filesystem::path& path)
{
    static std::atomic<uint64_t> counter{0};
    TemporaryFile file;
    for (int attempt = 0; attempt < 100; ++attempt) {
        std::string candidate = path.string() + ".tmp." + std::to_string(::getpid()) + "." +
                                std::to_string(counter.fetch_add(1, std::memory_order_relaxed));
        file.fd = ::open(candidate.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0666);
        if (file.fd >= 0) {
            file.path = std::move(candidate);
            return file;
        }
        MW_ASSERT(errno == EEXIST, "Cannot create '{}': {}.", candidate, std::strerror(errno));
    }
    MW_ASSERT(false, "Cannot create a temporary file for '{}'.", path.string());
    return file;
}

void WriteAll(const TemporaryFile& file, std::string_view data)
{
    while (!data.empty()) {
        const ssize_t written = ::write(file.fd, data.data(), data.size());
        if (written < 0 && errno == EINTR) {
            continue;
        }
        MW_ASSERT(written > 0, "Cannot write compressed file '{}': {}.", file.path, std::strerror(errno));
        data.remove_prefix(static_cast<size_t>(written));
    }
}

void SyncDirectory(const std::filesystem::path& directory)
{
    const int fd = ::open(directory.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    MW_ASSERT(fd >= 0, "Cannot open directory '{}': {}.", directory.string(), std::strerror(errno));
    const int result = ::fsync(fd);
    const int error = errno;
    ::close(fd);
    // Some file systems (vfat, some FUSE and Android/OHOS storage layers) cannot
    // sync a directory (ENOTSUP is EOPNOTSUPP on Linux); the file itself was
    // synced and the rename stays atomic, only its durability is not guaranteed.
    if (result != 0 && (error == EINVAL || error == EOPNOTSUPP)) {
        return;
    }
    MW_ASSERT(result == 0, "Cannot sync directory '{}': {}.", directory.string(), std::strerror(error));
}

std::string CompressZstd(std::string_view input, int compressionLevel)
{
    const size_t bound = ZSTD_compressBound(input.size());
    std::string output(bound, '\0');
    const int level = compressionLevel == 0 ? ZSTD_CLEVEL_DEFAULT : compressionLevel;
    const size_t size = ZSTD_compress(output.data(), output.size(), input.data(), input.size(), level);
    MW_ASSERT(!ZSTD_isError(size), "Zstd compression failed: {}.", ZSTD_getErrorName(size));
    output.resize(size);
    return output;
}

std::string DecompressZstd(std::string_view input, size_t maxOutputSize)
{
    ZSTD_DStream* stream = ZSTD_createDStream();
    MW_ASSERT(stream != nullptr, "Cannot create a Zstd decompressor.");
    struct Guard {
        ZSTD_DStream* stream;
        ~Guard() { ZSTD_freeDStream(stream); }
    } guard{stream};
    const size_t initialized = ZSTD_initDStream(stream);
    MW_ASSERT(!ZSTD_isError(initialized), "Cannot initialize Zstd decompression: {}.", ZSTD_getErrorName(initialized));

    ZSTD_inBuffer source{input.data(), input.size(), 0};
    std::array<char, STREAM_BUFFER_SIZE> buffer{};
    std::string output;
    // The declared size is only a reservation hint; the cap below still holds.
    const unsigned long long declared = ZSTD_getFrameContentSize(input.data(), input.size());
    if (declared != ZSTD_CONTENTSIZE_UNKNOWN && declared != ZSTD_CONTENTSIZE_ERROR) {
        output.reserve(DecompressReserveHint(declared, maxOutputSize));
    }
    size_t remaining = 1;
    while (source.pos < source.size || remaining != 0) {
        ZSTD_outBuffer destination{buffer.data(), buffer.size(), 0};
        remaining = ZSTD_decompressStream(stream, &destination, &source);
        MW_ASSERT(!ZSTD_isError(remaining), "Zstd decompression failed: {}.", ZSTD_getErrorName(remaining));
        MW_ASSERT(destination.pos <= maxOutputSize - output.size(), "Zstd output exceeds the {} byte limit.",
                  maxOutputSize);
        output.append(buffer.data(), destination.pos);
        MW_ASSERT(destination.pos != 0 || source.pos < source.size || remaining == 0, "Truncated Zstd frame.");
    }
    MW_ASSERT(source.pos == source.size, "Trailing data after Zstd frame.");
    return output;
}

std::string CompressLz4(std::string_view input, int compressionLevel)
{
    LZ4F_preferences_t preferences{};
    preferences.frameInfo.contentSize = input.size();
    preferences.compressionLevel = compressionLevel;
    const size_t bound = LZ4F_compressFrameBound(input.size(), &preferences);
    MW_ASSERT(!LZ4F_isError(bound), "Cannot calculate LZ4 compression bound: {}.", LZ4F_getErrorName(bound));
    std::string output(bound, '\0');
    const size_t size = LZ4F_compressFrame(output.data(), output.size(), input.data(), input.size(), &preferences);
    MW_ASSERT(!LZ4F_isError(size), "LZ4 compression failed: {}.", LZ4F_getErrorName(size));
    output.resize(size);
    return output;
}

std::string DecompressLz4(std::string_view input, size_t maxOutputSize)
{
    LZ4F_dctx* context = nullptr;
    const size_t created = LZ4F_createDecompressionContext(&context, LZ4F_VERSION);
    MW_ASSERT(!LZ4F_isError(created) && context != nullptr, "Cannot create an LZ4 decompressor: {}.",
              LZ4F_getErrorName(created));
    struct Guard {
        LZ4F_dctx* context;
        ~Guard() { LZ4F_freeDecompressionContext(context); }
    } guard{context};

    size_t sourceOffset = 0;
    size_t remaining = 1;
    std::array<char, STREAM_BUFFER_SIZE> buffer{};
    std::string output;
    {
        // The declared size is only a reservation hint; the cap below still holds.
        LZ4F_frameInfo_t info{};
        size_t sourceSize = input.size();
        remaining = LZ4F_getFrameInfo(context, &info, input.data(), &sourceSize);
        MW_ASSERT(!LZ4F_isError(remaining), "LZ4 decompression failed: {}.", LZ4F_getErrorName(remaining));
        sourceOffset = sourceSize;
        output.reserve(DecompressReserveHint(info.contentSize, maxOutputSize));
    }
    while (sourceOffset < input.size() || remaining != 0) {
        size_t sourceSize = input.size() - sourceOffset;
        size_t destinationSize = buffer.size();
        remaining = LZ4F_decompress(context, buffer.data(), &destinationSize, input.data() + sourceOffset, &sourceSize,
                                    nullptr);
        MW_ASSERT(!LZ4F_isError(remaining), "LZ4 decompression failed: {}.", LZ4F_getErrorName(remaining));
        sourceOffset += sourceSize;
        MW_ASSERT(destinationSize <= maxOutputSize - output.size(), "LZ4 output exceeds the {} byte limit.",
                  maxOutputSize);
        output.append(buffer.data(), destinationSize);
        MW_ASSERT(destinationSize != 0 || sourceSize != 0 || remaining == 0, "Truncated LZ4 frame.");
    }
    MW_ASSERT(sourceOffset == input.size(), "Trailing data after LZ4 frame.");
    return output;
}

} // namespace

std::string CompressBuffer(std::string_view input, std::string_view format, int compressionLevel)
{
    if (format == "zstd") {
        return CompressZstd(input, compressionLevel);
    }
    if (format == "lz4") {
        return CompressLz4(input, compressionLevel);
    }
    MW_ASSERT(false, "Unsupported compression format '{}'.", format);
    return {};
}

std::string DecompressBuffer(std::string_view input, std::string_view format, size_t maxOutputSize)
{
    if (format == "zstd") {
        return DecompressZstd(input, maxOutputSize);
    }
    if (format == "lz4") {
        return DecompressLz4(input, maxOutputSize);
    }
    MW_ASSERT(false, "Unsupported compression format '{}'.", format);
    return {};
}

std::filesystem::path CompressedFilePath(const std::filesystem::path& inputPath, std::string_view format)
{
    return inputPath.string() + "." + std::string(format);
}

std::filesystem::path CompressFile(const std::filesystem::path& inputPath, std::string_view format,
                                   int compressionLevel)
{
    const auto outputPath = CompressedFilePath(inputPath, format);
    const std::string compressed = CompressBuffer(ReadFile(inputPath), format, compressionLevel);
    // The input is only removed once the output and its name are on disk: a
    // power loss leaves one of them complete. This runs on the compression
    // pool, the fsync does not block recording.
    TemporaryFile temporary = CreateTemporaryFile(outputPath);
    WriteAll(temporary, compressed);
    MW_ASSERT(::fsync(temporary.fd) == 0, "Cannot sync '{}': {}.", temporary.path, std::strerror(errno));
    MW_ASSERT(::close(std::exchange(temporary.fd, -1)) == 0, "Cannot close '{}': {}.", temporary.path,
              std::strerror(errno));
    std::filesystem::rename(temporary.path, outputPath);
    temporary.path.clear();
    SyncDirectory(outputPath.parent_path().empty() ? "." : outputPath.parent_path());
    std::filesystem::remove(inputPath);
    return outputPath;
}

std::string ReadCompressedFile(const std::filesystem::path& inputPath, std::string_view format, size_t maxOutputSize)
{
    return DecompressBuffer(ReadFile(inputPath), format, maxOutputSize);
}

} // namespace ibmw::extensions::record_playback_extension
