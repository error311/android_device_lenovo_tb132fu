// Maintenance proposes changes. Only the Android owner can authorize a write.
// All raw disk access is through already admitted, leased file descriptors.
#pragma once

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <fcntl.h>
#include <memory>
#include <new>
#include <openssl/evp.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace archboot::snapshot {
inline constexpr uint32_t block = 4096;
inline constexpr uint32_t window = 1U << 20;
inline constexpr uint32_t maxBlocks = (768U << 20) / block;
inline constexpr uint64_t footer = 24;
inline constexpr uint64_t fileLimit = uint64_t(maxBlocks) * (block + 4) + footer;
inline constexpr uint64_t reserve = 1ULL << 30;

inline bool diskSize(uint64_t bytes) { return bytes == (16ULL << 30) || bytes == (32ULL << 30); }
inline bool digest(const std::string& s) {
    return s.size() == 64 && s.find_first_not_of("0123456789abcdef") == std::string::npos;
}
struct Proof {
    std::string original, target, changes;
    uint64_t blocks = 0;
    bool valid() const {
        return digest(original) && digest(target) && original != target && digest(changes) &&
               blocks > 0 && blocks <= maxBlocks;
    }
    uint64_t bytes() const { return blocks * (block + 4) + footer; }
};

class Hash {
    std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> ctx_{EVP_MD_CTX_new(), EVP_MD_CTX_free};
    bool ok_ = ctx_ && EVP_DigestInit_ex(ctx_.get(), EVP_sha256(), nullptr) == 1;
public:
    bool add(const void* data, size_t n) {
        ok_ = ok_ && EVP_DigestUpdate(ctx_.get(), data, n) == 1;
        return ok_;
    }
    std::string finish() {
        unsigned char raw[32];
        unsigned n = 0;
        if (!ok_ || EVP_DigestFinal_ex(ctx_.get(), raw, &n) != 1 || n != sizeof(raw)) return {};
        ok_ = false;
        constexpr char digits[] = "0123456789abcdef";
        std::string h;
        for (unsigned char b : raw) { h += digits[b >> 4]; h += digits[b & 15]; }
        return h;
    }
};

inline int readAt(int fd, void* bytes, size_t n, uint64_t pos) {
    auto* p = static_cast<unsigned char*>(bytes);
    while (n) {
        const auto count = pread(fd, p, n, static_cast<off_t>(pos));
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) return count < 0 ? errno : EIO;
        n -= count; p += count; pos += count;
    }
    return 0;
}
inline int writeAt(int fd, const void* bytes, size_t n, uint64_t pos) {
    const auto* p = static_cast<const unsigned char*>(bytes);
    while (n) {
        const auto count = pwrite(fd, p, n, static_cast<off_t>(pos));
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) return count < 0 ? errno : EIO;
        n -= count; p += count; pos += count;
    }
    return 0;
}
inline int durable(int fd) {
    int rc;
    do { rc = fsync(fd); } while (rc && errno == EINTR);
    return rc ? errno : 0;
}
inline int anchor(int fd, uint64_t bytes, std::string* value) {
    if (!diskSize(bytes)) return EINVAL;
    std::unique_ptr<unsigned char[]> buffer(new (std::nothrow) unsigned char[window]);
    if (!buffer) return ENOMEM;
    Hash hash;
    for (uint64_t pos : std::array<uint64_t, 2>{0, bytes - window}) {
        int rc = readAt(fd, buffer.get(), window, pos);
        if (rc || !hash.add(buffer.get(), window)) return rc ? rc : EIO;
    }
    *value = hash.finish();
    return digest(*value) ? 0 : EIO;
}
inline uint32_t little(const unsigned char* p) {
    return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;
}

struct Index {
    std::vector<unsigned char> encoded;
    size_t count() const { return encoded.size() < footer ? 0 : (encoded.size() - footer) / 4; }
    uint64_t offset(size_t i) const { return uint64_t(little(encoded.data() + i * 4)) * block; }
    uint64_t tail() const { return uint64_t(count()) * block; }
    int load(int fd, uint64_t bytes) {
        if (!diskSize(bytes)) return EINVAL;
        struct stat s{};
        if (fstat(fd, &s)) return errno;
        if (!S_ISREG(s.st_mode) || s.st_nlink != 1 || s.st_size < static_cast<off_t>(block + footer + 4) ||
            uint64_t(s.st_size) > fileLimit || (uint64_t(s.st_size) - footer) % (block + 4)) return EBADMSG;
        const uint64_t n = (uint64_t(s.st_size) - footer) / (block + 4);
        encoded.resize(footer + 4 * n);
        const int rc = readAt(fd, encoded.data(), encoded.size(), tail());
        if (rc) return rc;
        const auto* h = encoded.data() + 4 * n;
        if (std::memcmp(h, "PPD1ARCH", 8) || little(h + 8) != uint32_t(bytes) ||
            little(h + 12) != bytes >> 32 || little(h + 16) != block || little(h + 20) != n) return EBADMSG;
        for (size_t i = 0; i < count(); ++i) {
            if (offset(i) >= bytes || (i && offset(i - 1) >= offset(i))) return EBADMSG;
        }
        return 0;
    }
    size_t limit(size_t i, uint64_t boundary) const {
        while (i < count() && offset(i) < boundary) ++i;
        return i;
    }
    size_t runEnd(size_t i) const {
        size_t j = i + 1;
        while (j < count() && (j - i) * block < window && offset(j) == offset(j - 1) + block) ++j;
        return j;
    }
};

using Buffer = std::unique_ptr<unsigned char[]>;
struct Scratch {
    Buffer data{new (std::nothrow) unsigned char[window]};
    Buffer prior{new (std::nothrow) unsigned char[window]};
    Buffer changed{new (std::nothrow) unsigned char[window]};
    bool ok() const { return data && prior && changed; }
};
inline bool recognized(const unsigned char* got, const unsigned char* a, const unsigned char* b, size_t n) {
    if (n % 512) return false;
    for (size_t i = 0; i < n; i += 512)
        if (std::memcmp(got + i, a + i, 512) && std::memcmp(got + i, b + i, 512)) return false;
    return true;
}

// Build a sparse full target and all old changed bytes on internal storage.
// Together they reconstruct the entire original. No write to the SD image.
template<class Live, class Progress, class Preserved>
int prepare(int card, int changes, int target, int undo, uint64_t bytes, const Proof& proof,
            std::string* undoHash, Live live, Progress progress, Preserved preserved) {
    if (!proof.valid() || !diskSize(bytes)) return EBADMSG;
    Index table;
    int rc = table.load(changes, bytes);
    if (rc || table.count() != proof.blocks) return rc ? rc : EBADMSG;
    struct stat a{}, b{};
    if (fstat(target, &a) || fstat(undo, &b)) return errno;
    if (!S_ISREG(a.st_mode) || !S_ISREG(b.st_mode) || a.st_nlink != 1 || b.st_nlink != 1 ||
        a.st_size || b.st_size || (a.st_dev == b.st_dev && a.st_ino == b.st_ino)) return EINVAL;
    if (ftruncate(target, static_cast<off_t>(bytes))) return errno;
    Scratch s;
    if (!s.ok()) return ENOMEM;
    Hash input, bundle, recovery;
    static const std::array<unsigned char, window> zero{};
    // Keep the card scan strictly sequential. The private copy lets us read
    // the original filesystem with libext2fs without reopening the leased SD
    // file, or trusting a result recorded on removable storage.
    for (uint64_t pos = 0; pos < bytes; pos += window) {
        if (!live()) return ESTALE;
        progress(pos, bytes);
        if ((rc = readAt(card, s.data.get(), window, pos))) return rc;
        if (!input.add(s.data.get(), window)) return EIO;
        if (std::memcmp(s.data.get(), zero.data(), window) &&
            (rc = writeAt(target, s.data.get(), window, pos))) return rc;
    }
    progress(bytes, bytes);
    if (input.finish() != proof.original || !live()) return ESTALE;
    if (!preserved(target, false) || !live()) return EBADMSG;
    for (size_t i = 0; i < table.count();) {
        if (!live()) return ESTALE;
        const size_t end = table.runEnd(i);
        const size_t n = (end - i) * block;
        const uint64_t fileOffset = uint64_t(i) * block;
        if ((rc = readAt(target, s.prior.get(), n, table.offset(i))) ||
            (rc = readAt(changes, s.changed.get(), n, fileOffset))) return rc;
        if (!bundle.add(s.changed.get(), n) || !recovery.add(s.prior.get(), n)) return EIO;
        for (size_t off = 0; off < n; off += block)
            if (!std::memcmp(s.prior.get() + off, s.changed.get() + off, block)) return EBADMSG;
        if ((rc = writeAt(undo, s.prior.get(), n, fileOffset)) ||
            (rc = writeAt(target, s.changed.get(), n, table.offset(i)))) return rc;
        i = end;
    }
    if (!bundle.add(table.encoded.data(), table.encoded.size()) ||
        !recovery.add(table.encoded.data(), table.encoded.size()) ||
        bundle.finish() != proof.changes) return EBADMSG;
    if ((rc = writeAt(undo, table.encoded.data(), table.encoded.size(), table.tail())) ||
        (rc = durable(undo)) || (rc = durable(target))) return rc;
    if (!preserved(target, true) || !live()) return EBADMSG;
    *undoHash = recovery.finish();
    return digest(*undoHash) && live() ? 0 : EIO;
}

struct Bound {
    uint64_t bytes;
    std::string original, target, undo;
};

// Authenticate both complete private views before use. On recovery, check
// the entire mixed image first. Unknown sectors leave all files available.
template<class Live, class Progress>
int verify(int target, int undo, int card, const Bound& b, Index* table, Live live, Progress progress) {
    if (!digest(b.target) || !digest(b.original) || !digest(b.undo) || b.original == b.target) return EBADMSG;
    int rc = table->load(undo, b.bytes);
    if (rc) return rc;
    struct stat s{};
    if (fstat(target, &s)) return errno;
    if (uint64_t(s.st_size) != b.bytes || !S_ISREG(s.st_mode) || s.st_nlink != 1) return EBADMSG;
    Scratch buf;
    if (!buf.ok()) return ENOMEM;
    Hash original, proposed, rollback;
    size_t cursor = 0;
    for (uint64_t pos = 0; pos < b.bytes; pos += window) {
        if (!live()) return ESTALE;
        progress(pos, b.bytes);
        if ((rc = readAt(target, buf.data.get(), window, pos))) return rc;
        if (!proposed.add(buf.data.get(), window)) return EIO;
        if (card >= 0 && (rc = readAt(card, buf.changed.get(), window, pos))) return rc;
        size_t end = table->limit(cursor, pos + window);
        size_t checked = 0;
        if (cursor < end) {
            const auto length = (end - cursor) * block;
            if ((rc = readAt(undo, buf.prior.get(), length, uint64_t(cursor) * block))) return rc;
            if (!rollback.add(buf.prior.get(), length)) return EIO;
            for (size_t i = cursor; i < end; ++i) {
                const auto offset = size_t(table->offset(i) - pos);
                const auto* prior = buf.prior.get() + (i - cursor) * block;
                if (card >= 0 && (std::memcmp(buf.changed.get() + checked, buf.data.get() + checked, offset - checked) ||
                    !recognized(buf.changed.get() + offset, prior, buf.data.get() + offset, block))) return ESTALE;
                std::memcpy(buf.data.get() + offset, prior, block);
                checked = offset + block;
            }
            cursor = end;
        }
        if (card >= 0 && std::memcmp(buf.changed.get() + checked, buf.data.get() + checked, window - checked)) return ESTALE;
        if (!original.add(buf.data.get(), window)) return EIO;
    }
    progress(b.bytes, b.bytes);
    if (cursor != table->count() || !rollback.add(table->encoded.data(), table->encoded.size()) ||
        rollback.finish() != b.undo || original.finish() != b.original || proposed.finish() != b.target) return EBADMSG;
    return live() ? 0 : ESTALE;
}

// Admission to this method requires a synced private journal. Recheck each
// destination immediately before the write. Never guess at damaged sectors.
template<class Live, class Progress, class Checkpoint>
int apply(int card, int target, int undo, const Index& table, bool forward, bool first,
          Live live, Progress progress, Checkpoint checkpoint) {
    Scratch s;
    if (!s.ok()) return ENOMEM;
    int rc = 0;
    for (size_t i = 0; i < table.count();) {
        if (!live()) return ESTALE;
        const size_t end = table.runEnd(i);
        size_t length = (end - i) * block;
        const auto pos = table.offset(i);
        if ((rc = readAt(undo, s.prior.get(), length, uint64_t(i) * block)) ||
            (rc = readAt(target, s.changed.get(), length, pos)) ||
            (rc = readAt(card, s.data.get(), length, pos))) return rc;
        if (!recognized(s.data.get(), s.prior.get(), s.changed.get(), length) ||
            (first && std::memcmp(s.data.get(), s.prior.get(), length))) return ESTALE;
        auto* expected = forward ? s.changed.get() : s.prior.get();
        if (std::memcmp(s.data.get(), expected, length)) {
            if (!live()) return ESTALE;
            if ((rc = writeAt(card, expected, length, pos))) return rc;
            if (!checkpoint("snapshot-range-written")) return EINTR;
        }
        progress(uint64_t(end) * block, table.tail());
        i = end;
    }
    if ((rc = durable(card))) return rc;
    if (!checkpoint("snapshot-card-synced")) return EINTR;
    if (!live()) return ESTALE;
    return posix_fadvise(card, 0, 0, POSIX_FADV_DONTNEED);
}
}  // namespace archboot::snapshot
