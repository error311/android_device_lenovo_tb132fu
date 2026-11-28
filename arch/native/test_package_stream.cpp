#include "package_stream.h"

#include <openssl/sha.h>
#include <zstd.h>

#include <array>
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <fcntl.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace {
struct File {
    std::string name;
    int fd;
    explicit File(const std::string& directory) {
        name = directory + "/transfer-XXXXXX";
        fd = mkstemp(name.data()); assert(fd >= 0);
    }
    ~File() { assert(close(fd) == 0); assert(unlink(name.c_str()) == 0); }
    File(const File&) = delete;
    void contents(const std::vector<unsigned char>& value) {
        assert(pwrite(fd, value.data(), value.size(), 0) == static_cast<ssize_t>(value.size()));
    }
    off_t size() const { struct stat s{}; assert(fstat(fd, &s) == 0); return s.st_size; }
};
std::string hash(const std::vector<unsigned char>& value) {
    std::array<unsigned char, SHA256_DIGEST_LENGTH> digest{};
    SHA256(value.data(), value.size(), digest.data());
    constexpr char digits[] = "0123456789abcdef";
    std::string result;
    for (auto c : digest) { result += digits[c >> 4]; result += digits[c & 15]; }
    return result;
}
}

int main(int argc, char** argv) {
    assert(argc == 2);
    const std::string directory = argv[1];
    std::vector<unsigned char> raw(8 * 1024 * 1024, 0);
    // A tiny input with multiple output-buffer flushes exercises empty-input drain.
    for (size_t i = 0; i < raw.size(); i += 4096) raw[i] = static_cast<unsigned char>(i >> 12);
    std::vector<unsigned char> compressed(ZSTD_compressBound(raw.size()));
    const size_t count = ZSTD_compress(compressed.data(), compressed.size(), raw.data(), raw.size(), 3);
    assert(!ZSTD_isError(count)); compressed.resize(count);
    archboot::ReleaseImage release;
    release.compressedBytes = compressed.size(); release.compressedSha256 = hash(compressed);
    release.imageBytes = raw.size(); release.imageSha256 = hash(raw);
    File source(directory), cache(directory), image(directory);
    source.contents(compressed);
    assert(archboot::cacheVerifiedPackage(source.fd, cache.fd, release).ok());
    assert(archboot::expandVerifiedPackage(cache.fd, image.fd, release).ok());
    std::vector<unsigned char> readback(raw.size());
    assert(pread(image.fd, readback.data(), readback.size(), 0) == static_cast<ssize_t>(readback.size()));
    assert(readback == raw);
    unsigned passed = 1;
    {
        File target(directory); auto bad = release; bad.compressedSha256[0] ^= 1;
        assert(!archboot::cacheVerifiedPackage(source.fd, target.fd, bad).ok()); ++passed;
    }
    {
        File target(directory); auto bad = release; bad.imageSha256[0] ^= 1;
        assert(!archboot::expandVerifiedPackage(cache.fd, target.fd, bad).ok()); ++passed;
    }
    for (const auto& suffix : std::vector<std::vector<unsigned char>>{{0}, compressed}) {
        File input(directory), target(directory); auto body = compressed;
        body.insert(body.end(), suffix.begin(), suffix.end()); input.contents(body);
        auto bad = release; bad.compressedBytes = body.size(); bad.compressedSha256 = hash(body);
        assert(!archboot::expandVerifiedPackage(input.fd, target.fd, bad).ok()); ++passed;
    }
    {
        File input(directory), target(directory); auto body = compressed; body.pop_back(); input.contents(body);
        auto bad = release; bad.compressedBytes = body.size(); bad.compressedSha256 = hash(body);
        assert(!archboot::expandVerifiedPackage(input.fd, target.fd, bad).ok()); ++passed;
    }
    {
        File target(directory); auto bad = release; bad.imageBytes -= 4096;
        assert(!archboot::expandVerifiedPackage(cache.fd, target.fd, bad).ok()); ++passed;
    }
    {
        File target(directory); bool stop = false;
        archboot::TransferControl control;
        control.cancelled = [&] { return stop; };
        control.progress = [&](uint64_t bytes, uint64_t) { stop = bytes > 262144; };
        const auto result = archboot::expandVerifiedPackage(cache.fd, target.fd, release, control);
        assert(!result.ok() && result.failures[0].code == ECANCELED && target.size() < static_cast<off_t>(raw.size())); ++passed;
    }
    {
        File target(directory); target.contents({1});
        assert(!archboot::expandVerifiedPackage(cache.fd, target.fd, release).ok() && target.size() == 1); ++passed;
    }
    {
        File target(directory); auto bad = release; ++bad.compressedBytes;
        assert(!archboot::cacheVerifiedPackage(source.fd, target.fd, bad).ok() && !target.size()); ++passed;
    }
    {
        File target(directory); archboot::TransferControl control;
        control.cancelled = [] { return true; };
        assert(!archboot::cacheVerifiedPackage(source.fd, target.fd, release, control).ok() && !target.size()); ++passed;
    }
    std::printf("Verified cache and single-frame expansion: %u meaningful cases passed\n", passed);
}
