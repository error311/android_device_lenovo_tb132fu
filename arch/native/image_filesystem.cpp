#include "image_filesystem.h"
#include "support_manifest.h"

extern "C" {
#include <ext2fs/ext2fs.h>
#include <create_inode.h>
}
#ifdef clamp
#undef clamp
#endif
#include <openssl/evp.h>

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <limits>
#include <linux/memfd.h>
#include <memory>
#include <new>
#include <set>
#include <sstream>
#include <sys/syscall.h>
#include <sys/stat.h>
#include <unistd.h>

static_assert(sizeof(off_t) == 8);

namespace archboot {
namespace {
std::string hex(const unsigned char* bytes, size_t length) {
    constexpr char digits[] = "0123456789abcdef";
    std::string result;
    result.reserve(length * 2);
    for (size_t i = 0; i < length; ++i) {
        result += digits[bytes[i] >> 4];
        result += digits[bytes[i] & 15];
    }
    return result;
}

std::string filesystemUuid(ext2_filsys fs) {
    const auto value = hex(fs->super->s_uuid, 16);
    return value.substr(0, 8) + '-' + value.substr(8, 4) + '-' + value.substr(12, 4) + '-' +
           value.substr(16, 4) + '-' + value.substr(20, 12);
}

bool sameFile(const struct stat& a, const struct stat& b) {
    return a.st_dev == b.st_dev && a.st_ino == b.st_ino && a.st_size == b.st_size &&
           a.st_mtim.tv_sec == b.st_mtim.tv_sec && a.st_mtim.tv_nsec == b.st_mtim.tv_nsec &&
           a.st_ctim.tv_sec == b.st_ctim.tv_sec && a.st_ctim.tv_nsec == b.st_ctim.tv_nsec;
}

class Filesystem {
    int descriptor_;
    ImageResult& result_;
    bool writable_;
    io_channel channel_ = nullptr;
public:
    ext2_filsys fs = nullptr;
    Filesystem(int descriptor, ImageResult& result, bool writable)
        : descriptor_(descriptor), result_(result), writable_(writable) {}
    ~Filesystem() { close(); }
    Filesystem(const Filesystem&) = delete;
    Filesystem& operator=(const Filesystem&) = delete;

    bool open(uint64_t bytes, const std::string& uuid, bool allowJournalRecovery = false) {
        struct stat metadata{};
        if (fstat(descriptor_, &metadata)) { result_.add("image-stat", errno); return false; }
        const int flags = fcntl(descriptor_, F_GETFL);
        if (flags < 0) { result_.add("image-flags", errno); return false; }
        if (!S_ISREG(metadata.st_mode) || metadata.st_nlink != 1 || metadata.st_size < 0 ||
            static_cast<uint64_t>(metadata.st_size) != bytes || bytes % 4096 ||
            (writable_ && ((flags & O_ACCMODE) != O_RDWR || allowJournalRecovery))) {
            result_.add("image-admission", EINVAL); return false;
        }
        const std::string path = "/proc/self/fd/" + std::to_string(descriptor_);
        const auto code = ext2fs_open(path.c_str(), EXT2_FLAG_64BITS | (writable_ ? EXT2_FLAG_RW : 0),
                                      0, 0, unix_io_manager, &fs);
        if (code) { result_.add("image-open", code); return false; }
        channel_ = fs->io;
        io_channel_bumpcount(channel_);
        const uint64_t blocks = ext2fs_blocks_count(fs->super);
        if (fs->blocksize != 4096 || blocks > std::numeric_limits<uint64_t>::max() / 4096 ||
            blocks * 4096 != bytes || filesystemUuid(fs) != uuid ||
            (!(fs->super->s_state & EXT2_VALID_FS) && !allowJournalRecovery) ||
            fs->super->s_state & EXT2_ERROR_FS ||
            fs->super->s_journal_dev != 0 ||
            ext2fs_has_feature_journal_dev(fs->super)) {
            result_.add("image-superblock", EINVAL); return false;
        }
        return true;
    }

    void close() noexcept {
        if (!fs) return;
        result_.add("filesystem-close", ext2fs_close_free(&fs));
        if (writable_) result_.add("channel-flush", io_channel_flush(channel_));
        result_.add("channel-close", io_channel_close(channel_));
        channel_ = nullptr;
        if (writable_) {
            int code;
            do { code = fsync(descriptor_); } while (code < 0 && errno == EINTR);
            if (code < 0) result_.add("image-fsync", errno);
        }
    }
};

bool firmwareDirectory(ext2_filsys fs, ext2_ino_t* result, ImageResult& errors) {
    ext2_ino_t parent = EXT2_ROOT_INO;
    for (const char* name : {"usr", "lib", "firmware"}) {
        ext2_ino_t inode = 0;
        auto code = ext2fs_lookup(fs, parent, name, static_cast<int>(std::strlen(name)), nullptr, &inode);
        if (code) { errors.add("firmware-directory", code); return false; }
        struct ext2_inode metadata{};
        code = ext2fs_read_inode(fs, inode, &metadata);
        if (code) { errors.add("directory-inode", code); return false; }
        if (!LINUX_S_ISDIR(metadata.i_mode)) { errors.add("directory-type", ENOTDIR); return false; }
        if (inode_uid(metadata) != 0 || inode_gid(metadata) != 0 || metadata.i_mode & 0022) {
            errors.add("directory-owner", EACCES); return false;
        }
        parent = inode;
    }
    *result = parent;
    return true;
}

bool metadataDirectory(ext2_filsys fs, ext2_ino_t* result, ImageResult& errors) {
    ext2_ino_t parent = EXT2_ROOT_INO;
    for (const char* name : {"usr", "share", "purepixel"}) {
        ext2_ino_t inode = 0;
        auto code = ext2fs_lookup(fs, parent, name, static_cast<int>(std::strlen(name)), nullptr, &inode);
        if (code) { errors.add("metadata-directory", code); return false; }
        struct ext2_inode metadata{};
        code = ext2fs_read_inode(fs, inode, &metadata);
        if (code) { errors.add("metadata-directory-inode", code); return false; }
        if (!LINUX_S_ISDIR(metadata.i_mode) || inode_uid(metadata) || inode_gid(metadata) ||
            metadata.i_mode & 0022) {
            errors.add("metadata-directory-owner", EACCES); return false;
        }
        parent = inode;
    }
    *result = parent;
    return true;
}

bool readMetadata(ext2_filsys fs, ext2_ino_t parent, const char* name, bool optional,
                  std::string* output, ImageResult& errors) {
    output->clear();
    ext2_ino_t inode = 0;
    auto code = ext2fs_lookup(fs, parent, name, static_cast<int>(std::strlen(name)), nullptr, &inode);
    if (optional && code == EXT2_ET_FILE_NOT_FOUND) return true;
    if (code) { errors.add("metadata-lookup", code); return false; }
    struct ext2_inode metadata{};
    code = ext2fs_read_inode(fs, inode, &metadata);
    if (code) { errors.add("metadata-inode", code); return false; }
    if ((metadata.i_mode & 0177777) != 0100644 || inode_uid(metadata) || inode_gid(metadata) ||
        metadata.i_links_count != 1 || !EXT2_I_SIZE(&metadata) || EXT2_I_SIZE(&metadata) > 65536) {
        errors.add("metadata-file-owner", EACCES); return false;
    }
    ext2_file_t file = nullptr;
    code = ext2fs_file_open(fs, inode, 0, &file);
    if (code) { errors.add("metadata-file-open", code); return false; }
    std::string body(static_cast<size_t>(EXT2_I_SIZE(&metadata)), '\0');
    unsigned count = 0;
    code = ext2fs_file_read(file, body.data(), static_cast<unsigned>(body.size()), &count);
    errors.add("metadata-file-read", code);
    errors.add("metadata-file-close", ext2fs_file_close(file));
    if (count != body.size() || body.find('\0') != std::string::npos) errors.add("metadata-file-length", EBADMSG);
    if (!errors.ok()) return false;
    *output = std::move(body);
    return true;
}

bool verifyFile(ext2_filsys fs, ext2_ino_t directory, const FirmwareInput& input,
                int index, ImageResult& errors, uint32_t expectedMode = 0644) {
    ext2_ino_t inode = 0;
    auto code = ext2fs_lookup(fs, directory, input.basename.c_str(),
                              static_cast<int>(input.basename.size()), nullptr, &inode);
    if (code) { errors.add("firmware-lookup", code, index); return false; }
    struct ext2_inode metadata{};
    code = ext2fs_read_inode(fs, inode, &metadata);
    if (code) { errors.add("firmware-inode", code, index); return false; }
    if (static_cast<uint32_t>(metadata.i_mode & 0177777) != (0100000 | expectedMode) || inode_uid(metadata) != 0 ||
        inode_gid(metadata) != 0 || metadata.i_links_count != 1 || EXT2_I_SIZE(&metadata) != input.bytes) {
        errors.add("firmware-metadata", EBADMSG, index); return false;
    }
    std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> digest(EVP_MD_CTX_new(), EVP_MD_CTX_free);
    if (!digest || EVP_DigestInit_ex(digest.get(), EVP_sha256(), nullptr) != 1) {
        errors.add("digest-init", ENOMEM, index); return false;
    }
    ext2_file_t file = nullptr;
    code = ext2fs_file_open(fs, inode, 0, &file);
    if (code) { errors.add("firmware-open", code, index); return false; }
    std::array<unsigned char, 65536> buffer{};
    uint64_t total = 0;
    bool complete = false;
    for (;;) {
        unsigned count = 0;
        code = ext2fs_file_read(file, buffer.data(), static_cast<unsigned>(buffer.size()), &count);
        if (code) { errors.add("firmware-read", code, index); break; }
        if (!count) { complete = total == input.bytes; break; }
        total += count;
        if (total > input.bytes || EVP_DigestUpdate(digest.get(), buffer.data(), count) != 1) break;
    }
    errors.add("firmware-file-close", ext2fs_file_close(file), index);
    std::array<unsigned char, EVP_MAX_MD_SIZE> value{};
    unsigned length = 0;
    if (!complete || EVP_DigestFinal_ex(digest.get(), value.data(), &length) != 1 ||
        length != 32 || hex(value.data(), length) != input.sha256) {
        errors.add("firmware-readback", EBADMSG, index); return false;
    }
    return errors.ok();
}
bool safeSourceRelease(const std::string& release) {
    return release.size() <= 128 && release != "." && release != ".." &&
        std::all_of(release.begin(), release.end(), [](unsigned char c) {
            return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '+' || c == '-';
        });
}
bool supportParent(ext2_filsys fs, const std::string& path, ext2_ino_t* parent,
                   std::string* leaf, int index, ImageResult& errors,
                   const std::string& sourceKernelRelease = {}) {
    if (path.empty() || path.size() > 512 || path.front() == '/' || path.back() == '/') {
        errors.add("support-path", EINVAL, index); return false;
    }
    *parent = EXT2_ROOT_INO;
    size_t start = 0;
    for (;;) {
        const auto end = path.find('/', start);
        const auto component = path.substr(start, end == std::string::npos ? end : end - start);
        if (component.empty() || component == "." || component == ".." || component.size() > 192) {
            errors.add("support-component", EINVAL, index); return false;
        }
        if (end == std::string::npos) { *leaf = component; return true; }
        ext2_ino_t next = 0;
        auto code = ext2fs_lookup(fs, *parent, component.c_str(),
                                  static_cast<int>(component.size()), nullptr, &next);
        if (code) { errors.add("support-parent-lookup", code, index); return false; }
        struct ext2_inode metadata{};
        code = ext2fs_read_inode(fs, next, &metadata);
        if (code) { errors.add("support-parent-inode", code, index); return false; }
        const std::string moduleRoot = "usr/lib/modules/" + sourceKernelRelease;
        const bool legacySource = !sourceKernelRelease.empty() &&
            (metadata.i_mode & 07777) == 0775 &&
            (path.substr(0, end) == moduleRoot || path.substr(0, end).rfind(moduleRoot + "/", 0) == 0);
        if (!LINUX_S_ISDIR(metadata.i_mode) || inode_uid(metadata) || inode_gid(metadata) ||
            ((metadata.i_mode & 0022) && !legacySource)) {
            errors.add("support-parent-owner", EACCES, index); return false;
        }
        *parent = next;
        start = end + 1;
    }
}

bool verifySupportLink(ext2_filsys fs, ext2_ino_t parent, const std::string& name,
                       const std::string& target, int index, ImageResult& errors) {
    ext2_ino_t inode = 0;
    auto code = ext2fs_lookup(fs, parent, name.c_str(), static_cast<int>(name.size()), nullptr, &inode);
    if (code) { errors.add("support-link-lookup", code, index); return false; }
    struct ext2_inode metadata{};
    code = ext2fs_read_inode(fs, inode, &metadata);
    if (code) { errors.add("support-link-inode", code, index); return false; }
    const auto bytes = EXT2_I_SIZE(&metadata);
    if (!LINUX_S_ISLNK(metadata.i_mode) || inode_uid(metadata) || inode_gid(metadata) ||
        metadata.i_links_count != 1 || bytes != target.size() || bytes > 512 || !bytes) {
        errors.add("support-link-owner", EBADMSG, index); return false;
    }
    std::string actual(static_cast<size_t>(bytes), '\0');
    if (ext2fs_is_fast_symlink(&metadata)) {
        if (bytes > sizeof(metadata.i_block)) {
            errors.add("support-fast-link-size", EBADMSG, index); return false;
        }
        std::memcpy(actual.data(), metadata.i_block, static_cast<size_t>(bytes));
    } else {
        ext2_file_t file = nullptr;
        code = ext2fs_file_open(fs, inode, 0, &file);
        if (code) { errors.add("support-link-open", code, index); return false; }
        unsigned count = 0;
        errors.add("support-link-read", ext2fs_file_read(file, actual.data(),
                   static_cast<unsigned>(actual.size()), &count), index);
        errors.add("support-link-close", ext2fs_file_close(file), index);
        if (count != actual.size()) errors.add("support-link-length", EBADMSG, index);
    }
    if (actual != target) errors.add("support-link-target", EBADMSG, index);
    return errors.ok();
}

bool verifyPackageVersion(ext2_filsys fs, const SupportPackage& package,
                          int index, ImageResult& errors) {
    if (package.name.empty() || package.version.empty() ||
        package.name.find('/') != std::string::npos || package.version.find('/') != std::string::npos) {
        errors.add("support-package-identity", EINVAL, index); return false;
    }
    const auto path = "var/lib/pacman/local/" + package.name + '-' + package.version + "/desc";
    ext2_ino_t parent = 0;
    std::string leaf, body;
    if (!supportParent(fs, path, &parent, &leaf, index, errors) ||
        !readMetadata(fs, parent, leaf.c_str(), false, &body, errors)) return false;
    std::istringstream stream(body);
    std::string line;
    unsigned names = 0, versions = 0;
    while (std::getline(stream, line)) {
        if (line == "%NAME%" || line == "%VERSION%") {
            const bool name = line == "%NAME%";
            if (!std::getline(stream, line) || line != (name ? package.name : package.version)) {
                errors.add("support-package-version", ESTALE, index); return false;
            }
            if (name) ++names;
            else ++versions;
        }
    }
    if (names != 1 || versions != 1) {
        errors.add("support-package-description", EBADMSG, index); return false;
    }
    return true;
}
// Inspect the two private, unmounted views independently of the result on the
// removable card. Never follow links or open a device, socket or FIFO. Walk
// iteratively and hash each name beside its metadata and contents. The digest
// stays in this process and is discarded before any writes to the card.
class PreservedFiles {
    ext2_filsys fs_;
    ImageResult& errors_;
    std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> hash_{EVP_MD_CTX_new(), EVP_MD_CTX_free};
    std::unique_ptr<unsigned char[]> buffer_{new (std::nothrow) unsigned char[128 * 1024]};
    std::vector<ext2_ino_t> pending_;
    std::set<ext2_ino_t> directories_;
    uint64_t remaining_ = 256ULL << 30;
    size_t entries_ = 0;

    bool add(const void* value, size_t count) {
        if (EVP_DigestUpdate(hash_.get(), value, count) == 1) return true;
        errors_.add("preserve-digest", EIO);
        return false;
    }
    bool number(uint64_t value) { return add(&value, sizeof(value)); }
    bool enqueue(ext2_ino_t inode, const char* name, size_t length) {
        if (!inode || !length || length > 255 || ++entries_ > 1000000 ||
            std::memchr(name, 0, length) || std::memchr(name, '/', length)) {
            errors_.add("preserve-entry", EINVAL); return false;
        }
        if (!number(length) || !add(name, length)) return false;
        pending_.push_back(inode);
        return true;
    }
    static int child(ext2_ino_t, int kind, ext2_dir_entry* item, int, int, char*, void* data) {
        auto& self = *static_cast<PreservedFiles*>(data);
        if (kind == DIRENT_DOT_FILE || kind == DIRENT_DOT_DOT_FILE) return 0;
        if (kind != DIRENT_OTHER_FILE) {
            self.errors_.add("preserve-directory-entry", EINVAL); return DIRENT_ABORT;
        }
        return self.enqueue(item->inode, item->name, ext2fs_dirent_name_len(item)) ? 0 : DIRENT_ABORT;
    }
    bool content(ext2_ino_t inode, ext2_inode* meta) {
        uint64_t bytes = EXT2_I_SIZE(meta);
        if (bytes > remaining_ || (LINUX_S_ISLNK(meta->i_mode) && (!bytes || bytes > 4096))) {
            errors_.add("preserve-size", EFBIG); return false;
        }
        remaining_ -= bytes;
        if (!number(bytes)) return false;
        if (LINUX_S_ISLNK(meta->i_mode) && ext2fs_is_fast_symlink(meta)) {
            if (bytes > sizeof(meta->i_block)) {
                errors_.add("preserve-symlink", EBADMSG); return false;
            }
            return add(meta->i_block, static_cast<size_t>(bytes));
        }
        ext2_file_t file = nullptr;
        errors_.add("preserve-open", ext2fs_file_open(fs_, inode, 0, &file));
        if (!errors_.ok()) return false;
        while (bytes && errors_.ok()) {
            unsigned want = static_cast<unsigned>(std::min<uint64_t>(bytes, 128 * 1024));
            unsigned got = 0;
            errors_.add("preserve-read", ext2fs_file_read(file, buffer_.get(), want, &got));
            if (!got || got > want) errors_.add("preserve-length", EIO);
            if (!errors_.ok() || !add(buffer_.get(), got)) break;
            bytes -= got;
        }
        errors_.add("preserve-close", ext2fs_file_close(file));
        return errors_.ok();
    }
    bool visit(ext2_ino_t inode) {
        ext2_inode_large info{};
        auto* meta = reinterpret_cast<ext2_inode*>(&info);
        errors_.add("preserve-inode", ext2fs_read_inode_full(fs_, inode, meta, sizeof(info)));
        if (!errors_.ok()) return false;
        if (!number(info.i_mode) || !number(inode_uid(info)) || !number(inode_gid(info)) ||
            !number(info.i_links_count) || !number(info.i_mtime) || !number(info.i_mtime_extra))
            return false;
        if (LINUX_S_ISREG(info.i_mode) || LINUX_S_ISLNK(info.i_mode)) return content(inode, meta);
        if (LINUX_S_ISSOCK(info.i_mode) || LINUX_S_ISFIFO(info.i_mode)) return true;
        if (!LINUX_S_ISDIR(info.i_mode) || !directories_.insert(inode).second) {
            errors_.add("preserve-type", EINVAL); return false;
        }
        errors_.add("preserve-directory", ext2fs_dir_iterate2(fs_, inode, 0, nullptr, child, this));
        return errors_.ok() && number(0);
    }

public:
    PreservedFiles(ext2_filsys fs, ImageResult& errors) : fs_(fs), errors_(errors) {}
    void calculate(std::string* result) {
        if (!buffer_ || !hash_ || EVP_DigestInit_ex(hash_.get(), EVP_sha256(), nullptr) != 1) {
            errors_.add("preserve-start", ENOMEM); return;
        }
        // Same offline paths as initramfs/support-apply.py protected().
        for (const std::string path : {"etc/passwd", "etc/group", "etc/shadow", "etc/gshadow",
                "etc/fstab", "etc/hostname", "etc/machine-id", "etc/modprobe.d/tb132fu-native-bluetooth.conf",
                "home", "root", "var/lib/bluetooth", "var/lib/NetworkManager",
                "var/lib/AccountsService", "var/lib/tb132fu/board-calibration"}) {
            ext2_ino_t parent = EXT2_ROOT_INO;
            if (!number(path.size()) || !add(path.data(), path.size())) return;
            for (size_t start = 0; ; ) {
                auto end = path.find('/', start);
                auto name = path.substr(start, end - start);
                ext2_ino_t inode = 0;
                auto rc = ext2fs_lookup(fs_, parent, name.c_str(), static_cast<int>(name.size()), nullptr, &inode);
                if (rc == EXT2_ET_FILE_NOT_FOUND) {
                    if (!number(0)) return;
                    break;
                }
                if (rc) { errors_.add("preserve-lookup", rc); return; }
                if (end == std::string::npos) {
                    if (!enqueue(inode, name.data(), name.size())) return;
                    break;
                }
                ext2_inode info{};
                errors_.add("preserve-parent", ext2fs_read_inode(fs_, inode, &info));
                if (!errors_.ok()) return;
                if (!LINUX_S_ISDIR(info.i_mode) || inode_uid(info) || inode_gid(info) || info.i_mode & 0022) {
                    errors_.add("preserve-parent-owner", ESTALE); return;
                }
                start = end + 1;
                parent = inode;
            }
            while (!pending_.empty()) {
                const auto inode = pending_.back();
                pending_.pop_back();
                if (!visit(inode)) return;
            }
        }
        unsigned char raw[32];
        unsigned count = 0;
        if (EVP_DigestFinal_ex(hash_.get(), raw, &count) != 1 || count != sizeof(raw)) {
            errors_.add("preserve-end", EIO); return;
        }
        *result = hex(raw, count);
    }
};

}  // namespace

ImageResult hashImagePreservedFiles(int fd, uint64_t bytes, const std::string& uuid, std::string* digest) {
    ImageResult result;
    digest->clear();
    struct stat before{}, after{};
    if (fstat(fd, &before)) { result.add("preserve-stat", errno); return result; }
    Filesystem filesystem(fd, result, false);
    if (filesystem.open(bytes, uuid, true)) {
        PreservedFiles(filesystem.fs, result).calculate(digest);
        if (result.ok() && digest->empty()) result.add("preserve-empty", EIO);
    }
    filesystem.close();
    if (fstat(fd, &after)) result.add("preserve-recheck", errno);
    else if (!sameFile(before, after)) result.add("preserve-changed", ESTALE);
    return result;
}

bool hashRegularFile(int descriptor, uint64_t bytes, std::string* digest,
                     ImageResult* result, const char* operation, int index,
                     HashProgress progress, void* progressContext, HashRead readMode) {
    struct stat before{}, after{};
    if (fstat(descriptor, &before)) { result->add(operation, errno, index); return false; }
    if (!S_ISREG(before.st_mode) || before.st_nlink != 1 || before.st_size < 0 ||
        static_cast<uint64_t>(before.st_size) != bytes || bytes > static_cast<uint64_t>(INT64_MAX)) {
        result->add(operation, EINVAL, index); return false;
    }
    std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> context(EVP_MD_CTX_new(), EVP_MD_CTX_free);
    if (!context || EVP_DigestInit_ex(context.get(), EVP_sha256(), nullptr) != 1) {
        result->add(operation, ENOMEM, index); return false;
    }
    // Batch sequential SD reads for the installed disk. Memory pressure can
    // reduce the batch size without changing the bytes or the hash checks.
    constexpr size_t imageChunk = 1024 * 1024;
    std::array<unsigned char, 65536> small{};
    std::unique_ptr<unsigned char[]> large;
    if (readMode == HashRead::WholeImage && bytes >= imageChunk)
        large.reset(new (std::nothrow) unsigned char[imageChunk]);
    auto* const buffer = large ? large.get() : small.data();
    const size_t capacity = large ? imageChunk : small.size();
    uint64_t offset = 0;
    uint64_t reported = 0;
    if (progress) progress(0, bytes, progressContext);
    while (offset < bytes) {
        const auto count = pread(descriptor, buffer,
            static_cast<size_t>(std::min<uint64_t>(capacity, bytes - offset)), static_cast<off_t>(offset));
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) { result->add(operation, count < 0 ? errno : EIO, index); return false; }
        if (EVP_DigestUpdate(context.get(), buffer, static_cast<size_t>(count)) != 1) {
            result->add(operation, EIO, index); return false;
        }
        offset += static_cast<uint64_t>(count);
        if (progress && offset < bytes && offset - reported >= 8 * 1024 * 1024) {
            progress(offset, bytes, progressContext);
            reported = offset;
        }
    }
    if (fstat(descriptor, &after)) { result->add(operation, errno, index); return false; }
    if (!sameFile(before, after)) { result->add(operation, ESTALE, index); return false; }
    std::array<unsigned char, EVP_MAX_MD_SIZE> value{};
    unsigned length = 0;
    if (EVP_DigestFinal_ex(context.get(), value.data(), &length) != 1 || length != 32) {
        result->add(operation, EIO, index); return false;
    }
    *digest = hex(value.data(), length);
    if (progress) progress(bytes, bytes, progressContext);
    return true;
}

ImageResult inspectImageFilesystem(int descriptor, uint64_t bytes, const std::string& uuid) {
    ImageResult result;
    Filesystem filesystem(descriptor, result, false);
    filesystem.open(bytes, uuid);
    filesystem.close();
    return result;
}

static ImageResult inspectDetails(int descriptor, uint64_t bytes, const std::string& uuid,
                                  ImageDetails* details, bool allowJournalRecovery) {
    ImageResult result;
    if (!details) { result.add("metadata-output", EINVAL); return result; }
    ImageDetails candidate;
    Filesystem filesystem(descriptor, result, false);
    if (filesystem.open(bytes, uuid, allowJournalRecovery)) {
        ext2_ino_t directory = 0;
        if (metadataDirectory(filesystem.fs, &directory, result)) {
            readMetadata(filesystem.fs, directory, "image-release.json", false, &candidate.releaseDocument, result);
            if (result.ok()) readMetadata(filesystem.fs, directory, "kernel-contract.json", true,
                                          &candidate.kernelContractDocument, result);
            if (result.ok()) readMetadata(filesystem.fs, directory, "installation.json", true,
                                          &candidate.installationDocument, result);
            const uint64_t free = ext2fs_free_blocks_count(filesystem.fs->super);
            if (free > bytes / 4096) result.add("metadata-free-blocks", EBADMSG);
            else candidate.usedBytes = bytes - free * 4096;
        }
    }
    filesystem.close();
    if (result.ok()) *details = std::move(candidate);
    return result;
}

ImageResult inspectImageDetails(int descriptor, uint64_t bytes, const std::string& uuid,
                                ImageDetails* details) {
    return inspectDetails(descriptor, bytes, uuid, details, false);
}

ImageResult inspectBootImageDetails(int descriptor, uint64_t bytes, const std::string& uuid,
                                    ImageDetails* details) {
    return inspectDetails(descriptor, bytes, uuid, details, true);
}

ImageResult verifyImageSupportFiles(int descriptor, uint64_t bytes, const std::string& uuid,
                                   const std::vector<SupportPackage>& packages,
                                   bool allowJournalRecovery, const std::string& sourceKernelRelease) {
    ImageResult result;
    struct stat before{}, after{};
    if (fstat(descriptor, &before)) { result.add("support-image-stat", errno); return result; }
    if (packages.empty() || packages.size() > 3) {
        result.add("support-image-package-count", EINVAL); return result;
    }
    if (!safeSourceRelease(sourceKernelRelease)) {
        result.add("support-source-release", EINVAL); return result;
    }
    Filesystem filesystem(descriptor, result, false);
    if (filesystem.open(bytes, uuid, allowJournalRecovery)) {
        struct ext2_inode root{};
        const auto rootCode = ext2fs_read_inode(filesystem.fs, EXT2_ROOT_INO, &root);
        if (rootCode) result.add("support-root-inode", rootCode);
        else if (!LINUX_S_ISDIR(root.i_mode) || inode_uid(root) || inode_gid(root) ||
                 root.i_mode & 0022) result.add("support-root-owner", EACCES);
        int index = 0;
        for (const auto& package : packages) {
            if (!result.ok()) break;
            if (package.files.empty() || package.files.size() > 2048 || package.links.size() > 512) {
                result.add("support-image-inventory", EINVAL); break;
            }
            for (const auto& [name, expected] : package.files) {
                ext2_ino_t parent = 0;
                std::string leaf;
                if (!supportParent(filesystem.fs, name, &parent, &leaf, index, result, sourceKernelRelease)) break;
                const FirmwareInput input{leaf, -1, expected.bytes, expected.sha256};
                if (!verifyFile(filesystem.fs, parent, input, index, result, expected.mode)) break;
                ++index;
            }
            if (!result.ok()) break;
            for (const auto& [name, target] : package.links) {
                ext2_ino_t parent = 0;
                std::string leaf;
                if (!supportParent(filesystem.fs, name, &parent, &leaf, index, result, sourceKernelRelease) ||
                    !verifySupportLink(filesystem.fs, parent, leaf, target, index, result)) break;
                ++index;
            }
            if (!result.ok()) break;
            if (!verifyPackageVersion(filesystem.fs, package, index, result)) break;
        }
    }
    filesystem.close();
    if (fstat(descriptor, &after)) result.add("support-image-recheck", errno);
    else if (!sameFile(before, after)) result.add("support-image-changed", ESTALE);
    return result;
}

ImageResult stampImageInstallation(int descriptor, uint64_t bytes, const std::string& uuid,
                                   const std::string& document) {
    ImageResult result;
    if (document.empty() || document.size() > 65536 || document.find('\0') != std::string::npos) {
        result.add("installation-document", EINVAL); return result;
    }
    const int source = static_cast<int>(syscall(SYS_memfd_create, "arch-install-identity",
                                                MFD_CLOEXEC | MFD_ALLOW_SEALING | MFD_NOEXEC_SEAL));
    if (source < 0) { result.add("installation-memory-file", errno); return result; }
    size_t offset = 0;
    while (offset < document.size()) {
        const auto count = write(source, document.data() + offset, document.size() - offset);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) { result.add("installation-memory-write", count < 0 ? errno : EIO); break; }
        offset += static_cast<size_t>(count);
    }
    if (result.ok() && fcntl(source, F_ADD_SEALS, F_SEAL_WRITE | F_SEAL_GROW | F_SEAL_SHRINK | F_SEAL_SEAL))
        result.add("installation-memory-seal", errno);
    if (result.ok()) {
        Filesystem filesystem(descriptor, result, true);
        if (filesystem.open(bytes, uuid)) {
            ext2_ino_t directory = 0;
            if (metadataDirectory(filesystem.fs, &directory, result)) {
                ext2_ino_t existing = 0;
                auto code = ext2fs_lookup(filesystem.fs, directory, "installation.json", 17, nullptr, &existing);
                if (code != EXT2_ET_FILE_NOT_FOUND) result.add("installation-already-present", code ? code : EEXIST);
                if (result.ok()) result.add("installation-bitmaps", ext2fs_read_bitmaps(filesystem.fs));
                if (result.ok()) {
                    const std::string path = "/proc/self/fd/" + std::to_string(source);
                    result.add("installation-copy", do_write_internal(filesystem.fs, directory, path.c_str(),
                                                                         "installation.json", EXT2_ROOT_INO));
                }
                if (result.ok()) {
                    code = ext2fs_lookup(filesystem.fs, directory, "installation.json", 17, nullptr, &existing);
                    result.add("installation-new-inode", code);
                    if (result.ok()) {
                        struct stat metadata{};
                        metadata.st_mode = S_IFREG | 0644;
                        result.add("installation-mode", set_inode_extra(filesystem.fs, existing, &metadata));
                    }
                }
            }
        }
        filesystem.close();
    }
    if (close(source)) result.add("installation-memory-close", errno);
    if (result.ok()) {
        ImageDetails details;
        result = inspectImageDetails(descriptor, bytes, uuid, &details);
        if (result.ok() && details.installationDocument != document) result.add("installation-readback", EBADMSG);
    }
    return result;
}

ImageResult populateImageFirmware(int descriptor, uint64_t bytes, const std::string& uuid,
                                  const std::vector<FirmwareInput>& firmware) {
    ImageResult result;
    if (firmware.empty() || firmware.size() > 64) { result.add("firmware-count", EINVAL); return result; }
    std::set<std::string> names;
    for (size_t index = 0; index < firmware.size(); ++index) {
        const auto& input = firmware[index];
        if (input.basename.empty() || input.basename.size() > 128 || input.basename == "." ||
            input.basename == ".." || !std::all_of(input.basename.begin(), input.basename.end(), [](char c) {
                return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                       (c >= '0' && c <= '9') || c == '.' || c == '-' || c == '_';
            }) || !names.insert(input.basename).second || !input.bytes || input.bytes > 16 * 1024 * 1024) {
            result.add("firmware-admission", EINVAL, static_cast<int>(index)); return result;
        }
        std::string digest;
        if (!hashRegularFile(input.descriptor, input.bytes, &digest, &result,
                              "firmware-hash", static_cast<int>(index))) return result;
        if (digest != input.sha256) { result.add("firmware-digest", EBADMSG, static_cast<int>(index)); return result; }
    }
    {
        Filesystem filesystem(descriptor, result, true);
        auto finish = [&] { filesystem.close(); return result; };
        if (!filesystem.open(bytes, uuid)) return finish();
        ext2_ino_t directory = 0;
        if (!firmwareDirectory(filesystem.fs, &directory, result)) return finish();
        auto code = ext2fs_read_bitmaps(filesystem.fs);
        if (code) { result.add("image-bitmaps", code); return finish(); }
        for (size_t index = 0; index < firmware.size(); ++index) {
            const auto& input = firmware[index];
            ext2_ino_t ignored = 0;
            code = ext2fs_lookup(filesystem.fs, directory, input.basename.c_str(),
                                 static_cast<int>(input.basename.size()), nullptr, &ignored);
            if (code != EXT2_ET_FILE_NOT_FOUND) {
                result.add("firmware-exists", code ? code : EEXIST, static_cast<int>(index)); return finish();
            }
        }
        for (size_t index = 0; index < firmware.size(); ++index) {
            const auto& input = firmware[index];
            const std::string source = "/proc/self/fd/" + std::to_string(input.descriptor);
            code = do_write_internal(filesystem.fs, directory, source.c_str(), input.basename.c_str(), EXT2_ROOT_INO);
            if (code) { result.add("firmware-copy", code, static_cast<int>(index)); return finish(); }
            ext2_ino_t inode = 0;
            code = ext2fs_lookup(filesystem.fs, directory, input.basename.c_str(),
                                 static_cast<int>(input.basename.size()), nullptr, &inode);
            if (code) { result.add("new-firmware-lookup", code, static_cast<int>(index)); return finish(); }
            struct stat metadata{};
            metadata.st_mode = S_IFREG | 0644;
            code = set_inode_extra(filesystem.fs, inode, &metadata);
            if (code) { result.add("firmware-mode", code, static_cast<int>(index)); return finish(); }
        }
        filesystem.close();
    }
    if (!result.ok()) return result;
    {
        Filesystem filesystem(descriptor, result, false);
        auto finish = [&] { filesystem.close(); return result; };
        if (!filesystem.open(bytes, uuid)) return finish();
        ext2_ino_t directory = 0;
        if (!firmwareDirectory(filesystem.fs, &directory, result)) return finish();
        for (size_t index = 0; index < firmware.size(); ++index) {
            if (!verifyFile(filesystem.fs, directory, firmware[index], static_cast<int>(index), result)) break;
        }
        filesystem.close();
    }
    return result;
}

FilesystemGrowth growImageFilesystem(int descriptor, uint64_t originalBytes, uint64_t selectedBytes,
                                     const std::string& uuid, const FilesystemPrograms& programs) {
    FilesystemGrowth growth;
    if (selectedBytes < originalBytes || selectedBytes % 4096 ||
        selectedBytes > 256ULL * 1024 * 1024 * 1024) {
        growth.result.add("growth-size", EINVAL); return growth;
    }
    const int flags = fcntl(descriptor, F_GETFL);
    if (flags < 0) { growth.result.add("growth-flags", errno); return growth; }
    if ((flags & O_ACCMODE) != O_RDWR) {
        growth.result.add("growth-readonly", EACCES); return growth;
    }
    growth.result = inspectImageFilesystem(descriptor, originalBytes, uuid);
    if (!growth.result.ok()) return growth;
    auto sync = [&] {
        int code;
        do { code = fsync(descriptor); } while (code < 0 && errno == EINTR);
        if (code < 0) growth.result.add("growth-fsync", errno);
        return code == 0;
    };
    auto completed = [&](const ChildResult& child, const char* operation) {
        if (child.spawnError) growth.result.add(operation, child.spawnError);
        else if (child.waitError) growth.result.add(operation, child.waitError);
        else if (!child.exited) growth.result.add(operation, child.signal ? -child.signal : ECHILD);
        else if (child.code) growth.result.add(operation, child.code);
        return child.succeeded();
    };
    const std::string path = "/proc/self/fd/" + std::to_string(descriptor);
    if (selectedBytes != originalBytes) {
        int code;
        do { code = ftruncate(descriptor, static_cast<off_t>(selectedBytes)); }
        while (code < 0 && errno == EINTR);
        if (code < 0) { growth.result.add("growth-allocate", errno); return growth; }
        if (!sync()) return growth;
        struct stat metadata{};
        if (fstat(descriptor, &metadata)) { growth.result.add("growth-stat", errno); return growth; }
        if (metadata.st_size < 0 || static_cast<uint64_t>(metadata.st_size) != selectedBytes) {
            growth.result.add("growth-length", ESTALE); return growth;
        }
        growth.resizeAttempted = true;
        growth.resize = runChild(programs.resize, {path}, {descriptor});
        if (!completed(growth.resize, "resize-child") || !sync()) return growth;
    }
    growth.checkAttempted = true;
    growth.check = runChild(programs.check, {"-f", "-n", path}, {descriptor});
    if (!completed(growth.check, "check-child") || !sync()) return growth;
    growth.result = inspectImageFilesystem(descriptor, selectedBytes, uuid);
    return growth;
}
}  // namespace archboot
