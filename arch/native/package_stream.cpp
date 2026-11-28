#include "package_stream.h"

#include <openssl/evp.h>
#include <zstd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <fcntl.h>
#include <memory>
#include <sys/stat.h>
#include <unistd.h>

namespace archboot {
namespace {
constexpr size_t kChunk = 256 * 1024;

bool stable(const struct stat& a, const struct stat& b) {
    return a.st_dev == b.st_dev && a.st_ino == b.st_ino && a.st_size == b.st_size &&
           a.st_mtim.tv_sec == b.st_mtim.tv_sec && a.st_mtim.tv_nsec == b.st_mtim.tv_nsec &&
           a.st_ctim.tv_sec == b.st_ctim.tv_sec && a.st_ctim.tv_nsec == b.st_ctim.tv_nsec;
}

bool admission(int source, int target, uint64_t bytes, struct stat* initial, ImageResult* result) {
    struct stat output{};
    if (fstat(source, initial) || fstat(target, &output)) {
        result->add("transfer-stat", errno); return false;
    }
    const int flags = fcntl(target, F_GETFL);
    if (flags < 0) { result->add("transfer-flags", errno); return false; }
    if (!bytes || bytes > 256ULL * 1024 * 1024 * 1024 || !S_ISREG(initial->st_mode) ||
        initial->st_nlink != 1 || initial->st_size < 0 || static_cast<uint64_t>(initial->st_size) != bytes ||
        !S_ISREG(output.st_mode) || output.st_nlink != 1 || output.st_size != 0 ||
        (flags & O_ACCMODE) != O_RDWR ||
        (initial->st_dev == output.st_dev && initial->st_ino == output.st_ino)) {
        result->add("transfer-admission", EINVAL); return false;
    }
    return true;
}

bool cancelled(const TransferControl& control, ImageResult* result) {
    if (control.cancelled && control.cancelled()) {
        result->add("transfer-cancelled", ECANCELED); return true;
    }
    return false;
}

bool writeAll(int target, const unsigned char* bytes, size_t count, uint64_t offset,
              ImageResult* result) {
    size_t used = 0;
    while (used < count) {
        const ssize_t n = pwrite(target, bytes + used, count - used, static_cast<off_t>(offset + used));
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) { result->add("transfer-write", n < 0 ? errno : EIO); return false; }
        used += static_cast<size_t>(n);
    }
    return true;
}

bool finish(int source, int target, const struct stat& initial, uint64_t bytes, ImageResult* result) {
    struct stat after{}, output{};
    if (fstat(source, &after) || fstat(target, &output)) {
        result->add("transfer-final-stat", errno); return false;
    }
    if (!stable(initial, after) || output.st_size < 0 || static_cast<uint64_t>(output.st_size) != bytes) {
        result->add("transfer-changed", ESTALE); return false;
    }
    int ret;
    do { ret = fsync(target); } while (ret < 0 && errno == EINTR);
    if (ret < 0) { result->add("transfer-sync", errno); return false; }
    return true;
}

class Digest {
    std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> context_{EVP_MD_CTX_new(), EVP_MD_CTX_free};
public:
    bool start() { return context_ && EVP_DigestInit_ex(context_.get(), EVP_sha256(), nullptr) == 1; }
    bool add(const void* bytes, size_t count) { return EVP_DigestUpdate(context_.get(), bytes, count) == 1; }
    bool matches(const std::string& expected) {
        std::array<unsigned char, EVP_MAX_MD_SIZE> value{};
        unsigned length = 0;
        if (EVP_DigestFinal_ex(context_.get(), value.data(), &length) != 1 || length != 32) return false;
        constexpr char digits[] = "0123456789abcdef";
        std::string result;
        for (unsigned i = 0; i < length; ++i) { result += digits[value[i] >> 4]; result += digits[value[i] & 15]; }
        return result == expected;
    }
};
}  // namespace

ImageResult cacheVerifiedPackage(int source, int target, const ReleaseImage& release,
                                const TransferControl& control) {
    ImageResult result;
    struct stat initial{};
    if (!admission(source, target, release.compressedBytes, &initial, &result)) return result;
    std::array<unsigned char, kChunk> buffer{};
    uint64_t offset = 0;
    while (offset < release.compressedBytes) {
        if (cancelled(control, &result)) return result;
        const auto n = pread(source, buffer.data(),
            static_cast<size_t>(std::min<uint64_t>(buffer.size(), release.compressedBytes - offset)),
            static_cast<off_t>(offset));
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) { result.add("package-read", n < 0 ? errno : EIO); return result; }
        if (!writeAll(target, buffer.data(), static_cast<size_t>(n), offset, &result)) return result;
        offset += static_cast<uint64_t>(n);
        if (control.progress) control.progress(offset, release.compressedBytes);
    }
    if (!finish(source, target, initial, release.compressedBytes, &result)) return result;
    std::string digest;
    if (!hashRegularFile(target, release.compressedBytes, &digest, &result, "package-cache-hash")) return result;
    if (digest != release.compressedSha256) result.add("package-cache-digest", EBADMSG);
    if (result.ok()) cancelled(control, &result);
    return result;
}

ImageResult expandVerifiedPackage(int source, int target, const ReleaseImage& release,
                                 const TransferControl& control) {
    ImageResult result;
    struct stat initial{};
    if (!admission(source, target, release.compressedBytes, &initial, &result)) return result;
    if (!release.imageBytes || release.imageBytes > 256ULL * 1024 * 1024 * 1024 || release.imageBytes % 4096) {
        result.add("expanded-size", EINVAL); return result;
    }
    std::array<unsigned char, kChunk> input{}, output{};
    std::unique_ptr<ZSTD_DStream, decltype(&ZSTD_freeDStream)> decoder(ZSTD_createDStream(), ZSTD_freeDStream);
    if (!decoder || ZSTD_isError(ZSTD_initDStream(decoder.get())) ||
        ZSTD_isError(ZSTD_DCtx_setParameter(decoder.get(), ZSTD_d_windowLogMax, 27))) {
        result.add("decompression-init", ENOMEM); return result;
    }
    Digest digest;
    if (!digest.start()) { result.add("expanded-hash-init", ENOMEM); return result; }
    uint64_t consumed = 0, written = 0;
    bool complete = false;
    while (consumed < release.compressedBytes) {
        if (cancelled(control, &result)) return result;
        const auto n = pread(source, input.data(),
            static_cast<size_t>(std::min<uint64_t>(input.size(), release.compressedBytes - consumed)),
            static_cast<off_t>(consumed));
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) { result.add("compressed-read", n < 0 ? errno : EIO); return result; }
        consumed += static_cast<uint64_t>(n);
        ZSTD_inBuffer in{input.data(), static_cast<size_t>(n), 0};
        bool pendingOutput = false;
        do {
            if (cancelled(control, &result)) return result;
            ZSTD_outBuffer out{output.data(), output.size(), 0};
            const size_t before = in.pos;
            const size_t remaining = ZSTD_decompressStream(decoder.get(), &out, &in);
            if (ZSTD_isError(remaining)) {
                result.add("decompression-frame", EBADMSG); return result;
            }
            if (in.pos == before && !out.pos && remaining) {
                if (in.pos == in.size) break;  // Need the next compressed chunk.
                result.add("decompression-stalled", EBADMSG); return result;
            }
            if (out.pos > release.imageBytes - written) {
                result.add("decompression-overflow", EFBIG); return result;
            }
            if (!digest.add(output.data(), out.pos) ||
                !writeAll(target, output.data(), out.pos, written, &result)) {
                if (result.ok()) result.add("expanded-hash", EIO);
                return result;
            }
            written += out.pos;
            if (control.progress) control.progress(written, release.imageBytes);
            if (!remaining) {
                if (in.pos != in.size || consumed != release.compressedBytes) {
                    result.add("decompression-trailing-bytes", EBADMSG); return result;
                }
                complete = true; break;
            }
            pendingOutput = out.pos == out.size;
        } while (in.pos < in.size || pendingOutput);
        if (complete) break;
    }
    if (!complete || written != release.imageBytes || !digest.matches(release.imageSha256)) {
        result.add("expanded-digest", EBADMSG); return result;
    }
    finish(source, target, initial, release.imageBytes, &result);
    return result;
}
}  // namespace archboot
