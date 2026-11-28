// SPDX-License-Identifier: Apache-2.0
#define OPENSSL_SUPPRESS_DEPRECATED
#include "archive.h"

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <openssl/sha.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/syscall.h>
#include <unistd.h>
#include <zlib.h>

namespace tb132fu::crashlog {
namespace {
constexpr size_t kChunk = 65536;
constexpr unsigned kNoReplace = 1;
Status fail(const char* stage, int error) { return {error, stage}; }
uint32_t le32(const unsigned char* p) {
    return uint32_t(p[0]) | (uint32_t(p[1]) << 8) |
           (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
}
Status read_exact(int fd, void* data, size_t bytes, uint64_t offset) {
    auto* at = static_cast<unsigned char*>(data);
    while (bytes) {
        ssize_t n = pread(fd, at, bytes, static_cast<off_t>(offset));
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return fail("read", n < 0 ? errno : ENODATA);
        bytes -= static_cast<size_t>(n);
        offset += static_cast<size_t>(n);
        at += n;
    }
    return {};
}
Status write_exact(int fd, const void* data, size_t bytes, uint64_t offset,
                   const Operations& io) {
    const auto* at = static_cast<const unsigned char*>(data);
    while (bytes) {
        ssize_t n = io.write_at(fd, at, bytes, static_cast<off_t>(offset));
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return fail("write", n < 0 ? errno : EIO);
        bytes -= static_cast<size_t>(n);
        offset += static_cast<size_t>(n);
        at += n;
    }
    return {};
}
const Entry* find(const Header& h, const char* name) {
    for (const auto& e : h.entries) if (e.name == name) return &e;
    return nullptr;
}
Status crc(int fd, const Entry& e, uint32_t* result) {
    std::array<unsigned char, kChunk> buffer{};
    uLong value = crc32(0, nullptr, 0);
    for (uint64_t at = 0; at < e.bytes;) {
        size_t bytes = static_cast<size_t>(std::min<uint64_t>(buffer.size(), e.bytes - at));
        Status s = read_exact(fd, buffer.data(), bytes, e.offset + at);
        if (!s) return s;
        value = crc32(value, buffer.data(), static_cast<uInt>(bytes));
        at += bytes;
    }
    *result = static_cast<uint32_t>(value);
    return {};
}
Status compare(int source, int archive, uint64_t bytes, uint64_t start = 0) {
    std::array<unsigned char, kChunk> a{}, b{};
    for (uint64_t at = start; at < bytes;) {
        size_t count = static_cast<size_t>(std::min<uint64_t>(a.size(), bytes - at));
        Status s = read_exact(source, a.data(), count, at);
        if (!s) return s;
        s = read_exact(archive, b.data(), count, at);
        if (!s) return s;
        if (memcmp(a.data(), b.data(), count)) return fail("source-changed", ESTALE);
        at += count;
    }
    return {};
}
Status regular_private(int fd, uint64_t size) {
    struct stat st{};
    if (fstat(fd, &st)) return fail("archive-stat", errno);
    if (!S_ISREG(st.st_mode) || st.st_nlink != 1 || st.st_uid != geteuid() ||
        (st.st_mode & 0777) != 0600 || st.st_size < 0 || uint64_t(st.st_size) != size)
        return fail("archive-identity", EPERM);
    return {};
}
Status publish(int dir, const std::string& temp, const std::string& final,
               int fd, uint64_t size, const Operations& io) {
    if (io.sync(fd)) return fail("archive-fsync", errno);
    if (syscall(SYS_renameat2, dir, temp.c_str(), dir, final.c_str(), kNoReplace)) {
        if (errno != EEXIST) return fail("archive-publish", errno);
        // An identical already durable archive can be reused. A collision is
        // never replaced, and a partial first failure is never overwritten.
        int prior = openat(dir, final.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
        if (prior < 0) return fail("archive-existing", errno);
        Status s = regular_private(prior, size);
        if (s) s = compare(fd, prior, size);
        if (s && io.sync(prior)) s = fail("archive-existing-fsync", errno);
        close(prior);
        if (!s) return s;
        if (unlinkat(dir, temp.c_str(), 0)) return fail("archive-temp-retire", errno);
    }
    if (io.sync(dir)) return fail("archive-directory-fsync", errno);
    return {};
}
bool boot_name(const std::string& s) {
    if (s.size() != 36) return false;
    for (size_t i = 0; i < s.size(); ++i) {
        if (i == 8 || i == 13 || i == 18 || i == 23) { if (s[i] != '-') return false; }
        else if (!((s[i] >= '0' && s[i] <= '9') || (s[i] >= 'a' && s[i] <= 'f'))) return false;
    }
    return true;
}
Status capacity(int directory, uint64_t required) {
    // Keep first failures and existing evidence. Stop collecting when the
    // private flat archive reaches its bound; never prune someone else's data.
    constexpr uint64_t limit = 512ULL * 1024 * 1024;
    struct statvfs fs{};
    if (fstatvfs(directory, &fs)) return fail("archive-space", errno);
    if (!fs.f_frsize || uint64_t(fs.f_bavail) < (required + 65536 + fs.f_frsize - 1) / fs.f_frsize)
        return fail("archive-space", ENOSPC);
    // A dup would share its directory cursor with the retained owner fd.
    int fd = openat(directory, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) return fail("archive-directory-duplicate", errno);
    DIR* entries = fdopendir(fd);
    if (!entries) { int error = errno; close(fd); return fail("archive-directory-list", error); }
    uint64_t used = 0;
    unsigned count = 0;
    Status s;
    while (true) {
        errno = 0;
        dirent* entry = readdir(entries);
        if (!entry) { if (errno) s = fail("archive-directory-list", errno); break; }
        if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, "..")) continue;
        struct stat st{};
        if (fstatat(directory, entry->d_name, &st, AT_SYMLINK_NOFOLLOW)) { s = fail("archive-file-stat", errno); break; }
        if (++count > 256 || !S_ISREG(st.st_mode) || st.st_size < 0 || uint64_t(st.st_size) > limit - used) {
            s = fail("archive-directory-bound", ENOSPC); break;
        }
        used += uint64_t(st.st_size);
    }
    closedir(entries);
    if (s && (required > limit - used || 65536 > limit - used - required))
        s = fail("archive-directory-bound", ENOSPC);
    return s;
}
}  // namespace

const Operations kPosix = {fsync, pwrite};
Prepared::~Prepared() { if (archive_fd >= 0) close(archive_fd); }

Status digest(int fd, uint64_t offset, uint64_t bytes, std::string* result) {
    SHA256_CTX context;
    if (SHA256_Init(&context) != 1) return fail("sha256-init", EIO);
    std::array<unsigned char, kChunk> buffer{};
    for (uint64_t at = 0; at < bytes;) {
        size_t count = static_cast<size_t>(std::min<uint64_t>(buffer.size(), bytes - at));
        Status s = read_exact(fd, buffer.data(), count, offset + at);
        if (!s) return s;
        if (SHA256_Update(&context, buffer.data(), count) != 1) return fail("sha256-update", EIO);
        at += count;
    }
    unsigned char value[SHA256_DIGEST_LENGTH];
    if (SHA256_Final(value, &context) != 1) return fail("sha256-final", EIO);
    static constexpr char hex[] = "0123456789abcdef";
    result->clear();
    for (unsigned char c : value) { result->push_back(hex[c >> 4]); result->push_back(hex[c & 15]); }
    return {};
}

Status read_header(int source, uint64_t device_bytes, Header* h) {
    *h = {};
    if (device_bytes != kPartitionBytes) return fail("partition-size", EXDEV);
    Status s = read_exact(source, h->raw.data(), h->raw.size(), 0);
    if (!s) return s;
    const auto* b = h->raw.data();
    if (le32(b) != kMagic) return {};  // No native archive to consume.
    if (le32(b + 4) != 17 || le32(b + 8) != kHeaderBytes ||
        le32(b + 20) != 4096 || le32(b + 24) != device_bytes - kLogstoreBytes)
        return fail("archive-format", EPROTONOSUPPORT);
    const uint64_t limit = device_bytes - kLogstoreBytes;
    h->extent = kHeaderBytes;
    for (size_t i = 0; i < 64; ++i) {
        const auto* p = b + 0x30 + i * 64;
        uint32_t valid = le32(p + 4);
        if (!valid) continue;
        if (valid != 1) return fail("entry-valid", EBADMSG);
        size_t n = strnlen(reinterpret_cast<const char*>(p + 32), 32);
        if (!n || n == 32) return fail("entry-name", EBADMSG);
        std::string name(reinterpret_cast<const char*>(p + 32), n);
        for (unsigned char c : name) if (c < 33 || c > 126) return fail("entry-name", EBADMSG);
        Entry e{name, le32(p + 8), le32(p + 12), le32(p + 16)};
        // Native LK packs ELF-note payloads without sector alignment. The
        // backup pstore and the mini-ELF pstore note legitimately share a name;
        // preserve both in the complete raw archive, without name-based loss.
        if (!e.bytes || e.bytes > e.capacity || e.offset < kHeaderBytes ||
            e.offset > limit || e.capacity > limit - e.offset)
            return fail("entry-bounds", EBADMSG);
        for (const auto& prior : h->entries) {
            if (e.offset < prior.offset + prior.capacity && prior.offset < e.offset + e.capacity)
                return fail("entry-overlap", EBADMSG);
        }
        h->extent = std::max(h->extent, e.offset + e.capacity);
        h->entries.push_back(e);
    }
    const Entry* ram = find(*h, "SYS_RAMCONSOLE_RAW");
    const Entry* pstore = find(*h, "SYS_PSTORE_RAW");
    const Entry* sums = find(*h, "KEDUMP_CRC");
    if (!ram || ram->bytes != 0x800 || !pstore || pstore->bytes != 0xe0000 ||
        !sums || sums->bytes != 8) return fail("fitted-payloads", EXDEV);
    h->present = true;
    return {};
}

Status validate_payload(int source, const Header& h) {
    if (!h.present) return fail("no-archive", ENODATA);
    unsigned char sums[8];
    Status s = read_exact(source, sums, sizeof(sums), find(h, "KEDUMP_CRC")->offset);
    if (!s) return s;
    uint32_t value;
    s = crc(source, *find(h, "SYS_RAMCONSOLE_RAW"), &value);
    if (!s) return s;
    if (value != le32(sums)) return fail("ramconsole-crc", EBADMSG);
    s = crc(source, *find(h, "SYS_PSTORE_RAW"), &value);
    if (!s) return s;
    if (value != le32(sums + 4)) return fail("pstore-crc", EBADMSG);
    return {};
}

Status prepare(int source, int directory, const Header& h, const std::string& boot,
               Prepared* out, const Operations& io) {
    if (!boot_name(boot) || !h.present) return fail("prepare-identity", EINVAL);
    struct stat dir{};
    if (fstat(directory, &dir)) return fail("directory-stat", errno);
    if (!S_ISDIR(dir.st_mode) || dir.st_uid != geteuid() || (dir.st_mode & 0777) != 0700)
        return fail("directory-identity", EPERM);
    Status s = validate_payload(source, h);
    if (s) s = capacity(directory, h.extent);
    if (!s) return s;
    out->header = h;
    out->boot_id = boot;
    const std::string temp = ".partial-" + boot + ".raw";
    out->archive_fd = openat(directory, temp.c_str(), O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (out->archive_fd < 0) return fail("archive-create", errno);
    std::array<unsigned char, kChunk> buffer{};
    for (uint64_t at = 0; at < h.extent;) {
        size_t count = static_cast<size_t>(std::min<uint64_t>(buffer.size(), h.extent - at));
        s = read_exact(source, buffer.data(), count, at);
        if (s) s = write_exact(out->archive_fd, buffer.data(), count, at, io);
        if (!s) return s;
        at += count;
    }
    if (io.sync(out->archive_fd)) return fail("archive-fsync", errno);
    Header copied;
    s = read_header(out->archive_fd, kPartitionBytes, &copied);
    if (!s) return s;
    if (copied.raw != h.raw) return fail("header-changed", ESTALE);
    s = validate_payload(out->archive_fd, copied);
    if (s) s = compare(source, out->archive_fd, h.extent);
    if (s) s = digest(out->archive_fd, 0, h.extent, &out->sha256);
    if (s) s = digest(source, kPartitionBytes - kLogstoreBytes, kLogstoreBytes, &out->footer_sha256);
    if (!s) return s;
    out->archive_name = "expdb-" + out->sha256 + ".raw";
    s = publish(directory, temp, out->archive_name, out->archive_fd, h.extent, io);
    if (!s) return s;
    const std::string manifest = "{\"format\":1,\"source\":\"Lenovo EXPDB saved archive; original boot attribution unproven\","
        "\"captured_on_boot_id\":\"" + boot + "\",\"sha256\":\"" + out->sha256 + "\",\"bytes\":" +
        std::to_string(h.extent) + ",\"logstore_sha256\":\"" + out->footer_sha256 + "\"}\n";
    out->manifest_name = "expdb-" + out->sha256 + "-" + boot + ".json";
    out->manifest_content = manifest;
    const std::string manifest_temp = ".partial-" + boot + ".json";
    int fd = openat(directory, manifest_temp.c_str(), O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0) return fail("manifest-create", errno);
    s = write_exact(fd, manifest.data(), manifest.size(), 0, io);
    if (s) s = publish(directory, manifest_temp, out->manifest_name, fd, manifest.size(), io);
    close(fd);
    if (s) out->ready = true;
    return s;
}

Status consume(int source, int directory, Prepared* p, const Operations& io) {
    if (!p->ready || p->archive_fd < 0 || p->sha256.empty() || p->consumed)
        return fail("consume-admission", EINVAL);
    int manifest = openat(directory, p->manifest_name.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (manifest < 0) return fail("consume-manifest", errno);
    Status s = regular_private(manifest, p->manifest_content.size());
    std::vector<char> text(p->manifest_content.size());
    if (s) s = read_exact(manifest, text.data(), text.size(), 0);
    if (s && memcmp(text.data(), p->manifest_content.data(), text.size())) s = fail("consume-manifest-changed", ESTALE);
    close(manifest);
    if (!s) return s;
    // Reopen the published, durable name rather than trusting an unlinked fd.
    int published = openat(directory, p->archive_name.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (published < 0) return fail("consume-archive", errno);
    s = regular_private(published, p->header.extent);
    if (s) s = compare(source, published, p->header.extent);
    std::string sum;
    if (s) s = digest(published, 0, p->header.extent, &sum);
    if (s && sum != p->sha256) s = fail("consume-digest", EBADMSG);
    close(published);
    if (!s) return s;
    s = digest(source, kPartitionBytes - kLogstoreBytes, kLogstoreBytes, &sum);
    if (!s) return s;
    if (sum != p->footer_sha256) return fail("logstore-changed", ESTALE);
    if (io.sync(directory)) return fail("consume-directory-fsync", errno);
    // Original LK checks this magic before reading any replay payload. Unlike
    // the old 125-MiB eraser, invalidate only these four bytes. Payload and the
    // final 3-MiB logstore remain intact, with a verified durable private copy.
    const uint32_t zero = 0;
    s = write_exact(source, &zero, sizeof(zero), 0, io);
    if (!s) return s;
    if (io.sync(source)) return fail("consume-fsync", errno);
    uint32_t observed = ~0U;
    s = read_exact(source, &observed, sizeof(observed), 0);
    if (!s) return s;
    if (observed) return fail("consume-readback", EIO);
    s = compare(source, p->archive_fd, p->header.extent, sizeof(zero));
    if (s) s = digest(source, kPartitionBytes - kLogstoreBytes, kLogstoreBytes, &sum);
    if (s && sum != p->footer_sha256) s = fail("consume-logstore-readback", EIO);
    if (!s) return s;
    p->consumed = true;
    return {};
}
}  // namespace tb132fu::crashlog
