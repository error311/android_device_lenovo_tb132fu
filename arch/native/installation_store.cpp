#include "installation_store.h"
#include "support_manifest.h"
#include "support_store.h"

#include <openssl/evp.h>
#include "boot_core.h"

#include <android-base/unique_fd.h>
#include <json/json.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <csignal>
#include <cstring>
#include <fcntl.h>
#include <memory>
#include <mutex>
#include <new>
#include <set>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/syscall.h>
#include <unistd.h>

namespace archboot {
namespace {
using android::base::unique_fd;
constexpr char kRoot[] = "rootfs.ext4";
constexpr char kJournal[] = "state.json";
constexpr char kTemporary[] = "state.tmp";
static_assert(std::atomic<bool>::is_always_lock_free);
std::atomic<bool> leaseBroken{false};
void onLeaseBreak(int) { leaseBroken.store(true, std::memory_order_relaxed); }

bool same(const struct stat& a, const struct stat& b) {
    return a.st_dev == b.st_dev && a.st_ino == b.st_ino && a.st_size == b.st_size;
}
bool unchanged(const struct stat& a, const struct stat& b) {
    return same(a, b) && a.st_mtim.tv_sec == b.st_mtim.tv_sec &&
           a.st_mtim.tv_nsec == b.st_mtim.tv_nsec && a.st_ctim.tv_sec == b.st_ctim.tv_sec &&
           a.st_ctim.tv_nsec == b.st_ctim.tv_nsec;
}
bool parse(const std::string& text, Json::Value* result) {
    if (text.empty() || text.size() > 65536) return false;
    Json::CharReaderBuilder builder;
    Json::CharReaderBuilder::strictMode(&builder.settings_);
    builder["collectComments"] = false;
    builder["stackLimit"] = 16;
    std::unique_ptr<Json::CharReader> reader(builder.newCharReader());
    std::string error;
    return reader->parse(text.data(), text.data() + text.size(), result, &error) && result->isObject();
}
std::string encode(const InstallationJournal& journal) {
    Json::Value data(Json::objectValue);
    data["version"] = 1;
    data["volume"] = journal.volume; data["volume_identity"] = journal.card;
    data["operation"] = journal.operation; data["kind"] = journal.kind; data["phase"] = journal.phase;
    data["old_id"] = journal.oldId; data["old_build"] = journal.oldBuild;
    data["old_bytes"] = Json::UInt64(journal.oldBytes);
    data["new_build"] = journal.newBuild; data["new_bytes"] = Json::UInt64(journal.newBytes);
    Json::StreamWriterBuilder builder;
    builder["indentation"] = "";
    return Json::writeString(builder, data) + '\n';
}
bool valid(const InstallationJournal& journal) {
    const std::set<std::string> phases{"preparing", "ready", "retired", "published", "cleanup", "deleting", "complete", "cancelled"};
    return validUuid(journal.volume) && journal.card.size() == 32 &&
           journal.card.find_first_not_of("0123456789abcdef") == std::string::npos &&
           validNonce(journal.operation) &&
           (journal.kind == "install" || journal.kind == "reinstall" || journal.kind == "remove") &&
           phases.count(journal.phase) && (journal.oldId.empty() || validNonce(journal.oldId)) &&
           journal.oldBuild.size() <= 104 && journal.newBuild.size() <= 104 &&
           journal.oldBytes <= 256ULL * 1024 * 1024 * 1024 &&
           journal.newBytes <= 256ULL * 1024 * 1024 * 1024 &&
           journal.oldBytes % 4096 == 0 && journal.newBytes % 4096 == 0 &&
           (journal.oldId.empty() == (journal.oldBytes == 0)) &&
           ((journal.kind == "install") == journal.oldId.empty()) &&
           (journal.kind == "remove" || (journal.newBytes && !journal.newBuild.empty()));
}
bool decode(const std::string& text, InstallationJournal* result) {
    Json::Value data;
    if (!parse(text, &data) || data.size() != 11 || !data["version"].isInt() || data["version"].asInt() != 1)
        return false;
    for (const char* name : {"volume", "volume_identity", "operation", "kind", "phase", "old_id", "old_build", "new_build"})
        if (!data[name].isString()) return false;
    for (const char* name : {"old_bytes", "new_bytes"}) if (!data[name].isUInt64()) return false;
    *result = {data["volume"].asString(), data["volume_identity"].asString(), data["operation"].asString(),
               data["kind"].asString(), data["phase"].asString(), data["old_id"].asString(),
               data["old_build"].asString(), data["old_bytes"].asUInt64(),
               data["new_build"].asString(), data["new_bytes"].asUInt64()};
    return valid(*result);
}
bool syncDirectory(int fd, ImageResult* errors) {
    int code;
    do { code = fsync(fd); } while (code < 0 && errno == EINTR);
    if (code < 0) { errors->add("installation-directory-sync", errno); return false; }
    return true;
}
bool checkedClose(unique_fd* fd, ImageResult* errors) {
    if (!fd->ok()) return true;
    if (close(fd->release())) { errors->add("installation-close", errno); return false; }
    return true;
}

struct Slot {
    unique_fd descriptor;
    struct stat identity{};
    bool present = false;
};
bool absent(int directory, const std::string& name, ImageResult* errors) {
    struct stat info{};
    if (fstatat(directory, name.c_str(), &info, AT_SYMLINK_NOFOLLOW) == 0) {
        errors->add("installation-destination-exists", EEXIST); return false;
    }
    if (errno != ENOENT) { errors->add("installation-destination-stat", errno); return false; }
    return true;
}
bool identify(int directory, const std::string& name, Slot* slot, const std::string& expectedId,
              const std::string& build, uint64_t bytes, const std::string& uuid,
              bool partial, ImageResult* errors, bool allowJournalRecovery = false) {
    struct stat parent{};
    if (fstat(directory, &parent)) { errors->add("installation-parent-stat", errno); return false; }
    slot->descriptor.reset(openat(directory, name.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC));
    if (!slot->descriptor.ok()) {
        if (errno == ENOENT) return true;
        errors->add("installation-image-open", errno); return false;
    }
    slot->present = true;
    if (fstat(slot->descriptor.get(), &slot->identity)) { errors->add("installation-image-stat", errno); return false; }
    const auto& s = slot->identity;
    if (!S_ISREG(s.st_mode) || s.st_nlink != 1 || s.st_dev != parent.st_dev || s.st_size < 0 ||
        (partial ? static_cast<uint64_t>(s.st_size) > bytes : static_cast<uint64_t>(s.st_size) != bytes)) {
        errors->add("installation-image-identity", ESTALE); return false;
    }
    ImageDetails details;
    const auto inspected = allowJournalRecovery ?
        inspectBootImageDetails(slot->descriptor.get(), static_cast<uint64_t>(s.st_size), uuid, &details) :
        inspectImageDetails(slot->descriptor.get(), static_cast<uint64_t>(s.st_size), uuid, &details);
    if (!inspected.ok()) {
        if (!partial) { *errors = inspected; return false; }
    } else if (!partial || !details.installationDocument.empty()) {
        Json::Value marker, release;
        if (!parse(details.installationDocument, &marker) || !parse(details.releaseDocument, &release) ||
            !marker["id"].isString() || marker["id"].asString() != expectedId ||
            !marker["build_id"].isString() || marker["build_id"].asString() != build ||
            !release["build_id"].isString() || release["build_id"].asString() != build) {
            errors->add("installation-owner-marker", ESTALE); return false;
        }
    }
    struct stat after{}, named{};
    if (fstat(slot->descriptor.get(), &after) || fstatat(directory, name.c_str(), &named, AT_SYMLINK_NOFOLLOW)) {
        errors->add("installation-image-recheck", errno); return false;
    }
    if (!unchanged(s, after) || !same(after, named)) {
        errors->add("installation-image-changed", ESTALE); return false;
    }
    return true;
}

class Leases {
    std::array<int, 3> descriptors_{{-1, -1, -1}};
    size_t size_ = 0;
    ImageResult& errors_;
public:
    explicit Leases(ImageResult& errors) : errors_(errors) {
        static std::once_flag handler;
        static bool installed = false;
        std::call_once(handler, [] {
            struct sigaction action{};
            action.sa_handler = onLeaseBreak;
            sigemptyset(&action.sa_mask);
            installed = sigaction(SIGIO, &action, nullptr) == 0;
        });
        if (!installed) errors_.add("installation-lease-signal", EIO);
        leaseBroken.store(false, std::memory_order_relaxed);
    }
    ~Leases() { release(); }
    bool add(Slot& slot) {
        if (!errors_.ok()) return false;
        if (!slot.present) return true;
        if (size_ == descriptors_.size() || fcntl(slot.descriptor.get(), F_SETOWN, getpid()) < 0 ||
            fcntl(slot.descriptor.get(), F_SETLEASE, F_WRLCK) < 0) {
            errors_.add("installation-in-use", errno ? errno : EBUSY); return false;
        }
        descriptors_[size_++] = slot.descriptor.get();
        struct stat after{};
        if (fstat(slot.descriptor.get(), &after)) { errors_.add("installation-leased-stat", errno); return false; }
        if (!unchanged(slot.identity, after)) { errors_.add("installation-leased-changed", ESTALE); return false; }
        return check();
    }
    bool check() {
        if (leaseBroken.load(std::memory_order_relaxed)) { errors_.add("installation-lease-break", EBUSY); return false; }
        for (size_t i = 0; i < size_; ++i) if (fcntl(descriptors_[i], F_GETLEASE) != F_WRLCK) {
            errors_.add("installation-lease-lost", EBUSY); return false;
        }
        return true;
    }
    void release() {
        for (size_t i = 0; i < size_; ++i) if (fcntl(descriptors_[i], F_SETLEASE, F_UNLCK) < 0)
            errors_.add("installation-lease-release", errno);
        size_ = 0;
    }
};

bool renameSlot(int directory, const std::string& from, const std::string& to,
                const Slot& source, Leases& leases, ImageResult* errors) {
    struct stat named{}, actual{};
    if (!source.present || !leases.check()) return false;
    if (fstat(source.descriptor.get(), &actual) || fstatat(directory, from.c_str(), &named, AT_SYMLINK_NOFOLLOW)) {
        errors->add("installation-rename-stat", errno); return false;
    }
    if (!same(source.identity, actual) || !same(actual, named)) {
        errors->add("installation-rename-changed", ESTALE); return false;
    }
    if (syscall(SYS_renameat2, directory, from.c_str(), directory, to.c_str(), RENAME_NOREPLACE)) {
        errors->add("installation-rename", errno); return false;
    }
    if (fstatat(directory, to.c_str(), &named, AT_SYMLINK_NOFOLLOW)) {
        errors->add("installation-rename-readback", errno); return false;
    }
    if (!same(actual, named)) { errors->add("installation-rename-changed", ESTALE); return false; }
    return leases.check();
}

bool unlinkSlot(int directory, const std::string& name, Slot* slot, Leases& leases, ImageResult* errors) {
    if (!slot->present || !leases.check()) return false;
    struct stat named{}, actual{};
    if (fstat(slot->descriptor.get(), &actual) || fstatat(directory, name.c_str(), &named, AT_SYMLINK_NOFOLLOW)) {
        errors->add("installation-unlink-stat", errno); return false;
    }
    if (!same(slot->identity, actual) || !same(actual, named) || named.st_nlink != 1) {
        errors->add("installation-unlink-changed", ESTALE); return false;
    }
    if (unlinkat(directory, name.c_str(), 0)) { errors->add("installation-unlink", errno); return false; }
    // exFAT releases its clusters at last close; release leases and the final FD
    // before the parent fsync. No subsequent namespace mutation uses these leases.
    leases.release();
    if (!checkedClose(&slot->descriptor, errors)) return false;
    if (!syncDirectory(directory, errors) || !absent(directory, name, errors)) return false;
    return errors->ok();
}
std::string backupName(const InstallationJournal& journal) { return "b" + journal.operation.substr(0, 14); }
std::string trashName(const InstallationJournal& journal) { return "t" + journal.operation.substr(0, 14); }
}  // namespace

InstallationStore::InstallationStore(int images, int privateState, std::string volume,
                                     std::string card, std::string rootUuid)
    : images_(images), private_(privateState), volume_(std::move(volume)),
      card_(std::move(card)), uuid_(std::move(rootUuid)) {}

bool InstallationStore::active(const InstallationJournal& journal) {
    return !journal.phase.empty() && journal.phase != "complete" && journal.phase != "cancelled";
}
std::string InstallationStore::installedId(const InstallationJournal& journal) {
    if (active(journal)) return {};
    if (journal.phase == "cancelled") return journal.oldId;
    return journal.kind == "remove" ? "" : journal.operation;
}
std::string InstallationStore::stagingName(const InstallationJournal& journal) {
    return "n" + journal.operation.substr(0, 14);
}
bool InstallationStore::admitted(const InstallationJournal& journal) const {
    return valid(journal) && journal.volume == volume_ && journal.card == card_;
}
bool InstallationStore::checkpoint(const char* operation, ImageResult* result) const {
    if (checkpoint_ && !checkpoint_(operation, context_)) {
        result->add("installation-interrupted", EINTR); return false;
    }
    return true;
}

ImageResult InstallationStore::read(InstallationJournal* journal, bool* exists) const {
    ImageResult result;
    *exists = false;
    unique_fd file(openat(private_, kJournal, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC));
    if (!file.ok()) {
        if (errno != ENOENT) result.add("installation-journal-open", errno);
        return result;
    }
    struct stat before{}, after{};
    if (fstat(file.get(), &before)) { result.add("installation-journal-stat", errno); return result; }
    if (!S_ISREG(before.st_mode) || before.st_nlink != 1 || before.st_uid != geteuid() ||
        before.st_mode & 0077 || before.st_size <= 0 || before.st_size > 65536) {
        result.add("installation-journal-owner", EACCES); return result;
    }
    std::string text(static_cast<size_t>(before.st_size), '\0');
    size_t offset = 0;
    while (offset < text.size()) {
        const auto n = pread(file.get(), text.data() + offset, text.size() - offset, static_cast<off_t>(offset));
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) { result.add("installation-journal-read", n < 0 ? errno : EIO); return result; }
        offset += static_cast<size_t>(n);
    }
    if (fstat(file.get(), &after)) { result.add("installation-journal-recheck", errno); return result; }
    if (!unchanged(before, after) || !decode(text, journal) || journal->volume != volume_ || journal->card != card_) {
        result.add("installation-journal-identity", ESTALE); return result;
    }
    *exists = true;
    checkedClose(&file, &result);
    return result;
}

bool InstallationStore::save(const InstallationJournal& journal, ImageResult* result) const {
    if (!admitted(journal)) {
        result->add("installation-journal-admission", EINVAL); return false;
    }
    unique_fd file(openat(private_, kTemporary, O_RDWR | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC));
    if (!file.ok() && errno == ENOENT)
        file.reset(openat(private_, kTemporary, O_RDWR | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600));
    if (!file.ok()) { result->add("installation-journal-create", errno); return false; }
    struct stat s{};
    if (fstat(file.get(), &s)) { result->add("installation-journal-temp-stat", errno); return false; }
    if (!S_ISREG(s.st_mode) || s.st_nlink != 1 || s.st_uid != geteuid() || s.st_mode & 0077) {
        result->add("installation-journal-temp-owner", EACCES); return false;
    }
    const auto body = encode(journal);
    if (ftruncate(file.get(), 0)) { result->add("installation-journal-truncate", errno); return false; }
    size_t offset = 0;
    while (offset < body.size()) {
        const auto n = pwrite(file.get(), body.data() + offset, body.size() - offset, static_cast<off_t>(offset));
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) { result->add("installation-journal-write", n < 0 ? errno : EIO); return false; }
        offset += static_cast<size_t>(n);
    }
    if (fsync(file.get())) { result->add("installation-journal-sync", errno); return false; }
    if (!checkedClose(&file, result)) return false;
    if (renameat(private_, kTemporary, private_, kJournal)) {
        result->add("installation-journal-publish", errno); return false;
    }
    return syncDirectory(private_, result);
}

ImageResult InstallationStore::begin(const std::string& kind, const std::string& operation,
                                     const std::string& expected, const std::string& build,
                                     uint64_t bytes, InstallationJournal* journal) const {
    InstallationJournal previous;
    bool exists = false;
    auto result = read(&previous, &exists);
    if (!result.ok()) return result;
    if (!validNonce(operation) || (exists && active(previous))) {
        result.add("installation-pending", EBUSY); return result;
    }
    const std::string owned = exists ? installedId(previous) : "";
    if (owned != expected) { result.add("installation-selection-changed", ESTALE); return result; }
    InstallationJournal candidate{volume_, card_, operation, kind, "preparing", owned, "", 0, build, bytes};
    if (!owned.empty()) {
        candidate.oldBytes = previous.phase == "cancelled" ? previous.oldBytes : previous.newBytes;
        candidate.oldBuild = previous.phase == "cancelled" ? previous.oldBuild : previous.newBuild;
        Slot root;
        if (!identify(images_, kRoot, &root, owned, candidate.oldBuild, candidate.oldBytes, uuid_, false, &result)) return result;
        if (!root.present) { result.add("installation-owned-root-missing", ENOENT); return result; }
    } else if (!absent(images_, kRoot, &result)) return result;
    if (!valid(candidate)) { result.add("installation-begin-admission", EINVAL); return result; }
    for (const auto& name : {stagingName(candidate), backupName(candidate), trashName(candidate)})
        if (!absent(images_, name, &result)) return result;
    if (save(candidate, &result)) *journal = std::move(candidate);
    return result;
}

ImageResult InstallationStore::createStage(const InstallationJournal& journal, int* descriptor) const {
    ImageResult result;
    *descriptor = -1;
    if (!admitted(journal) || journal.phase != "preparing" || journal.kind == "remove") {
        result.add("installation-stage-admission", EINVAL); return result;
    }
    unique_fd file(openat(images_, stagingName(journal).c_str(),
                          O_RDWR | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600));
    if (!file.ok()) { result.add("installation-stage-create", errno); return result; }
    if (!syncDirectory(images_, &result)) return result;
    *descriptor = file.release();
    return result;
}

ImageResult InstallationStore::ready(InstallationJournal* journal) const {
    ImageResult result;
    if (!admitted(*journal) || journal->phase != "preparing" || journal->kind == "remove") {
        result.add("installation-ready-admission", EINVAL); return result;
    }
    Slot stage;
    if (!identify(images_, stagingName(*journal), &stage, journal->operation, journal->newBuild,
                   journal->newBytes, uuid_, false, &result)) return result;
    if (!stage.present) { result.add("installation-stage-missing", ENOENT); return result; }
    if (!syncDirectory(images_, &result)) return result;
    journal->phase = "ready";
    save(*journal, &result);
    return result;
}

ImageResult InstallationStore::cloneCurrent(int targetDescriptor, const std::string& expected,
                                            const std::vector<SupportPackage>& sourcePackages,
                                            std::string* originalSha256,
                                            CloneProgress progress, void* context,
                                            const SupportSource* qualifiedSource,
                                            CloneReadback readback) const {
    InstallationJournal current;
    bool exists = false;
    auto result = read(&current, &exists);
    if (!result.ok()) return result;
    if (!originalSha256 || !exists || active(current) || installedId(current) != expected ||
        expected.empty() || sourcePackages.size() != 3) {
        result.add("support-clone-admission", EINVAL); return result;
    }
    const uint64_t bytes = current.phase == "cancelled" ? current.oldBytes : current.newBytes;
    const auto build = current.phase == "cancelled" ? current.oldBuild : current.newBuild;
    Slot source, stage;
    Leases leases(result);
    std::string completedHash;
    do {
        if (!result.ok()) break;
        source.descriptor.reset(openat(images_, kRoot, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC));
        if (!source.descriptor.ok()) { result.add("support-clone-source-open", errno); break; }
        source.present = true;
        if (fstat(source.descriptor.get(), &source.identity)) {
            result.add("support-clone-source-stat", errno); break;
        }
        struct stat parent{};
        if (fstat(images_, &parent)) { result.add("support-clone-parent-stat", errno); break; }
        if (!S_ISREG(source.identity.st_mode) || source.identity.st_nlink != 1 ||
            source.identity.st_dev != parent.st_dev || source.identity.st_size < 0 ||
            static_cast<uint64_t>(source.identity.st_size) != bytes || !bytes) {
            result.add("support-clone-source-identity", ESTALE); break;
        }
        ImageDetails details;
        result = inspectBootImageDetails(source.descriptor.get(), bytes, uuid_, &details);
        if (!result.ok()) break;
        Json::Value marker, release;
        if (!parse(details.installationDocument, &marker) || !parse(details.releaseDocument, &release) ||
            marker["id"] != expected || marker["build_id"] != build || release["build_id"] != build) {
            result.add("support-clone-source-owner", ESTALE); break;
        }
        if (qualifiedSource) {
            Json::Value contract;
            if (!parse(details.kernelContractDocument, &contract) ||
                qualifiedSource->imageBuild != build ||
                release["kernel_Image_sha256"] != qualifiedSource->releaseKernelImage ||
                contract["kernel_Image_sha256"] != qualifiedSource->moduleKernelImage ||
                contract["ELF_build_id"] != qualifiedSource->kernelElf ||
                contract["BTF_sha256"] != qualifiedSource->kernelBtf ||
                contract["kernel_release"] != qualifiedSource->kernelRelease) {
                result.add("support-clone-source-contract", ESTALE); break;
            }
        }
        stage.descriptor.reset(fcntl(targetDescriptor, F_DUPFD_CLOEXEC, 3));
        if (!stage.descriptor.ok()) { result.add("support-clone-target-duplicate", errno); break; }
        stage.present = true;
        if (fstat(stage.descriptor.get(), &stage.identity)) {
            result.add("support-clone-target-stat", errno); break;
        }
        const int flags = fcntl(stage.descriptor.get(), F_GETFL);
        if (flags < 0) { result.add("support-clone-target-flags", errno); break; }
        if (!S_ISREG(stage.identity.st_mode) || stage.identity.st_nlink != 1 ||
            stage.identity.st_dev != parent.st_dev || stage.identity.st_size != 0 ||
            (flags & O_ACCMODE) != O_RDWR || same(source.identity, stage.identity)) {
            result.add("support-clone-target-identity", ESTALE); break;
        }
        // libext2fs opens its own file description. Finish that inspection
        // before taking the write lease; add() then rechecks the complete
        // pre-inspection identity and all subsequent data I/O uses these FDs.
        result = verifyImageSupportFiles(source.descriptor.get(), bytes, uuid_, sourcePackages, true,
            qualifiedSource ? qualifiedSource->kernelRelease : std::string{});
        if (!result.ok() || !leases.add(source) || !leases.add(stage)) break;
        std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> input(EVP_MD_CTX_new(), EVP_MD_CTX_free);
        std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> output(nullptr, EVP_MD_CTX_free);
        const bool verifyNow = readback == CloneReadback::VerifyNow;
        if (verifyNow) output.reset(EVP_MD_CTX_new());
        // Batch sequential SD I/O while checking cancellation and leases at each chunk.
        constexpr size_t cloneChunkBytes = 1024 * 1024;
        std::unique_ptr<unsigned char[]> buffer(new (std::nothrow) unsigned char[cloneChunkBytes]);
        if (!input || !buffer || EVP_DigestInit_ex(input.get(), EVP_sha256(), nullptr) != 1 ||
            (verifyNow && (!output || EVP_DigestInit_ex(output.get(), EVP_sha256(), nullptr) != 1))) {
            result.add("support-clone-digest-init", ENOMEM); break;
        }
        if (ftruncate(stage.descriptor.get(), static_cast<off_t>(bytes))) {
            result.add("support-clone-size", errno); break;
        }
        uint64_t offset = 0;
        while (offset < bytes && result.ok()) {
            if (!leases.check()) break;
            if (progress && !progress(offset, bytes, false, context)) {
                result.add("support-clone-cancelled", ECANCELED); break;
            }
            const size_t request = static_cast<size_t>(std::min<uint64_t>(cloneChunkBytes, bytes - offset));
            ssize_t count;
            do { count = pread(source.descriptor.get(), buffer.get(), request, static_cast<off_t>(offset)); }
            while (count < 0 && errno == EINTR);
            if (count <= 0) { result.add("support-clone-read", count < 0 ? errno : EIO); break; }
            size_t written = 0;
            while (written < static_cast<size_t>(count)) {
                const auto n = pwrite(stage.descriptor.get(), buffer.get() + written,
                    static_cast<size_t>(count) - written, static_cast<off_t>(offset + written));
                if (n < 0 && errno == EINTR) continue;
                if (n <= 0) { result.add("support-clone-write", n < 0 ? errno : EIO); break; }
                written += static_cast<size_t>(n);
            }
            if (!result.ok()) break;
            if (EVP_DigestUpdate(input.get(), buffer.get(), static_cast<size_t>(count)) != 1) {
                result.add("support-clone-input-digest", EIO); break;
            }
            offset += static_cast<uint64_t>(count);
        }
        if (!result.ok()) break;
        if (fsync(stage.descriptor.get())) { result.add("support-clone-fsync", errno); break; }
        offset = 0;
        while (verifyNow && offset < bytes && result.ok()) {
            if (!leases.check()) break;
            if (progress && !progress(offset, bytes, true, context)) {
                result.add("support-clone-verify-cancelled", ECANCELED); break;
            }
            const size_t request = static_cast<size_t>(std::min<uint64_t>(cloneChunkBytes, bytes - offset));
            ssize_t count;
            do { count = pread(stage.descriptor.get(), buffer.get(), request, static_cast<off_t>(offset)); }
            while (count < 0 && errno == EINTR);
            if (count <= 0) { result.add("support-clone-readback", count < 0 ? errno : EIO); break; }
            if (EVP_DigestUpdate(output.get(), buffer.get(), static_cast<size_t>(count)) != 1) {
                result.add("support-clone-output-digest", EIO); break;
            }
            offset += static_cast<uint64_t>(count);
        }
        if (!result.ok()) break;
        std::array<unsigned char, EVP_MAX_MD_SIZE> left{}, right{};
        unsigned leftSize = 0, rightSize = 0;
        if (EVP_DigestFinal_ex(input.get(), left.data(), &leftSize) != 1 || leftSize != 32 ||
            (verifyNow && (EVP_DigestFinal_ex(output.get(), right.data(), &rightSize) != 1 ||
                           rightSize != 32 || std::memcmp(left.data(), right.data(), 32)))) {
            result.add("support-clone-byte-identity", EBADMSG); break;
        }
        struct stat after{}, named{}, targetAfter{};
        if (fstat(stage.descriptor.get(), &targetAfter)) {
            result.add("support-clone-target-recheck", errno); break;
        }
        if (stage.identity.st_dev != targetAfter.st_dev || stage.identity.st_ino != targetAfter.st_ino ||
            targetAfter.st_nlink != 1 || targetAfter.st_size < 0 ||
            static_cast<uint64_t>(targetAfter.st_size) != bytes) {
            result.add("support-clone-target-changed", ESTALE); break;
        }
        if (fstat(source.descriptor.get(), &after) || fstatat(images_, kRoot, &named, AT_SYMLINK_NOFOLLOW)) {
            result.add("support-clone-source-recheck", errno); break;
        }
        if (!unchanged(source.identity, after) || !same(after, named) || after.st_nlink != 1 ||
            !leases.check()) { result.add("support-clone-source-changed", ESTALE); break; }
        constexpr char digits[] = "0123456789abcdef";
        for (unsigned i = 0; i < 32; ++i) {
            completedHash += digits[left[i] >> 4];
            completedHash += digits[left[i] & 15];
        }
    } while (false);
    leases.release();
    checkedClose(&source.descriptor, &result);
    checkedClose(&stage.descriptor, &result);
    if (result.ok()) *originalSha256 = std::move(completedHash);
    return result;
}

ImageResult InstallationStore::commit(InstallationJournal* journal,
                                       const std::string& expectedOriginalSha256,
                                       const std::vector<SupportPackage>* expectedSupport,
                                       HashProgress progress, void* progressContext) const {
    ImageResult result;
    if (!admitted(*journal) || (journal->kind == "remove" ? journal->phase != "preparing" : journal->phase != "ready")) {
        result.add("installation-commit-admission", EINVAL); return result;
    }
    Slot root, stage;
    if (!journal->oldId.empty()) {
        if (!identify(images_, kRoot, &root, journal->oldId, journal->oldBuild, journal->oldBytes, uuid_, false, &result)) return result;
        if (!root.present) { result.add("installation-root-missing", ENOENT); return result; }
    } else if (!absent(images_, kRoot, &result)) return result;
    if (journal->kind != "remove") {
        if (!identify(images_, stagingName(*journal), &stage, journal->operation,
                       journal->newBuild, journal->newBytes, uuid_, false, &result)) return result;
        if (!stage.present) { result.add("installation-stage-missing", ENOENT); return result; }
    }
    if (expectedSupport) {
        if (expectedOriginalSha256.empty() || expectedSupport->size() != 3 || !stage.present) {
            result.add("support-target-admission", EINVAL); return result;
        }
        // Inspect before acquiring the write lease, then add() rechecks the
        // pre-inspection inode/timestamps and keeps it stable through publish.
        result = verifyImageSupportFiles(stage.descriptor.get(),
            static_cast<uint64_t>(stage.identity.st_size), uuid_, *expectedSupport);
        if (!result.ok()) return result;
    }
    Leases leases(result);
    if (!leases.add(root) || !leases.add(stage)) return result;
    if (!expectedOriginalSha256.empty()) {
        if (!root.present || expectedOriginalSha256.size() != 64 ||
            expectedOriginalSha256.find_first_not_of("0123456789abcdef") != std::string::npos) {
            result.add("support-original-digest-admission", EINVAL); return result;
        }
        std::string actual;
        if (!hashRegularFile(root.descriptor.get(), static_cast<uint64_t>(root.identity.st_size),
                              &actual, &result, "support-original-recheck", -1,
                              progress, progressContext, HashRead::WholeImage) || !leases.check()) return result;
        if (actual != expectedOriginalSha256) {
            result.add("support-original-modified", ESTALE); return result;
        }
    }
    if (journal->kind == "remove") {
        if (!renameSlot(images_, kRoot, trashName(*journal), root, leases, &result) ||
            !checkpoint("remove-renamed", &result) || !syncDirectory(images_, &result) ||
            !checkpoint("remove-synced", &result)) return result;
        journal->phase = "deleting";
        if (!save(*journal, &result) || !checkpoint("remove-deleting", &result)) return result;
        if (!unlinkSlot(images_, trashName(*journal), &root, leases, &result)) return result;
    } else {
        if (root.present) {
            if (!renameSlot(images_, kRoot, backupName(*journal), root, leases, &result) ||
                !checkpoint("old-renamed", &result) || !syncDirectory(images_, &result) ||
                !checkpoint("old-synced", &result)) return result;
            journal->phase = "retired";
            if (!save(*journal, &result) || !checkpoint("old-recorded", &result)) return result;
        }
        if (!renameSlot(images_, stagingName(*journal), kRoot, stage, leases, &result) ||
            !checkpoint("new-renamed", &result) || !syncDirectory(images_, &result) ||
            !checkpoint("new-synced", &result)) return result;
        journal->phase = "published";
        if (!save(*journal, &result) || !checkpoint("new-recorded", &result)) return result;
        if (root.present) {
            journal->phase = "cleanup";
            if (!save(*journal, &result) || !checkpoint("cleanup-recorded", &result)) return result;
            if (!unlinkSlot(images_, backupName(*journal), &root, leases, &result)) return result;
        }
    }
    leases.release();
    checkedClose(&root.descriptor, &result); checkedClose(&stage.descriptor, &result);
    if (!result.ok() || !checkpoint("namespace-complete", &result)) return result;
    journal->phase = "complete";
    save(*journal, &result);
    return result;
}

ImageResult InstallationStore::recover(InstallationJournal* journal) const {
    ImageResult result;
    if (!admitted(*journal)) { result.add("installation-recovery-admission", EINVAL); return result; }
    if (!active(*journal)) return result;
    // Determine the actual namespace after any failed rename/fsync. Never replay
    // a pathname operation solely because a saved phase says it did not happen.
    Slot rootOld, rootNew, stage, old;
    struct stat named{};
    const bool rootExists = fstatat(images_, kRoot, &named, AT_SYMLINK_NOFOLLOW) == 0;
    if (!rootExists && errno != ENOENT) { result.add("installation-recovery-root", errno); return result; }
    bool isNew = false;
    if (rootExists && journal->kind != "remove" && journal->phase != "preparing") {
        ImageResult probe;
        isNew = identify(images_, kRoot, &rootNew, journal->operation, journal->newBuild,
                          journal->newBytes, uuid_, false, &probe) && rootNew.present;
        if (!isNew) rootNew.descriptor.reset();
    }
    if (isNew) {
        if (!absent(images_, stagingName(*journal), &result)) return result;
        if (!journal->oldId.empty()) {
            if (!identify(images_, backupName(*journal), &old, journal->oldId, journal->oldBuild,
                           journal->oldBytes, uuid_, false, &result)) return result;
            if (!old.present && journal->phase != "cleanup") {
                result.add("installation-rollback-missing", ENOENT); return result;
            }
        }
        Leases leases(result);
        if (!leases.add(rootNew) || !leases.add(old) || !syncDirectory(images_, &result)) return result;
        if (old.present) {
            journal->phase = "cleanup";
            if (!save(*journal, &result) || !unlinkSlot(images_, backupName(*journal), &old, leases, &result)) return result;
        }
        leases.release();
        checkedClose(&rootNew.descriptor, &result);
        if (!result.ok()) return result;
        journal->phase = "complete";
        save(*journal, &result);
        return result;
    }
    if (rootExists) {
        if (journal->oldId.empty()) { result.add("installation-recovery-foreign-root", EEXIST); return result; }
        if (!identify(images_, kRoot, &rootOld, journal->oldId, journal->oldBuild,
                       journal->oldBytes, uuid_, false, &result)) return result;
    }
    const auto retiredName = journal->kind == "remove" ? trashName(*journal) : backupName(*journal);
    if (!journal->oldId.empty() && !identify(images_, retiredName, &old, journal->oldId, journal->oldBuild,
                                            journal->oldBytes, uuid_, false, &result)) return result;
    if (rootOld.present && old.present) { result.add("installation-ambiguous-roots", ESTALE); return result; }
    if (!rootOld.present && !old.present && !journal->oldId.empty()) {
        if (journal->kind == "remove" && journal->phase == "deleting") {
            if (!syncDirectory(images_, &result)) return result;
            journal->phase = "complete";
            save(*journal, &result);
            return result;
        }
        result.add("installation-previous-root-missing", ENOENT); return result;
    }
    if (journal->kind != "remove" && !identify(images_, stagingName(*journal), &stage,
        journal->operation, journal->newBuild, journal->newBytes, uuid_, journal->phase == "preparing", &result)) return result;
    Leases leases(result);
    if (!leases.add(rootOld) || !leases.add(old) || !leases.add(stage)) return result;
    if (old.present) {
        if (!renameSlot(images_, retiredName, kRoot, old, leases, &result) ||
            !syncDirectory(images_, &result)) return result;
    }
    if (stage.present && !unlinkSlot(images_, stagingName(*journal), &stage, leases, &result)) return result;
    leases.release();
    checkedClose(&rootOld.descriptor, &result); checkedClose(&old.descriptor, &result);
    if (!result.ok()) return result;
    journal->phase = "cancelled";
    save(*journal, &result);
    return result;
}
namespace {
constexpr char kSupportJournal[] = "support-state.json";
constexpr char kSupportTemporary[] = "support-state.tmp";

bool supportDigest(const std::string& value) {
    return value.size() == 64 && value.find_first_not_of("0123456789abcdef") == std::string::npos;
}

bool validSupport(const SupportUpdateJournal& j) {
    const std::set<std::string> phases{"copying", "prepared", "requested", "handoff", "complete", "cancelled", "conflict"};
    bool state = phases.count(j.phase) && (j.originalSha256.empty() || supportDigest(j.originalSha256)) &&
                 (j.phase == "copying" || j.phase == "cancelled" || supportDigest(j.originalSha256));
    if (j.snapshot) {
        const bool anchored = supportDigest(j.sourceAnchor);
        const bool empty = j.originalSha256.empty() && j.stageSha256.empty() && j.undoSha256.empty();
        const bool backed = supportDigest(j.originalSha256) && supportDigest(j.stageSha256) &&
                            j.originalSha256 != j.stageSha256 && supportDigest(j.undoSha256);
        state = snapshot::diskSize(j.bytes) && (
            ((j.phase == "copying" || j.phase == "cancelled") && empty && (j.sourceAnchor.empty() || anchored)) ||
            ((j.phase == "prepared" || j.phase == "requested") && anchored && empty) ||
            ((j.phase == "applying" || j.phase == "rolling_back" || j.phase == "published" ||
              j.phase == "restored" || j.phase == "complete" || j.phase == "cancelled") && anchored && backed));
    } else if (!j.sourceAnchor.empty() || !j.stageSha256.empty() || !j.undoSha256.empty()) return false;
    return validUuid(j.volume) && validNonce(j.card) && validNonce(j.operation) && validNonce(j.parentId) &&
           !j.imageBuild.empty() && j.imageBuild.size() <= 104 && (j.imageBuild.rfind("preview-", 0) == 0 || j.imageBuild.rfind("release-", 0) == 0) &&
           j.bytes > 0 && j.bytes <= 256ULL * 1024 * 1024 * 1024 && j.bytes % 4096 == 0 &&
           j.supportId.rfind("support-", 0) == 0 && j.supportId.size() <= 104 &&
           supportDigest(j.manifestSha256) && supportDigest(j.targetImage) && j.sourceIndex < kMaxSupportSources &&
           state;
}

std::string encodeSupport(const SupportUpdateJournal& j) {
    Json::Value v;
    v["version"] = j.snapshot ? 2 : 1;
    if (j.snapshot) {
        v["source_anchor_sha256"] = j.sourceAnchor;
        v["stage_sha256"] = j.stageSha256;
        v["undo_sha256"] = j.undoSha256;
    }
    v["volume"] = j.volume; v["card_id"] = j.card; v["operation"] = j.operation;
    v["parent_id"] = j.parentId; v["image_build"] = j.imageBuild; v["image_bytes"] = Json::UInt64(j.bytes);
    v["support_id"] = j.supportId; v["manifest_sha256"] = j.manifestSha256; v["target_image_sha256"] = j.targetImage;
    v["original_sha256"] = j.originalSha256; v["source_index"] = j.sourceIndex; v["phase"] = j.phase;
    Json::StreamWriterBuilder writer; writer["indentation"] = "";
    return Json::writeString(writer, v) + '\n';
}

bool decodeSupport(const std::string& body, SupportUpdateJournal* output) {
    Json::Value v;
    if (!parse(body, &v) || !v["version"].isInt() ||
        !((v.size() == 13 && v["version"].asInt() == 1) ||
          (v.size() == 16 && v["version"].asInt() == 2)) ||
        !v["image_bytes"].isUInt64() || !v["source_index"].isUInt())
        return false;
    for (const char* key : {"volume", "card_id", "operation", "parent_id", "image_build", "support_id",
                            "manifest_sha256", "target_image_sha256", "original_sha256", "phase"})
        if (!v[key].isString()) return false;
    SupportUpdateJournal j{v["volume"].asString(), v["card_id"].asString(), v["operation"].asString(),
        v["parent_id"].asString(), v["image_build"].asString(), v["image_bytes"].asUInt64(),
        v["support_id"].asString(), v["manifest_sha256"].asString(), v["target_image_sha256"].asString(),
        v["original_sha256"].asString(), v["source_index"].asUInt(), v["phase"].asString()};
    if (v["version"].asInt() == 2) {
        for (const auto* key : {"source_anchor_sha256", "stage_sha256", "undo_sha256"})
            if (!v[key].isString()) return false;
        j.snapshot = true;
        j.sourceAnchor = v["source_anchor_sha256"].asString();
        j.stageSha256 = v["stage_sha256"].asString();
        j.undoSha256 = v["undo_sha256"].asString();
    }
    if (!validSupport(j)) return false;
    *output = std::move(j);
    return true;
}
}  // namespace

SupportUpdateStore::SupportUpdateStore(int images, int privateState, std::string volume,
                                      std::string card, std::string rootUuid)
    : images_(images), private_(privateState), volume_(std::move(volume)),
      card_(std::move(card)), uuid_(std::move(rootUuid)) {}

bool SupportUpdateStore::active(const SupportUpdateJournal& journal) {
    return !journal.phase.empty() && journal.phase != "complete" && journal.phase != "cancelled";
}

std::string SupportUpdateStore::stagingName(const SupportUpdateJournal& journal) {
    return "u" + journal.operation.substr(0, 14);
}

ImageResult SupportUpdateStore::read(SupportUpdateJournal* journal, bool* exists) const {
    ImageResult result;
    *exists = false;
    unique_fd file(openat(private_, kSupportJournal, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC));
    if (!file.ok()) {
        if (errno != ENOENT) result.add("support-journal-open", errno);
        return result;
    }
    struct stat before{}, after{}, named{};
    if (fstat(file.get(), &before)) result.add("support-journal-stat", errno);
    else if (!S_ISREG(before.st_mode) || before.st_nlink != 1 || before.st_uid != geteuid() ||
             before.st_mode & 0077 || before.st_size <= 0 || before.st_size > 8192)
        result.add("support-journal-owner", EACCES);
    std::string body;
    if (result.ok()) {
        body.resize(static_cast<size_t>(before.st_size));
        size_t offset = 0;
        while (offset < body.size()) {
            const auto n = ::read(file.get(), body.data() + offset, body.size() - offset);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) { result.add("support-journal-read", n < 0 ? errno : EIO); break; }
            offset += static_cast<size_t>(n);
        }
        if (fstat(file.get(), &after) || fstatat(private_, kSupportJournal, &named, AT_SYMLINK_NOFOLLOW))
            result.add("support-journal-recheck", errno);
        else if (!unchanged(before, after) || !same(after, named) || after.st_nlink != 1)
            result.add("support-journal-changed", ESTALE);
    }
    checkedClose(&file, &result);
    if (!result.ok()) return result;
    SupportUpdateJournal value;
    if (!decodeSupport(body, &value) || value.volume != volume_ || value.card != card_) {
        result.add("support-journal-context", ESTALE); return result;
    }
    *journal = std::move(value);
    *exists = true;
    return result;
}

bool SupportUpdateStore::admitted(const SupportUpdateJournal& journal) const {
    SupportUpdateJournal current; bool exists = false;
    const auto result = read(&current, &exists);
    return result.ok() && exists && validSupport(journal) && encodeSupport(current) == encodeSupport(journal);
}

bool SupportUpdateStore::save(const SupportUpdateJournal& journal, ImageResult* errors) const {
    if (!validSupport(journal) || journal.volume != volume_ || journal.card != card_) {
        errors->add("support-journal-admission", EINVAL); return false;
    }
    unique_fd file(openat(private_, kSupportTemporary, O_WRONLY | O_CREAT | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC, 0600));
    if (!file.ok()) { errors->add("support-journal-create", errno); return false; }
    struct stat metadata{};
    if (fstat(file.get(), &metadata)) errors->add("support-journal-temp-stat", errno);
    else if (!S_ISREG(metadata.st_mode) || metadata.st_nlink != 1 || metadata.st_uid != geteuid() ||
             metadata.st_mode & 0077) errors->add("support-journal-temp-owner", EACCES);
    const auto body = encodeSupport(journal);
    if (errors->ok() && ftruncate(file.get(), 0)) errors->add("support-journal-truncate", errno);
    size_t offset = 0;
    while (errors->ok() && offset < body.size()) {
        const auto n = write(file.get(), body.data() + offset, body.size() - offset);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) { errors->add("support-journal-write", n < 0 ? errno : EIO); break; }
        offset += static_cast<size_t>(n);
    }
    if (errors->ok() && fsync(file.get())) errors->add("support-journal-file-sync", errno);
    checkedClose(&file, errors);
    if (!errors->ok()) return false;
    if (renameat(private_, kSupportTemporary, private_, kSupportJournal)) {
        errors->add("support-journal-publish", errno); return false;
    }
    return syncDirectory(private_, errors);
}

bool SupportUpdateStore::snapshotFits(int directory, uint64_t bytes) {
    struct statvfs space{};
    if (!snapshot::diskSize(bytes) || fstatvfs(directory, &space) || !space.f_frsize) return false;
    const uint64_t need = bytes + snapshot::fileLimit + snapshot::reserve;
    return uint64_t(space.f_bavail) >= need / space.f_frsize + (need % space.f_frsize != 0);
}

ImageResult SupportUpdateStore::begin(const SupportManifest& manifest, const std::string& manifestSha256,
                                      uint32_t sourceIndex, const std::string& operation,
                                      const std::string& expectedInstalledId,
                                      SupportUpdateJournal* journal, bool fast) const {
    SupportUpdateJournal previous; bool exists = false;
    auto result = read(&previous, &exists);
    if (!result.ok()) return result;
    if (!validNonce(operation) || !validNonce(expectedInstalledId) || !supportDigest(manifestSha256) ||
        manifest.rootUuid != uuid_ || manifest.packages.size() != 3 ||
        manifest.sources.size() > kMaxSupportSources || sourceIndex >= manifest.sources.size() ||
        !manifest.sources[sourceIndex].hasPayloads() ||
        (exists && (active(previous) || previous.operation == operation))) {
        result.add("support-update-admission", EINVAL); return result;
    }
    InstallationStore installed(images_, private_, volume_, card_, uuid_);
    InstallationJournal base; bool managed = false;
    result = installed.read(&base, &managed);
    if (!result.ok()) return result;
    if (!managed || InstallationStore::active(base) ||
        InstallationStore::installedId(base) != expectedInstalledId) {
        result.add("support-update-unmanaged-or-active", ESTALE); return result;
    }
    const auto bytes = base.phase == "cancelled" ? base.oldBytes : base.newBytes;
    const auto build = base.phase == "cancelled" ? base.oldBuild : base.newBuild;
    SupportUpdateJournal value{volume_, card_, operation, expectedInstalledId, build, bytes,
        manifest.id, manifestSha256, manifest.kernelImage, "", sourceIndex, "copying"};
    value.snapshot = fast;
    if (fast && (!manifest.allowSnapshot || !snapshotFits(private_, bytes))) {
        result.add("snapshot-private-space", manifest.allowSnapshot ? ENOSPC : EINVAL); return result;
    }
    if (!validSupport(value) || manifest.sources[sourceIndex].imageBuild != build) {
        result.add("support-update-source-selection", ESTALE); return result;
    }
    struct statvfs space{};
    if (fstatvfs(images_, &space)) { result.add("support-update-space-stat", errno); return result; }
    uint64_t downloads = 0;
    for (const auto& package : manifest.packages) {
        if (package.bytes > 512ULL * 1024 * 1024 || downloads > 512ULL * 1024 * 1024 - package.bytes) {
            result.add("support-update-download-size", EOVERFLOW); return result;
        }
        downloads += package.bytes;
    }
    const uint64_t required = (fast ? snapshot::fileLimit : bytes) + downloads + 32ULL * 1024 * 1024;
    if (space.f_frsize == 0 || static_cast<uint64_t>(space.f_bavail) <
        required / space.f_frsize + (required % space.f_frsize ? 1 : 0)) {
        result.add("support-update-space", ENOSPC); return result;
    }
    if (!absent(images_, stagingName(value), &result)) return result;
    if (save(value, &result)) *journal = std::move(value);
    return result;
}

ImageResult SupportUpdateStore::copy(SupportUpdateJournal* journal, const SupportManifest& manifest,
                                     InstallationStore::CloneProgress progress, void* context,
                                     InstallationStore::CloneReadback readback) const {
    ImageResult result;
    if (!admitted(*journal) || journal->phase != "copying" || journal->supportId != manifest.id ||
        journal->targetImage != manifest.kernelImage || manifest.sources.size() > kMaxSupportSources ||
        journal->sourceIndex >= manifest.sources.size() || !manifest.sources[journal->sourceIndex].hasPayloads()) {
        result.add("support-update-copy-admission", ESTALE); return result;
    }
    if (journal->snapshot) {
        Slot image;
        if (!manifest.allowSnapshot || !identify(images_, kRoot, &image, journal->parentId,
                journal->imageBuild, journal->bytes, uuid_, false, &result, true) || !image.present) {
            if (result.ok()) result.add("snapshot-source-selection", ESTALE);
            return result;
        }
        const auto& source = manifest.sources[journal->sourceIndex];
        if (source.imageBuild != journal->imageBuild) {
            result.add("snapshot-source-family", ESTALE); return result;
        }
        result = verifyImageSupportFiles(image.descriptor.get(), journal->bytes, uuid_,
                                         *source.payloads, true, source.kernelRelease);
        if (result.ok()) {
            Leases leases(result);
            if (leases.add(image)) {
                result.add("snapshot-source-anchor", snapshot::anchor(
                    image.descriptor.get(), journal->bytes, &journal->sourceAnchor));
                leases.check();
            }
            leases.release();
        }
        checkedClose(&image.descriptor, &result);
        if (result.ok()) {
            journal->phase = "prepared";
            save(*journal, &result);
        }
        return result;
    }
    unique_fd stage(openat(images_, stagingName(*journal).c_str(), O_RDWR | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600));
    if (!stage.ok()) { result.add("support-update-stage-create", errno); return result; }
    if (syncDirectory(images_, &result)) {
        const auto& source = manifest.sources[journal->sourceIndex];
        InstallationStore installed(images_, private_, volume_, card_, uuid_);
        std::string hash;
        result = installed.cloneCurrent(stage.get(), journal->parentId, *source.payloads, &hash,
                                        progress, context, &source, readback);
        if (result.ok()) {
            journal->originalSha256 = std::move(hash);
            journal->phase = "prepared";
        }
    }
    checkedClose(&stage, &result);
    if (result.ok() && syncDirectory(images_, &result)) save(*journal, &result);
    return result;
}

ImageResult SupportUpdateStore::requested(SupportUpdateJournal* journal) const {
    ImageResult result;
    if (!admitted(*journal) || journal->phase != "prepared") {
        result.add("support-update-request-admission", ESTALE); return result;
    }
    journal->phase = "requested";
    save(*journal, &result);
    return result;
}

namespace {
bool supportMetadata(int descriptor, const std::string& uuid, const SupportUpdateJournal& journal,
                     const SupportManifest& manifest, ImageResult* errors) {
    ImageDetails details;
    const auto inspected = inspectImageDetails(descriptor, journal.bytes, uuid, &details);
    if (!inspected.ok()) { *errors = inspected; return false; }
    Json::Value marker, release, contract;
    if (!parse(details.installationDocument, &marker) || !parse(details.releaseDocument, &release) ||
        !parse(details.kernelContractDocument, &contract) ||
        marker["id"] != journal.operation || marker["parent_id"] != journal.parentId ||
        marker["build_id"] != journal.imageBuild || marker["support_update_id"] != manifest.id ||
        release["build_id"] != journal.imageBuild ||
        release["kernel_Image_sha256"] != manifest.kernelImage ||
        release["support_update"]["id"] != manifest.id ||
        release["support_update"]["manifest_sha256"] != journal.manifestSha256 ||
        release["support_update"]["parent_installation_id"] != journal.parentId ||
        contract["kernel_Image_sha256"] != manifest.kernelImage ||
        contract["ELF_build_id"] != manifest.kernelElf ||
        contract["BTF_sha256"] != manifest.kernelBtf ||
        contract["kernel_release"] != manifest.kernelRelease) {
        errors->add("support-target-metadata", ESTALE); return false;
    }
    return true;
}
}  // namespace

// Only the Android service publishes results. Maintenance cannot open the
// installation for writes. Its report and its proposed changes are untrusted.
// Only release payloads after a durable terminal journal. Small status and
// signature records stay available for diagnostics. Never enumerate or erase
// arbitrary card contents, even inside the directory of this operation.
ImageResult SupportUpdateStore::releasePayloads(const SupportUpdateJournal& journal,
        const SupportManifest& manifest, int update, int packages, int downloads,
        const snapshot::Proof* changes) const {
    ImageResult result;
    if (!admitted(journal) || (journal.phase != "complete" && journal.phase != "cancelled") ||
        manifest.id != journal.supportId || manifest.kernelImage != journal.targetImage ||
        manifest.packages.size() != 3 || (changes && (!journal.snapshot || !changes->valid() ||
        (journal.hasRecovery() && (changes->original != journal.originalSha256 ||
                                  changes->target != journal.stageSha256))))) {
        result.add("support-release-state", ESTALE);
        return result;
    }
    const auto retire = [&](int directory, const std::string& name, uint64_t length,
                            const std::string& digest, bool internal) {
        if (directory < 0) return;
        if (name.empty() || name == "." || name == ".." || name.find_first_of("/\\") != std::string::npos ||
            name.find('\0') != std::string::npos || !length || !snapshot::digest(digest)) {
            result.add("support-release-identity", EINVAL); return;
        }
        unique_fd file(openat(directory, name.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC));
        if (!file.ok()) {
            if (errno != ENOENT) result.add("support-release-open", errno);
            return;
        }
        struct stat parent{}, before{}, after{}, named{}, origin{};
        std::string actual;
        if (fstat(directory, &parent) || fstat(file.get(), &before) || fstat(internal ? private_ : images_, &origin)) {
            result.add("support-release-stat", errno);
        } else if (parent.st_dev != origin.st_dev || before.st_dev != parent.st_dev ||
                   !S_ISREG(before.st_mode) || before.st_nlink != 1 ||
                   (internal && (before.st_uid != geteuid() || (before.st_mode & 0077)))) {
            result.add("support-release-owner", ESTALE);
        } else if (hashRegularFile(file.get(), length, &actual, &result, "support-release-read")) {
            if (actual != digest || !admitted(journal) || fstat(file.get(), &after) ||
                fstatat(directory, name.c_str(), &named, AT_SYMLINK_NOFOLLOW) ||
                !unchanged(before, after) || !unchanged(after, named) || after.st_nlink != 1) {
                result.add("support-release-changed", ESTALE);
            } else if (unlinkat(directory, name.c_str(), 0)) result.add("support-release-unlink", errno);
            else syncDirectory(directory, &result);
        }
        checkedClose(&file, &result);
    };
    if (changes) retire(update, "changes.bin", changes->bytes(), changes->changes, false);
    for (const auto& item : manifest.packages) {
        if (!result.ok()) break;
        retire(packages, item.filename, item.bytes, item.sha256, false);
        if (result.ok()) retire(downloads, item.sha256 + ".download", item.bytes, item.sha256, true);
    }
    return result;
}

ImageResult SupportUpdateStore::finishSnapshot(SupportUpdateJournal* j, const SupportManifest* manifest,
                                                int update, const snapshot::Proof* proof, bool cancel,
                                                SnapshotProgress progress, void* context) const {
    ImageResult result;
    if (!j || !j->snapshot || !admitted(*j) || !active(*j)) {
        result.add("snapshot-journal", ESTALE); return result;
    }
    auto checkpoint = [&](const char* phase) {
        return !checkpoint_ || checkpoint_(phase, context_);
    };
    auto report = [&](const char* phase, uint64_t done, uint64_t total) {
        if (progress && (done == total || done % (8U << 20) == 0)) progress(phase, done, total, context);
    };
    const std::string targetName = "target-" + j->operation;
    const std::string undoName = "undo-" + j->operation;
    auto cleanup = [&]() {
        // Only the private directory and the exact journal operation are
        // eligible. Never remove recovery data from a mixed disk state.
        if (!admitted(*j) || (j->hasRecovery() && j->phase != "published" && j->phase != "restored")) {
            result.add("snapshot-keep-recovery", EBUSY); return false;
        }
        for (const auto& name : {targetName, undoName}) {
            struct stat s{};
            if (fstatat(private_, name.c_str(), &s, AT_SYMLINK_NOFOLLOW)) {
                if (errno == ENOENT) continue;
                result.add("snapshot-cleanup-stat", errno); return false;
            }
            if (s.st_nlink != 1 || !S_ISREG(s.st_mode) || s.st_uid != geteuid() || (s.st_mode & 0077)) {
                result.add("snapshot-cleanup-owner", ESTALE); return false;
            }
            if (unlinkat(private_, name.c_str(), 0)) {
                result.add("snapshot-cleanup", errno); return false;
            }
        }
        return syncDirectory(private_, &result);
    };
    auto terminal = [&](bool success) {
        if (!cleanup()) return false;
        j->phase = success ? "complete" : "cancelled";
        return save(*j, &result);
    };
    InstallationStore installed(images_, private_, volume_, card_, uuid_);
    InstallationJournal base;
    bool exists = false;
    result = installed.read(&base, &exists);
    if (!result.ok()) return result;
    const auto id = InstallationStore::installedId(base);
    const bool registered = id == j->operation;
    if (!exists || InstallationStore::active(base) || (!registered && id != j->parentId) ||
        (base.phase == "cancelled" ? base.oldBuild : base.newBuild) != j->imageBuild ||
        (base.phase == "cancelled" ? base.oldBytes : base.newBytes) != j->bytes ||
        (registered && (base.kind != "reinstall" || base.oldId != j->parentId || !j->hasRecovery()))) {
        result.add("snapshot-installation-binding", ESTALE); return result;
    }
    if (j->phase == "published" || j->phase == "restored") {
        if (registered != (j->phase == "published") || cancel == registered) {
            result.add("snapshot-terminal-state", ESTALE); return result;
        }
        // A restart after the installation journal changed can be followed by
        // card removal or replacement. Recheck every byte before discarding
        // any remaining private backup, even if cleanup had already started.
        Slot slot;
        Leases held(result);
        if (identify(images_, kRoot, &slot, id, j->imageBuild, j->bytes, uuid_,
                     false, &result, !registered)) {
            if (!slot.present) result.add("snapshot-terminal-absent", ENOENT);
            if (slot.present && held.add(slot)) {
                report("Rechecking the microSD card", 0, j->bytes);
                std::string observed;
                struct stat after{}, path{};
                if (hashRegularFile(slot.descriptor.get(), j->bytes, &observed, &result,
                                    "snapshot-terminal-read", -1, nullptr, nullptr, HashRead::WholeImage) &&
                    (observed != (registered ? j->stageSha256 : j->originalSha256) ||
                     !held.check() || !admitted(*j) || !installed.admitted(base) ||
                     fstat(slot.descriptor.get(), &after) || !unchanged(after, slot.identity) ||
                     fstatat(images_, kRoot, &path, AT_SYMLINK_NOFOLLOW) || !same(after, path))) {
                    result.add("snapshot-terminal-changed", ESTALE);
                }
            }
        }
        held.release();
        checkedClose(&slot.descriptor, &result);
        if (result.ok()) terminal(registered);
        return result;
    }
    const bool initial = !j->hasRecovery();
    if (initial && cancel) {
        // Preparation and the early guest are strictly read-only on rootfs.
        // Never try to open a blank or unrelated card for writing on cancel.
        Slot original;
        if (identify(images_, kRoot, &original, j->parentId, j->imageBuild, j->bytes,
                     uuid_, false, &result, true) && !original.present)
            result.add("snapshot-original-absent", ENOENT);
        checkedClose(&original.descriptor, &result);
        if (result.ok()) terminal(false);
        return result;
    }
    if ((registered && cancel) || (!cancel && j->phase == "rolling_back") ||
        (initial && (j->phase != "requested" || update < 0 || !proof || !proof->valid())) ||
        (!initial && j->phase != "applying" && j->phase != "rolling_back")) {
        result.add("snapshot-order", EINVAL); return result;
    }
    if (!cancel && (!manifest || !manifest->allowSnapshot || manifest->id != j->supportId ||
        manifest->kernelImage != j->targetImage || manifest->rootUuid != uuid_ || manifest->packages.size() != 3 ||
        j->sourceIndex >= manifest->sources.size() || !manifest->sources[j->sourceIndex].hasPayloads() ||
        manifest->sources[j->sourceIndex].imageBuild != j->imageBuild)) {
        result.add("snapshot-signed-support", ESTALE); return result;
    }
    if (initial && (!cleanup() || !snapshotFits(private_, j->bytes))) {
        if (result.ok()) result.add("snapshot-private-space", ENOSPC);
        return result;
    }
    Slot root, changes;
    unique_fd target, undo;
    struct stat directory{};
    if (fstat(images_, &directory)) { result.add("snapshot-media", errno); return result; }
    auto openSlot = [&](Slot* slot, int directoryFd, const char* name, int mode, uint64_t bytes) {
        slot->descriptor.reset(openat(directoryFd, name, mode | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC));
        if (!slot->descriptor.ok() || fstat(slot->descriptor.get(), &slot->identity)) {
            result.add("snapshot-file-open", errno); return false;
        }
        const auto& s = slot->identity;
        if (!S_ISREG(s.st_mode) || s.st_dev != directory.st_dev || s.st_nlink != 1 ||
            s.st_size <= 0 || uint64_t(s.st_size) != bytes) {
            result.add("snapshot-file-identity", ESTALE); return false;
        }
        slot->present = true;
        return true;
    };
    auto openState = [&](unique_fd* out, const std::string& name) {
        int mode = initial ? O_RDWR | O_CREAT | O_EXCL : O_RDONLY;
        out->reset(openat(private_, name.c_str(), mode | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW, 0600));
        struct stat s{};
        if (!out->ok() || fstat(out->get(), &s)) { result.add("snapshot-private-open", errno); return false; }
        if (!S_ISREG(s.st_mode) || s.st_nlink != 1 || s.st_uid != geteuid() || (s.st_mode & 0077) ||
            (initial && s.st_size != 0)) {
            result.add("snapshot-private-owner", ESTALE); return false;
        }
        return true;
    };
    Leases leases(result);
    const auto named = [&](const Slot& slot, int at, const char* name, bool unmodified) {
        struct stat s{}, path{};
        if (fstat(slot.descriptor.get(), &s) || fstatat(at, name, &path, AT_SYMLINK_NOFOLLOW)) return false;
        return S_ISREG(s.st_mode) && s.st_nlink == 1 && same(s, path) && same(s, slot.identity) &&
               (!unmodified || unchanged(s, slot.identity));
    };
    bool writing = false;
    auto live = [&]() {
        return leases.check() && named(root, images_, kRoot, !writing) &&
               (!initial || named(changes, update, "changes.bin", true));
    };
    auto transaction = [&]() {
        if (!openSlot(&root, images_, kRoot, O_RDWR, j->bytes)) return;
        const int card = root.descriptor.get();
        if (initial) {
            if (!openSlot(&changes, update, "changes.bin", O_RDONLY, proof->bytes())) return;
            if (changes.identity.st_ino == root.identity.st_ino) {
                result.add("snapshot-aliased", EINVAL); return;
            }
            // libext2fs opens a new file description, so do this before
            // acquiring the exclusive card lease. add() rechecks all times.
            const auto& source = manifest->sources[j->sourceIndex];
            ImageDetails details;
            result = inspectBootImageDetails(card, j->bytes, uuid_, &details);
            if (!result.ok()) return;
            Json::Value marker, release, contract;
            if (!parse(details.installationDocument, &marker) || marker["id"] != j->parentId ||
                marker["build_id"] != j->imageBuild || !parse(details.releaseDocument, &release) ||
                release["build_id"] != j->imageBuild || release["kernel_Image_sha256"] != source.releaseKernelImage ||
                !parse(details.kernelContractDocument, &contract) ||
                contract["kernel_Image_sha256"] != source.moduleKernelImage || contract["ELF_build_id"] != source.kernelElf ||
                contract["BTF_sha256"] != source.kernelBtf || contract["kernel_release"] != source.kernelRelease) {
                result.add("snapshot-source-contract", ESTALE); return;
            }
            result = verifyImageSupportFiles(card, j->bytes, uuid_, *source.payloads, true, source.kernelRelease);
            if (!result.ok()) return;
        }
        if (!leases.add(root) || !leases.add(changes) || !openState(&target, targetName) || !openState(&undo, undoName)) return;
        std::string recovery = j->undoSha256;
        if (initial) {
            std::string current;
            result.add("snapshot-anchor", snapshot::anchor(card, j->bytes, &current));
            if (!result.ok()) return;
            if (current != j->sourceAnchor) { result.add("snapshot-original-changed", ESTALE); return; }
            std::string original;
            auto preserved = [&](int file, bool proposed) {
                report(proposed ? "Comparing your files and accounts" : "Checking your files and accounts", 0, 0);
                std::string actual;
                result = hashImagePreservedFiles(file, j->bytes, uuid_, &actual);
                if (!result.ok()) return false;
                if (!proposed) original = actual;
                else if (actual != original) result.add("snapshot-user-data-changed", ESTALE);
                return result.ok();
            };
            const int prepared = snapshot::prepare(card, changes.descriptor.get(), target.get(),
                undo.get(), j->bytes, *proof, &recovery, live, [&](uint64_t n, uint64_t b) {
                    report("Preparing recovery in internal storage", n, b);
                }, preserved);
            result.add("snapshot-build-private", prepared);
            if (!result.ok() || !syncDirectory(private_, &result)) return;
            if (!checkpoint("snapshot-private-synced")) { result.add("snapshot-interrupt", EINTR); return; }
        }
        const snapshot::Bound binding{j->bytes, initial ? proof->original : j->originalSha256,
                                      initial ? proof->target : j->stageSha256, recovery};
        snapshot::Index table;
        result.add("snapshot-verify-private", snapshot::verify(target.get(), undo.get(),
            initial ? -1 : card, binding, &table, live, [&](uint64_t n, uint64_t b) {
                report(initial ? "Checking recovery data" : "Checking interrupted update", n, b);
            }));
        if (!result.ok()) return;
        if (!cancel) {
            if (!supportMetadata(target.get(), uuid_, *j, *manifest, &result)) return;
            result = verifyImageSupportFiles(target.get(), j->bytes, uuid_, manifest->packages);
            if (!result.ok()) return;
        }
        if (!live() || !admitted(*j) || !installed.admitted(base)) {
            result.add("snapshot-recheck", ESTALE); return;
        }
        if (initial || (cancel && j->phase != "rolling_back")) {
            j->originalSha256 = binding.original;
            j->stageSha256 = binding.target;
            j->undoSha256 = binding.undo;
            j->phase = cancel ? "rolling_back" : "applying";
            if (!save(*j, &result)) return;
        }
        if (!checkpoint("snapshot-recovery-ready") || !admitted(*j) || !live()) {
            result.add("snapshot-before-write", ESTALE); return;
        }
        writing = true;
        result.add("snapshot-write", snapshot::apply(card, target.get(), undo.get(), table, !cancel, initial,
            live, [&](uint64_t n, uint64_t b) {
                report(cancel ? "Restoring Arch" : "Applying changed blocks", n, b);
            }, checkpoint));
        if (!result.ok()) return;
        struct Readback {
            SnapshotProgress progress;
            void* context;
            static void notify(uint64_t n, uint64_t total, void* ctx) noexcept {
                const auto* self = static_cast<Readback*>(ctx);
                if (self->progress) self->progress("Verifying the microSD card", n, total, self->context);
            }
        } callback{progress, context};
        std::string digest;
        if (!hashRegularFile(card, j->bytes, &digest, &result, "snapshot-final-read", -1,
                             Readback::notify, &callback, HashRead::WholeImage)) return;
        if (digest != (cancel ? j->originalSha256 : j->stageSha256) || !live() || !admitted(*j) ||
            !installed.admitted(base) || !checkpoint("snapshot-readback")) {
            result.add("snapshot-readback", ESTALE); return;
        }
        if (!cancel && !registered) {
            InstallationJournal completed{volume_, card_, j->operation, "reinstall", "complete",
                j->parentId, j->imageBuild, j->bytes, j->imageBuild, j->bytes};
            if (!installed.save(completed, &result)) return;
        }
        if (!checkpoint("snapshot-registered") || !live()) {
            result.add("snapshot-register", ESTALE); return;
        }
        j->phase = cancel ? "restored" : "published";
        if (save(*j, &result) && !checkpoint("snapshot-published"))
            result.add("snapshot-interrupt", EINTR);
    };
    if (result.ok()) transaction();
    leases.release();
    checkedClose(&changes.descriptor, &result);
    checkedClose(&root.descriptor, &result);
    checkedClose(&undo, &result);
    checkedClose(&target, &result);
    if (result.ok()) terminal(!cancel);
    return result;
}

ImageResult SupportUpdateStore::publish(SupportUpdateJournal* journal, const SupportManifest& manifest,
                                       HashProgress progress, void* progressContext) const {
    ImageResult result;
    if (journal->snapshot || !admitted(*journal) || (journal->phase != "requested" && journal->phase != "handoff") ||
        journal->supportId != manifest.id || journal->targetImage != manifest.kernelImage ||
        manifest.rootUuid != uuid_ || manifest.packages.size() != 3) {
        result.add("support-publish-admission", ESTALE); return result;
    }
    InstallationStore installed(images_, private_, volume_, card_, uuid_);
    InstallationJournal transaction; bool managed = false;
    result = installed.read(&transaction, &managed);
    if (!result.ok()) return result;
    if (!managed) { result.add("support-publish-unmanaged", ESTALE); return result; }
    if (InstallationStore::active(transaction)) {
        if (transaction.operation != journal->operation || transaction.kind != "reinstall" ||
            transaction.oldId != journal->parentId || transaction.newBuild != journal->imageBuild ||
            transaction.newBytes != journal->bytes) {
            result.add("support-publish-other-transaction", EBUSY); return result;
        }
        if (transaction.phase != "preparing" && transaction.phase != "ready") {
            result = installed.recover(&transaction);
            if (!result.ok()) return result;
            if (!InstallationStore::active(transaction) && transaction.phase == "cancelled" &&
                InstallationStore::installedId(transaction) == journal->parentId) {
                if (!absent(images_, stagingName(*journal), &result) ||
                    !absent(images_, InstallationStore::stagingName(transaction), &result)) return result;
                journal->phase = "cancelled";
                save(*journal, &result);
                result.add("support-publication-recovered-original", EINTR);
                return result;
            }
        }
    }
    if (!InstallationStore::active(transaction) &&
        InstallationStore::installedId(transaction) == journal->operation) {
        Slot root;
        if (!identify(images_, kRoot, &root, journal->operation, journal->imageBuild,
                       journal->bytes, uuid_, false, &result) || !root.present) {
            if (result.ok()) result.add("support-published-root-missing", ENOENT);
        } else if (supportMetadata(root.descriptor.get(), uuid_, *journal, manifest, &result)) {
            result = verifyImageSupportFiles(root.descriptor.get(), journal->bytes, uuid_, manifest.packages);
        }
        checkedClose(&root.descriptor, &result);
        if (result.ok() && absent(images_, stagingName(*journal), &result)) {
            journal->phase = "complete";
            save(*journal, &result);
        }
        return result;
    }
    if (!InstallationStore::active(transaction)) {
        if (InstallationStore::installedId(transaction) != journal->parentId) {
            result.add("support-publish-original-replaced", ESTALE); return result;
        }
        result = installed.begin("reinstall", journal->operation, journal->parentId,
                                   journal->imageBuild, journal->bytes, &transaction);
        if (!result.ok()) return result;
    }
    if (journal->phase != "handoff") {
        journal->phase = "handoff";
        if (!save(*journal, &result)) return result;
    }
    if (transaction.phase == "preparing") {
        const auto from = stagingName(*journal);
        const auto to = InstallationStore::stagingName(transaction);
        struct stat named{};
        const bool sourcePresent = fstatat(images_, from.c_str(), &named, AT_SYMLINK_NOFOLLOW) == 0;
        if (!sourcePresent && errno != ENOENT) { result.add("support-stage-observe", errno); return result; }
        Slot stage;
        if (!identify(images_, sourcePresent ? from : to, &stage, journal->operation,
                       journal->imageBuild, journal->bytes, uuid_, false, &result) || !stage.present) {
            if (result.ok()) result.add("support-stage-missing", ENOENT);
        } else if (supportMetadata(stage.descriptor.get(), uuid_, *journal, manifest, &result) && sourcePresent) {
            if (absent(images_, to, &result)) {
                Leases leases(result);
                if (leases.add(stage) && renameSlot(images_, from, to, stage, leases, &result))
                    syncDirectory(images_, &result);
                leases.release();
            }
        }
        checkedClose(&stage.descriptor, &result);
        if (!result.ok()) return result;
        result = installed.ready(&transaction);
        if (!result.ok()) return result;
    }
    // commit() rechecks the exact original hash and target package bytes under
    // the namespace owner's leases, before either canonical pathname changes.
    result = installed.commit(&transaction, journal->originalSha256, &manifest.packages,
                              progress, progressContext);
    if (!result.ok()) {
        for (size_t i = 0; i < result.count; ++i) {
            if (std::strcmp(result.failures[i].operation, "support-original-modified") == 0) {
                journal->phase = "conflict";
                save(*journal, &result);
                break;
            }
        }
        return result;
    }
    journal->phase = "complete";
    save(*journal, &result);
    return result;
}

ImageResult SupportUpdateStore::cancel(SupportUpdateJournal* journal) const {
    if (journal->snapshot) return finishSnapshot(journal, nullptr, -1, nullptr, true);
    ImageResult result;
    if (!admitted(*journal) || !active(*journal)) {
        result.add("support-cancel-admission", EBUSY); return result;
    }
    InstallationStore installed(images_, private_, volume_, card_, uuid_);
    InstallationJournal base; bool managed = false;
    result = installed.read(&base, &managed);
    if (!result.ok()) return result;
    if (managed && InstallationStore::active(base) && base.operation == journal->operation &&
        base.kind == "reinstall" && base.oldId == journal->parentId) {
        result = installed.recover(&base);
        if (!result.ok()) return result;
    }
    if (!managed || InstallationStore::active(base) || InstallationStore::installedId(base) != journal->parentId) {
        result.add("support-cancel-original-state", ESTALE); return result;
    }
    Slot original, stage;
    Leases leases(result);
    do {
        if (!identify(images_, kRoot, &original, journal->parentId, journal->imageBuild,
                       journal->bytes, uuid_, false, &result, true) || !original.present) {
            if (result.ok()) result.add("support-cancel-original-missing", ENOENT);
            break;
        }
        struct stat parent{};
        if (fstat(images_, &parent)) { result.add("support-cancel-parent-stat", errno); break; }
        stage.descriptor.reset(openat(images_, stagingName(*journal).c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC));
        if (!stage.descriptor.ok()) {
            if (errno != ENOENT) result.add("support-cancel-stage-open", errno);
        } else {
            stage.present = true;
            if (fstat(stage.descriptor.get(), &stage.identity)) result.add("support-cancel-stage-stat", errno);
            else if (!S_ISREG(stage.identity.st_mode) || stage.identity.st_nlink != 1 ||
                stage.identity.st_dev != parent.st_dev || stage.identity.st_size < 0 ||
                static_cast<uint64_t>(stage.identity.st_size) > journal->bytes)
                result.add("support-cancel-stage-identity", ESTALE);
        }
        if (!result.ok() || !leases.add(original) || !leases.add(stage)) break;
        if (!journal->originalSha256.empty()) {
            std::string actual;
            if (!hashRegularFile(original.descriptor.get(), journal->bytes, &actual,
                                   &result, "support-cancel-source-hash", -1, nullptr, nullptr,
                                   HashRead::WholeImage) || !leases.check()) break;
            if (actual != journal->originalSha256) {
                result.add("support-cancel-source-changed", ESTALE); break;
            }
        }
        if (stage.present) unlinkSlot(images_, stagingName(*journal), &stage, leases, &result);
    } while (false);
    leases.release();
    checkedClose(&original.descriptor, &result);
    checkedClose(&stage.descriptor, &result);
    if (result.ok() && absent(images_, stagingName(*journal), &result)) {
        journal->phase = "cancelled";
        save(*journal, &result);
    }
    return result;
}
}  // namespace archboot
