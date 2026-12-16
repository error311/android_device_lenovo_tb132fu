#define LOG_TAG "PurePixelArch"
#include "boot_core.h"
#include "catalog.h"
#include "firmware_snapshot.h"
#include "image_filesystem.h"
#include "image_support.h"
#include "installation_store.h"
#include "package_stream.h"
#include "process.h"
#include "support_manifest.h"
#include "support_finish.h"
#include "support_request.h"
#include "support_store.h"
#include "compatibility.h"

#include <android-base/file.h>
#include <android-base/properties.h>
#include <android-base/unique_fd.h>
#include <binder/IPCThreadState.h>
#include <binder/IServiceManager.h>
#include <binder/ProcessState.h>
#include <binder/ParcelFileDescriptor.h>
#include <json/json.h>
#include <log/log.h>
#include <openssl/sha.h>
#include <org/purepixel/arch/control/BnArchBootService.h>
#include <utils/String16.h>
#include <utils/String8.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <cctype>
#include <cstring>
#include <cstdlib>
#include <fcntl.h>
#include <limits.h>
#include <mutex>
#include <memory>
#include <spawn.h>
#include <sstream>
#include <string>
#include <thread>
#include <sys/random.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/sysmacros.h>
#include <sys/syscall.h>
#include <sys/vfs.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

using android::base::unique_fd;
using android::binder::Status;
using archboot::kMaxSupportDocumentBytes;
using org::purepixel::arch::control::ArchInstall;
using org::purepixel::arch::control::ArchState;
using org::purepixel::arch::control::ArchCatalog;
using org::purepixel::arch::control::ArchRelease;
using org::purepixel::arch::control::ArchOperation;
using org::purepixel::arch::control::ArchSupportUpdate;
using org::purepixel::arch::control::ArchSupportPackage;
using org::purepixel::arch::control::BnArchBootService;

namespace {
constexpr char kPermission[] = "org.purepixel.arch.permission.MANAGE_ARCH";
constexpr char kHelper[] = "/system_ext/bin/tb132fu-arch-request";
constexpr long kExfatMagic = 0x2011bab0;
constexpr uint64_t kGiB = 1024ULL * 1024 * 1024;
constexpr char kPrivateRoot[] = "/data/misc/purepixel-arch";

Status denied() { return Status::fromExceptionCode(Status::EX_SECURITY); }
Status failure(const std::string& text) {
    ALOGE("%s", text.c_str());
    return Status::fromServiceSpecificError(EIO, android::String8(text.c_str()));
}
bool authorized() {
    auto* ipc = android::IPCThreadState::self();
    if (ipc->getCallingUid() >= 100000) return false;  // Device-owner Android user only.
    // Recheck the current grant; do not cache a custom APK permission by UID.
    return android::checkPermission(android::String16(kPermission),
                                    ipc->getCallingPid(), ipc->getCallingUid());
}

unique_fd openDirectory(const std::string& path) {
    if (path.empty() || path.front() != '/' || path.size() >= PATH_MAX) return {};
    unique_fd current(open("/", O_PATH | O_DIRECTORY | O_CLOEXEC));
    std::istringstream parts(path.substr(1));
    std::string part;
    while (std::getline(parts, part, '/')) {
        if (part.empty() || part == "." || part == "..") return {};
        unique_fd next(openat(current.get(), part.c_str(),
                              O_PATH | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
        if (!next.ok()) return {};
        current = std::move(next);
    }
    return current;
}

std::string digestText(const std::string& text) {
    std::array<uint8_t, SHA256_DIGEST_LENGTH> digest{};
    SHA256(reinterpret_cast<const uint8_t*>(text.data()), text.size(), digest.data());
    constexpr char digits[] = "0123456789abcdef";
    std::string value;
    for (const auto c : digest) { value += digits[c >> 4]; value += digits[c & 15]; }
    return value;
}

unique_fd childDirectory(int parent, const std::string& name, bool create, mode_t mode = 0700) {
    if (name.empty() || name == "." || name == ".." || name.find('/') != std::string::npos) { errno = EINVAL; return {}; }
    unique_fd fd(openat(parent, name.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
    if (!fd.ok() && errno == ENOENT && create) {
        if (mkdirat(parent, name.c_str(), mode) && errno != EEXIST) return {};
        if (fsync(parent)) return {};
        fd.reset(openat(parent, name.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
    }
    struct stat root{}, child{};
    if (!fd.ok() || fstat(parent, &root) || fstat(fd.get(), &child)) return {};
    if (root.st_dev != child.st_dev) { errno = EXDEV; return {}; }
    return fd;
}

unique_fd writableDirectory(const std::string& path) {
    unique_fd checked = openDirectory(path);
    if (!checked.ok()) return {};
    unique_fd result(openat(checked.get(), ".", O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
    struct stat before{}, after{};
    if (!result.ok() || fstat(checked.get(), &before) || fstat(result.get(), &after)) return {};
    if (before.st_dev != after.st_dev || before.st_ino != after.st_ino) { errno = ESTALE; return {}; }
    return result;
}

bool parseObject(const std::string& document, Json::Value* result) {
    if (document.empty() || document.size() > 65536) return false;
    Json::CharReaderBuilder builder;
    Json::CharReaderBuilder::strictMode(&builder.settings_);
    builder["stackLimit"] = 16;
    builder["collectComments"] = false;
    std::unique_ptr<Json::CharReader> reader(builder.newCharReader());
    std::string error;
    return reader->parse(document.data(), document.data() + document.size(), result, &error) && result->isObject();
}

std::string encodeObject(const Json::Value& document) {
    Json::StreamWriterBuilder writer;
    writer["indentation"] = "";
    return Json::writeString(writer, document) + '\n';
}

void closeChecked(unique_fd* descriptor, archboot::ImageResult* errors) {
    if (descriptor->ok() && close(descriptor->release())) errors->add("descriptor-close", errno);
}

bool firmwareSnapshot(archboot::FirmwareSnapshot* result, std::string* problem) {
    std::string document;
    if (!android::base::ReadFileToString("/system_ext/etc/purepixel-arch/provisioning.json", &document)) {
        *problem = "The ROM's Arch support configuration is unavailable."; return false;
    }
    std::vector<archboot::FirmwareCohort> cohorts;
    if (!archboot::parseFirmwareRules(document, &cohorts, problem)) return false;
    unique_fd directory = openDirectory("/mnt/purepixel-arch-firmware");
    if (!directory.ok()) { *problem = "Required Arch support files are unavailable."; return false; }
    archboot::ImageResult error;
    if (!archboot::readFirmwareSnapshot(directory.get(), cohorts, result, &error)) {
        if (error.count) ALOGE("firmware snapshot phase=%s error=%lld",
                              error.failures[0].operation, static_cast<long long>(error.failures[0].code));
        *problem = "The installed Lenovo support files do not match a qualified Arch firmware set.";
        return false;
    }
    problem->clear();
    return true;
}

bool physicalSd(const archboot::Mount& mount) {
    std::array<char, PATH_MAX> actual{};
    const std::string node = "/sys/dev/block/" + std::to_string(mount.deviceMajor) + ":" +
                             std::to_string(mount.deviceMinor);
    if (!realpath(node.c_str(), actual.data())) return false;
    const std::string prefix = std::string("/sys/devices/platform/") + kSdHost + "/mmc_host/";
    return std::string(actual.data()).rfind(prefix, 0) == 0;
}

unique_fd openMedia(const archboot::Mount& mount) {
    if (!physicalSd(mount)) return {};
    unique_fd fd = openDirectory(mount.path);
    struct stat id{};
    struct statfs fs{};
    if (!fd.ok() || fstat(fd.get(), &id) || fstatfs(fd.get(), &fs) ||
        major(id.st_dev) != mount.deviceMajor || minor(id.st_dev) != mount.deviceMinor ||
        fs.f_type != kExfatMagic) return {};
    unique_fd usable(openat(fd.get(), ".", O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
    struct stat checked{};
    if (!usable.ok() || fstat(usable.get(), &checked) || checked.st_dev != id.st_dev || checked.st_ino != id.st_ino) return {};
    return usable;
}

std::string volumeIdentity(const archboot::Mount& mount) {
    // Persistent ownership is the logical exFAT volume plus the per-image nonce.
    // Runtime selection separately binds the real SD host, mount ID and device.
    return digestText("portable-sd-volume:" + mount.uuid).substr(0, 32);
}

std::string selectionId(const archboot::Mount& mount, const std::string& card) {
    return card.empty() ? "" : digestText(mount.uuid + ":" + mount.mountId + ":" + card + ":" +
                                        std::to_string(mount.deviceMajor) + ":" + std::to_string(mount.deviceMinor));
}

unique_fd privateDirectory(const std::string& group, const std::string& name, bool create) {
    unique_fd root = writableDirectory(kPrivateRoot);
    struct stat metadata{};
    if (!root.ok() || fstat(root.get(), &metadata)) return {};
    if (metadata.st_uid != 0 || metadata.st_mode & 0077) { errno = EACCES; return {}; }
    unique_fd category = childDirectory(root.get(), group, create);
    if (!category.ok()) return {};
    unique_fd result = name.empty() ? std::move(category) : childDirectory(category.get(), name, create);
    if (!result.ok() || fstat(result.get(), &metadata)) return {};
    if (metadata.st_uid != 0 || metadata.st_mode & 0077) { errno = EACCES; return {}; }
    return result;
}

struct StorageContext {
    archboot::Mount mount;
    std::string card;
    unique_fd media;
    unique_fd images;
    unique_fd state;
};

bool storageContext(const std::string& uuid, const std::string& selected,
                    const std::vector<archboot::Mount>& candidates, bool create, StorageContext* result) {
    if (!archboot::validUuid(uuid)) return false;
    for (const auto& mount : candidates) if (mount.uuid == uuid) {
        unique_fd media = openMedia(mount);
        const std::string card = volumeIdentity(mount);
        if (!media.ok() || card.empty() || selectionId(mount, card) != selected) return false;
        unique_fd arch = childDirectory(media.get(), "arch", create, 0755);
        unique_fd board = arch.ok() ? childDirectory(arch.get(), "tb132fu", create, 0755) : unique_fd{};
        unique_fd images = board.ok() ? childDirectory(board.get(), "a01", create, 0755) : unique_fd{};
        unique_fd state = privateDirectory("cards", uuid, create);
        if (!images.ok() || !state.ok()) return false;
        result->mount = mount; result->card = card;
        result->media = std::move(media); result->images = std::move(images); result->state = std::move(state);
        return true;
    }
    return false;
}

std::vector<archboot::Mount> mounts() {
    std::string text;
    if (!android::base::ReadFileToString("/proc/self/mountinfo", &text)) return {};
    return archboot::portableMounts(text);
}

bool kernelCompatible() {
    std::string model = android::base::GetProperty("ro.product.device", "");
    std::transform(model.begin(), model.end(), model.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (model != "tb132fu") return false;
    std::string notes;
    if (!android::base::ReadFileToString("/sys/kernel/notes", &notes) || notes.size() > 4096) return false;
    return archboot::kernelBuildId(std::vector<uint8_t>(notes.begin(), notes.end())) == kKernelBuildId;
}

archboot::ChildResult helper(const std::vector<std::string>& arguments) {
    auto result = archboot::runChild(kHelper, arguments);
    if (!result.exited || result.spawnError || result.waitError || result.captureError ||
        (result.code != 0 && result.code != 3)) {
        ALOGE("request helper exit=%d signal=%d spawn=%d wait=%d capture=%d: %s",
              result.code, result.signal, result.spawnError, result.waitError,
              result.captureError, result.output.c_str());
    }
    return result;
}

unique_fd openImage(const archboot::Mount& mount, struct stat* identity) {
    unique_fd media = openMedia(mount);
    if (!media.ok()) return {};
    const std::string imagePath = mount.path + "/" + kImageRelativePath;
    const size_t slash = imagePath.rfind('/');
    unique_fd parent = openDirectory(imagePath.substr(0, slash));
    if (!parent.ok()) return {};
    unique_fd image(openat(parent.get(), imagePath.substr(slash + 1).c_str(),
                            O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC));
    if (!image.ok() || fstat(image.get(), identity) || !S_ISREG(identity->st_mode) ||
        identity->st_nlink != 1 || identity->st_size <= 0 ||
        major(identity->st_dev) != mount.deviceMajor || minor(identity->st_dev) != mount.deviceMinor) return {};
    std::array<uint8_t, 1024> sb{};
    size_t used = 0;
    while (used < sb.size()) {
        const ssize_t n = pread(image.get(), sb.data() + used, sb.size() - used, 1024 + used);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return {};
        used += static_cast<size_t>(n);
    }
    if (!archboot::compatibleExt4(sb.data(), sb.size(), static_cast<uint64_t>(identity->st_size), kRootUuid)) return {};
    struct stat after{};
    if (fstat(image.get(), &after) || after.st_dev != identity->st_dev ||
        after.st_ino != identity->st_ino || after.st_size != identity->st_size) return {};
    return image;
}

bool requestDirectory(const archboot::Mount& mount, std::string* path) {
    *path = mount.path + "/" + kRequestRelativePath;
    unique_fd fd = openDirectory(*path);
    struct stat id{};
    return fd.ok() && !fstat(fd.get(), &id) && major(id.st_dev) == mount.deviceMajor &&
           minor(id.st_dev) == mount.deviceMinor;
}

bool nonce(std::string* result) {
    std::array<uint8_t, 16> bytes{};
    size_t used = 0;
    while (used < bytes.size()) {
        const ssize_t n = getrandom(bytes.data() + used, bytes.size() - used, 0);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return false;
        used += static_cast<size_t>(n);
    }
    constexpr char digits[] = "0123456789abcdef";
    result->clear();
    for (uint8_t byte : bytes) { *result += digits[byte >> 4]; *result += digits[byte & 15]; }
    return true;
}

bool sameMedia(const StorageContext& context) {
    for (const auto& current : mounts()) if (current.uuid == context.mount.uuid &&
        current.mountId == context.mount.mountId && volumeIdentity(current) == context.card) {
        unique_fd media = openMedia(current);
        struct stat before{}, after{};
        return media.ok() && !fstat(context.media.get(), &before) && !fstat(media.get(), &after) &&
               before.st_dev == after.st_dev && before.st_ino == after.st_ino;
    }
    return false;
}

bool noBootRequest(const StorageContext& context) {
    unique_fd arch = childDirectory(context.media.get(), "arch", false, 0755);
    unique_fd board = arch.ok() ? childDirectory(arch.get(), "tb132fu", false, 0755) : unique_fd{};
    unique_fd boot = board.ok() ? childDirectory(board.get(), "boot", true, 0755) : unique_fd{};
    if (!boot.ok()) return false;
    archboot::SupportRequest update;
    bool present = false;
    const auto support = archboot::readSupportRequest(boot.get(), kKernelImage, &update, &present);
    if (!support.ok() || present) return false;
    const auto checked = helper({"inspect", context.mount.path + "/" + kRequestRelativePath, kKernelImage});
    return checked.code == 3 && !checked.captureError && !checked.spawnError && !checked.waitError;
}

void cleanupCache(int directory, const std::string& name, unique_fd* file, archboot::ImageResult* errors) {
    if (!file->ok()) return;
    struct stat held{}, named{};
    if (fstat(file->get(), &held) || fstatat(directory, name.c_str(), &named, AT_SYMLINK_NOFOLLOW)) {
        errors->add("cache-retirement-stat", errno); closeChecked(file, errors); return;
    }
    if (!S_ISREG(held.st_mode) || held.st_nlink != 1 || held.st_dev != named.st_dev || held.st_ino != named.st_ino) {
        errors->add("cache-retirement-identity", ESTALE); closeChecked(file, errors); return;
    }
    if (unlinkat(directory, name.c_str(), 0)) errors->add("cache-retirement-unlink", errno);
    closeChecked(file, errors);
    if (fsync(directory)) errors->add("cache-retirement-sync", errno);
}

bool readSmallFile(int fd, const struct stat& before, size_t maximum, std::string* output) {
    if (before.st_size <= 0 || static_cast<uint64_t>(before.st_size) > maximum) return false;
    std::string bytes(static_cast<size_t>(before.st_size), '\0');
    size_t offset = 0;
    while (offset < bytes.size()) {
        const auto n = pread(fd, bytes.data() + offset, bytes.size() - offset,
                             static_cast<off_t>(offset));
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return false;
        offset += static_cast<size_t>(n);
    }
    struct stat after{};
    if (fstat(fd, &after) || before.st_dev != after.st_dev || before.st_ino != after.st_ino ||
        before.st_nlink != after.st_nlink || before.st_size != after.st_size ||
        before.st_mtim.tv_sec != after.st_mtim.tv_sec || before.st_mtim.tv_nsec != after.st_mtim.tv_nsec ||
        before.st_ctim.tv_sec != after.st_ctim.tv_sec || before.st_ctim.tv_nsec != after.st_ctim.tv_nsec)
        return false;
    *output = std::move(bytes);
    return true;
}

bool readSmallAt(int directory, const char* name, size_t maximum, std::string* output,
                 bool privateOwner = true) {
    unique_fd file(openat(directory, name, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC));
    struct stat before{};
    if (!file.ok() || fstat(file.get(), &before) || !S_ISREG(before.st_mode) ||
        before.st_nlink != 1 || (privateOwner && (before.st_uid != 0 || before.st_mode & 0077)))
        return false;
    std::string bytes;
    if (!readSmallFile(file.get(), before, maximum, &bytes)) return false;
    archboot::ImageResult closed;
    closeChecked(&file, &closed);
    if (!closed.ok()) return false;
    *output = std::move(bytes);
    return true;
}

bool writeNewAt(int directory, const std::string& name, const std::string& bytes,
                 archboot::ImageResult* errors) {
    std::string token;
    if (!nonce(&token)) { errors->add("support-document-nonce", EIO); return false; }
    const auto temporary = "support-new-" + token;
    unique_fd file(openat(directory, temporary.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600));
    if (!file.ok()) { errors->add("support-document-create", errno); return false; }
    size_t offset = 0;
    while (offset < bytes.size()) {
        const auto n = write(file.get(), bytes.data() + offset, bytes.size() - offset);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) { errors->add("support-document-write", n < 0 ? errno : EIO); break; }
        offset += static_cast<size_t>(n);
    }
    if (errors->ok() && fsync(file.get())) errors->add("support-document-sync", errno);
    closeChecked(&file, errors);
    if (errors->ok() && syscall(SYS_renameat2, directory, temporary.c_str(), directory, name.c_str(), RENAME_NOREPLACE))
        errors->add("support-document-publish", errno);
    if (errors->ok() && fsync(directory)) errors->add("support-document-directory-sync", errno);
    return errors->ok();
}

bool cachedDocumentAt(int directory, const char* name, const std::string& bytes,
                       archboot::ImageResult* errors) {
    struct stat existing{};
    if (!fstatat(directory, name, &existing, AT_SYMLINK_NOFOLLOW)) {
        std::string actual;
        if (!readSmallAt(directory, name, bytes.size(), &actual) || actual != bytes) {
            errors->add("support-document-existing-mismatch", ESTALE); return false;
        }
        return true;
    }
    if (errno != ENOENT) { errors->add("support-document-observe", errno); return false; }
    return writeNewAt(directory, name, bytes, errors);
}

bool supportKernelCompatible() {
    if (!kernelCompatible()) return false;
    std::string btf;
    return android::base::ReadFileToString("/sys/kernel/btf/vmlinux", &btf) &&
           btf.size() <= 128 * 1024 * 1024 && digestText(btf) == kKernelBtf;
}

bool supportSourceMetadata(const archboot::ImageDetails& details, const archboot::SupportSource& source) {
    Json::Value release, contract;
    return parseObject(details.releaseDocument, &release) && parseObject(details.kernelContractDocument, &contract) &&
           release["build_id"] == source.imageBuild &&
           release["kernel_Image_sha256"] == source.releaseKernelImage &&
           contract["kernel_Image_sha256"] == source.moduleKernelImage &&
           contract["ELF_build_id"] == source.kernelElf && contract["BTF_sha256"] == source.kernelBtf &&
           contract["kernel_release"] == source.kernelRelease;
}

Status openPrivateDownload(const std::string& digest, uint64_t bytes, bool reset,
                            android::os::ParcelFileDescriptor* result) {
    if (digest.size() != 64 || digest.find_first_not_of("0123456789abcdef") != std::string::npos ||
        !bytes || bytes > 256 * kGiB) return failure("The download identity is invalid.");
    unique_fd directory = privateDirectory("downloads", "", true);
    struct statvfs available{};
    if (!directory.ok() || fstatvfs(directory.get(), &available) || available.f_frsize == 0 ||
        static_cast<uint64_t>(available.f_bavail) < (bytes * 2 + 256 * 1024 * 1024) / available.f_frsize + 1)
        return failure("Free some Android storage before downloading Arch.");
    const auto name = digest + ".download";
    unique_fd file(openat(directory.get(), name.c_str(), O_RDWR | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC));
    if (!file.ok() && errno != ENOENT) return failure("The saved Arch download is unavailable.");
    if (file.ok()) {
        struct stat metadata{};
        if (fstat(file.get(), &metadata) || !S_ISREG(metadata.st_mode) || metadata.st_uid != 0 ||
            metadata.st_nlink != 1 || metadata.st_mode & 0077 || metadata.st_size < 0 ||
            static_cast<uint64_t>(metadata.st_size) > bytes)
            return failure("The saved Arch download has unexpected metadata.");
    }
    if (!file.ok() || reset) {
        std::string token;
        if (!nonce(&token)) return failure("Could not prepare the download.");
        const auto temporary = "new-" + token;
        unique_fd next(openat(directory.get(), temporary.c_str(), O_RDWR | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600));
        if (!next.ok() || fsync(next.get()) ||
            renameat(directory.get(), temporary.c_str(), directory.get(), name.c_str()) || fsync(directory.get()))
            return failure("Could not prepare private download storage.");
        file = std::move(next);
    }
    *result = android::os::ParcelFileDescriptor(std::move(file));
    return Status::ok();
}

class ArchBoot final : public BnArchBootService {
    std::mutex lock_;
    archboot::ReleaseCatalog catalog_;
    std::string catalogId_;
    archboot::SupportManifest support_;
    std::string supportId_, supportDocument_;
    std::vector<uint8_t> supportSignature_;
    ArchState cached_;
    ArchOperation operation_;
    std::atomic<bool> cancelled_{false};
    std::thread worker_;
    bool setupChecked_ = false;

    const archboot::ReleaseImage* release(const std::string& catalog, const std::string& build) const {
        if (catalog.empty() || catalog != catalogId_) return nullptr;
        for (const auto& image : catalog_.images) if (image.buildId == build) return &image;
        return nullptr;
    }
    bool loadSupport(const std::string& id, archboot::SupportManifest* manifest,
                      std::string* document, std::vector<uint8_t>* signature) const {
        if (id.size() != 64 || id.find_first_not_of("0123456789abcdef") != std::string::npos) return false;
        unique_fd directory = privateDirectory("support", id, false);
        std::string text, proof;
        if (!directory.ok() || !readSmallAt(directory.get(), "manifest.json", kMaxSupportDocumentBytes, &text) ||
            !readSmallAt(directory.get(), "manifest.json.sig", 16384, &proof) || digestText(text) != id)
            return false;
        const std::vector<uint8_t> key(kCatalogPublicKey, kCatalogPublicKey + sizeof(kCatalogPublicKey));
        std::vector<uint8_t> bytes(proof.begin(), proof.end());
        std::string error;
        if (!archboot::verifySupportManifest(text, bytes, key, kKernelImage, kKernelBuildId,
                                             kKernelBtf, kRootUuid, archboot::kSupportReaderVersion,
                                             manifest, &error)) return false;
        *document = std::move(text); *signature = std::move(bytes);
        return true;
    }
    void supportInfo(const archboot::SupportManifest& manifest, const std::string& id,
                      ArchSupportUpdate* result) const {
        result->id = manifest.id; result->manifestId = id;
        result->description.clear(); result->downloadBytes = 0; result->packages.clear();
        for (const auto& text : manifest.changes) {
            if (!result->description.empty()) result->description += '\n';
            result->description += text;
        }
        for (const auto& package : manifest.packages) {
            ArchSupportPackage item;
            item.role = package.role; item.name = package.name; item.version = package.version;
            item.filename = package.filename; item.bytes = static_cast<int64_t>(package.bytes);
            item.sha256 = package.sha256;
            const char* route = manifest.allowSnapshot ?
                "https://sourceforge.net/projects/purepixel17-tb132fu/files/arch/releases/support/" :
                "https://sourceforge.net/projects/purepixel17-tb132fu/files/arch/preview/support/";
            item.downloadUrl = route +
                manifest.id + '/' + package.filename + "/download";
            result->downloadBytes += item.bytes;
            result->packages.push_back(std::move(item));
        }
    }
    void progress(const char* phase, uint64_t done = 0, uint64_t total = 0) {
        std::lock_guard<std::mutex> guard(lock_);
        operation_.phase = phase;
        operation_.completedBytes = static_cast<int64_t>(done);
        operation_.totalBytes = static_cast<int64_t>(total);
    }
    void finishJob(const archboot::ImageResult& errors, const std::string& warning = "") {
        for (size_t i = 0; i < errors.count; ++i)
            ALOGE("Arch operation phase=%s error=%lld index=%d", errors.failures[i].operation,
                  static_cast<long long>(errors.failures[i].code), errors.failures[i].fileIndex);
        std::lock_guard<std::mutex> guard(lock_);
        operation_.running = false;
        operation_.canCancel = false;
        operation_.successful = errors.ok();
        operation_.phase = errors.ok() ? "Complete" : "Stopped";
        if (errors.ok()) operation_.problem = warning;
        else if (operation_.kind.rfind("support_", 0) == 0) {
            if (errors.failures[0].code == ECANCELED)
                operation_.problem = "Support update cancelled. Check the SD card's update status.";
            else if (errors.failures[0].code == ENOSPC)
                operation_.problem = "More temporary space is needed for this support update.";
            else if (errors.failures[0].code == EBADMSG)
                operation_.problem = "The support update could not be verified. Open its status before downloading it again.";
            else if (errors.failures[0].code == ESTALE)
                operation_.problem = "The installation or staged update changed. The available copies have been kept for review.";
            else operation_.problem = "The support update stopped. Open its status to continue or cancel it safely.";
        }
        else if (errors.failures[0].code == ECANCELED) operation_.problem = "Setup cancelled.";
        else if (errors.failures[0].code == ENOSPC) operation_.problem =
            "Storage ran out of space. Recover the interrupted setup, then free space before trying again.";
        else if (errors.failures[0].code == EBUSY || errors.failures[0].code == EAGAIN) operation_.problem =
            "An Arch image is still in use. Finish other SD activity, then recover setup.";
        else if (errors.failures[0].code == EBADMSG) operation_.problem =
            "The image could not be verified. Recover setup before downloading it again.";
        else operation_.problem = "The operation stopped. Reopen the SD card below to recover any interrupted setup.";
    }
    bool commitAdmission(StorageContext& context, archboot::ImageResult* errors) {
        if (!sameMedia(context) || !kernelCompatible() || !noBootRequest(context)) {
            errors->add("installation-final-admission", ESTALE); return false;
        }
        std::lock_guard<std::mutex> guard(lock_);
        if (cancelled_.load()) { errors->add("installation-cancelled", ECANCELED); return false; }
        operation_.canCancel = false;
        operation_.phase = "Finishing setup";
        return true;
    }
    void installWorker(StorageContext context, archboot::ReleaseImage image,
                       archboot::FirmwareSnapshot firmware, unique_fd source,
                       std::string token, std::string expected, uint64_t bytes) {
        archboot::InstallationStore store(context.images.get(), context.state.get(),
                                         context.mount.uuid, context.card, kRootUuid);
        archboot::InstallationJournal journal;
        unique_fd cache, target;
        const std::string cacheName = "cache-" + token;
        bool begun = false;
        auto work = [&]() -> archboot::ImageResult {
            auto result = store.begin(expected.empty() ? "install" : "reinstall", token, expected,
                                      image.buildId, bytes, &journal);
            if (!result.ok()) return result;
            begun = true;
            cache.reset(openat(context.state.get(), cacheName.c_str(),
                                O_RDWR | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600));
            if (!cache.ok()) { result.add("package-private-cache", errno); return result; }
            archboot::TransferControl control;
            control.cancelled = [&] { return cancelled_.load(); };
            control.progress = [&](uint64_t done, uint64_t total) { progress("Verifying download", done, total); };
            result = archboot::cacheVerifiedPackage(source.get(), cache.get(), image, control);
            closeChecked(&source, &result);
            if (!result.ok()) return result;
            int descriptor = -1;
            result = store.createStage(journal, &descriptor);
            if (!result.ok()) return result;
            target.reset(descriptor);
            control.progress = [&](uint64_t done, uint64_t total) { progress("Preparing Arch storage", done, total); };
            result = archboot::expandVerifiedPackage(cache.get(), target.get(), image, control);
            if (!result.ok()) return result;
            archboot::ImageDetails details;
            result = archboot::inspectImageDetails(target.get(), image.imageBytes, kRootUuid, &details);
            if (!result.ok()) return result;
            Json::Value release;
            if (!parseObject(details.releaseDocument, &release) || !release["build_id"].isString() ||
                release["build_id"].asString() != image.buildId || !details.installationDocument.empty() ||
                !archboot::imageSupportMatches(details, kKernelImage, kKernelBuildId)) {
                result.add("image-release-identity", EBADMSG); return result;
            }
            progress("Adding tablet support");
            if (cancelled_.load()) { result.add("installation-cancelled", ECANCELED); return result; }
            result = archboot::populateImageFirmware(target.get(), image.imageBytes, kRootUuid, firmware.files);
            if (!result.ok()) return result;
            Json::Value marker(Json::objectValue);
            marker["version"] = 1; marker["id"] = token; marker["build_id"] = image.buildId;
            marker["base_image_sha256"] = image.imageSha256; marker["kernel_image_sha256"] = kKernelImage;
            marker["firmware_cohort"] = firmware.cohort; marker["volume_uuid"] = context.mount.uuid;
            marker["selected_bytes"] = Json::UInt64(bytes);
            result = archboot::stampImageInstallation(target.get(), image.imageBytes, kRootUuid, encodeObject(marker));
            if (!result.ok()) return result;
            progress(bytes == image.imageBytes ? "Checking Arch storage" : "Expanding and checking storage");
            const auto grown = archboot::growImageFilesystem(target.get(), image.imageBytes, bytes, kRootUuid);
            result = grown.result;
            closeChecked(&target, &result);
            if (!result.ok()) return result;
            result = store.ready(&journal);
            if (!result.ok() || !commitAdmission(context, &result)) return result;
            return store.commit(&journal);
        };
        auto errors = work();
        closeChecked(&target, &errors); closeChecked(&source, &errors);
        archboot::ImageResult cacheErrors;
        cleanupCache(context.state.get(), cacheName, &cache, &cacheErrors);
        for (size_t i = 0; i < cacheErrors.count; ++i)
            ALOGE("Arch private-cache cleanup phase=%s error=%lld", cacheErrors.failures[i].operation,
                  static_cast<long long>(cacheErrors.failures[i].code));
        if (!errors.ok() && begun && errors.failures[0].code == ECANCELED && sameMedia(context)) {
            const auto inverse = store.recover(&journal);
            for (size_t i = 0; i < inverse.count; ++i)
                errors.add(inverse.failures[i].operation, inverse.failures[i].code, inverse.failures[i].fileIndex);
        }
        finishJob(errors, cacheErrors.ok() ? "" : "The SD operation completed; temporary download cleanup needs attention.");
    }
    bool copySupportPackage(int source, int directory, const archboot::SupportPackage& package,
                             archboot::ImageResult* errors) {
        std::string temporary;
        if (!nonce(&temporary)) { errors->add("support-package-nonce", EIO); return false; }
        temporary = "support-new-" + temporary;
        unique_fd target(openat(directory, temporary.c_str(), O_RDWR | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600));
        if (!target.ok()) { errors->add("support-package-create", errno); return false; }
        std::array<char, 262144> buffer{};
        uint64_t offset = 0;
        while (offset < package.bytes && errors->ok()) {
            if (cancelled_.load()) { errors->add("support-package-cancelled", ECANCELED); break; }
            const auto n = pread(source, buffer.data(), static_cast<size_t>(std::min<uint64_t>(buffer.size(), package.bytes - offset)),
                                  static_cast<off_t>(offset));
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) { errors->add("support-package-read", n < 0 ? errno : EIO); break; }
            size_t copied = 0;
            while (copied < static_cast<size_t>(n)) {
                const auto written = pwrite(target.get(), buffer.data() + copied, static_cast<size_t>(n) - copied,
                                              static_cast<off_t>(offset + copied));
                if (written < 0 && errno == EINTR) continue;
                if (written <= 0) { errors->add("support-package-write", written < 0 ? errno : EIO); break; }
                copied += static_cast<size_t>(written);
            }
            offset += copied;
            progress("Saving verified update packages", offset, package.bytes);
        }
        if (errors->ok() && fsync(target.get())) errors->add("support-package-sync", errno);
        if (errors->ok()) {
            std::string actual;
            if (!archboot::hashRegularFile(target.get(), package.bytes, &actual, errors, "support-package-readback") ||
                actual != package.sha256) errors->add("support-package-digest", EBADMSG);
        }
        closeChecked(&target, errors);
        if (errors->ok() && syscall(SYS_renameat2, directory, temporary.c_str(), directory,
                                     package.filename.c_str(), RENAME_NOREPLACE)) errors->add("support-package-publish", errno);
        if (errors->ok() && fsync(directory)) errors->add("support-package-directory-sync", errno);
        return errors->ok();
    }
    bool queueSupportRequest(StorageContext& context, archboot::SupportUpdateStore& updates,
                              archboot::SupportUpdateJournal* journal, archboot::ImageResult* errors) {
        if (!sameMedia(context) || !supportKernelCompatible()) {
            errors->add("support-handoff-device", ESTALE); return false;
        }
        std::string path;
        if (!requestDirectory(context.mount, &path)) { errors->add("support-request-directory", EIO); return false; }
        unique_fd boot = writableDirectory(path);
        if (!boot.ok()) { errors->add("support-request-directory-open", errno); return false; }
        const auto legacy = helper({"inspect", path, kKernelImage});
        if (legacy.code != 3 || legacy.captureError || legacy.spawnError || legacy.waitError) {
            errors->add("support-existing-os-request", EBUSY); return false;
        }
        archboot::SupportRequest existing;
        bool exists = false;
        *errors = archboot::readSupportRequest(boot.get(), kKernelImage, &existing, &exists);
        if (!errors->ok()) return false;
        if (journal->phase == "prepared") {
            *errors = updates.requested(journal);
            if (!errors->ok()) return false;
        }
        if (journal->phase != "requested") { errors->add("support-handoff-phase", ESTALE); return false; }
        if (exists && (existing.schemaVersion == archboot::kSupportRequestPrepareSnapshot) != journal->snapshot) {
            errors->add("support-wrong-method", ESTALE); return false;
        }
        const archboot::SupportRequest request{kKernelImage, journal->manifestSha256,
            journal->snapshot ? journal->sourceAnchor : journal->originalSha256,
            context.mount.uuid, context.card, journal->parentId, journal->operation, kGeneration,
            journal->snapshot ? archboot::kSupportRequestPrepareSnapshot :
                (exists ? existing.schemaVersion : archboot::kSupportRequestVerifyBeforeMaintenanceWrites)};
        if (exists) {
            if (archboot::supportRequestDocument(existing) != archboot::supportRequestDocument(request))
                errors->add("support-existing-request-changed", ESTALE);
        } else *errors = archboot::armSupportRequest(boot.get(), request);
        return errors->ok();
    }
    void supportWorker(StorageContext context, archboot::SupportManifest manifest,
                        std::string manifestId, std::string document, std::vector<uint8_t> signature,
                        std::string expected, uint32_t sourceIndex, std::string token, bool snapshot) {
        archboot::SupportUpdateStore updates(context.images.get(), context.state.get(),
                                             context.mount.uuid, context.card, kRootUuid);
        archboot::SupportUpdateJournal journal;
        bool begun = false;
        auto work = [&]() -> archboot::ImageResult {
            archboot::ImageResult errors;
            unique_fd downloads = privateDirectory("downloads", "", false);
            std::vector<unique_fd> packages;
            if (!downloads.ok()) { errors.add("support-download-cache", ENOENT); return errors; }
            for (const auto& package : manifest.packages) {
                unique_fd file(openat(downloads.get(), (package.sha256 + ".download").c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC));
                std::string actual;
                if (!file.ok() || !archboot::hashRegularFile(file.get(), package.bytes, &actual, &errors, "support-download-verify") ||
                    actual != package.sha256) {
                    errors.add("support-download-digest", EBADMSG); return errors;
                }
                packages.push_back(std::move(file));
            }
            if (!noBootRequest(context)) { errors.add("support-existing-boot-request", EBUSY); return errors; }
            errors = updates.begin(manifest, manifestId, sourceIndex, token, expected, &journal, snapshot);
            if (!errors.ok()) return errors;
            begun = true;
            struct Copy {
                ArchBoot* owner;
                static bool progress(uint64_t done, uint64_t total, bool checking, void* value) noexcept {
                    auto* self = static_cast<Copy*>(value);
                    if (self->owner->cancelled_.load()) return false;
                    self->owner->progress(checking ? "Verifying your Arch copy" : "Copying your Arch installation", done, total);
                    return true;
                }
            } copy{this};
            if (snapshot) progress("Checking the installed Arch version");
            errors = updates.copy(&journal, manifest, Copy::progress, &copy,
                archboot::InstallationStore::CloneReadback::VerifyBeforeMaintenanceWrites);
            if (!errors.ok()) return errors;
            unique_fd arch = childDirectory(context.media.get(), "arch", false, 0755);
            unique_fd board = arch.ok() ? childDirectory(arch.get(), "tb132fu", false, 0755) : unique_fd{};
            unique_fd directory = board.ok() ? childDirectory(board.get(), "updates", true, 0755) : unique_fd{};
            unique_fd update = directory.ok() ? childDirectory(directory.get(), token, true, 0755) : unique_fd{};
            unique_fd output = update.ok() ? childDirectory(update.get(), "packages", true, 0755) : unique_fd{};
            if (!output.ok()) { errors.add("support-staging-directory", errno ? errno : EIO); return errors; }
            if (!writeNewAt(update.get(), "manifest.json", document, &errors) ||
                !writeNewAt(update.get(), "manifest.json.sig", std::string(signature.begin(), signature.end()), &errors)) return errors;
            for (size_t i = 0; i < manifest.packages.size(); ++i)
                if (!copySupportPackage(packages[i].get(), output.get(), manifest.packages[i], &errors)) return errors;
            Json::Value metadata;
            metadata["version"] = 1; metadata["operation"] = token; metadata["installed_id"] = expected;
            metadata["manifest_sha256"] = manifestId; metadata["source_index"] = sourceIndex;
            metadata["image_bytes"] = Json::UInt64(journal.bytes);
            if (!writeNewAt(update.get(), "context.json", encodeObject(metadata), &errors)) return errors;
            {
                std::lock_guard<std::mutex> guard(lock_);
                if (cancelled_.load()) { errors.add("support-update-cancelled", ECANCELED); return errors; }
                operation_.canCancel = false;
            }
            progress("Preparing the update restart");
            queueSupportRequest(context, updates, &journal, &errors);
            return errors;
        };
        auto errors = work();
        if (!errors.ok() && begun && errors.failures[0].code == ECANCELED && sameMedia(context)) {
            const auto inverse = updates.cancel(&journal);
            for (size_t i = 0; i < inverse.count; ++i)
                errors.add(inverse.failures[i].operation, inverse.failures[i].code, inverse.failures[i].fileIndex);
        }
        finishJob(errors, errors.ok() ? "Ready to restart and apply the verified Arch support update." : "");
    }
    unique_fd supportDirectory(int media, const std::string& token) const {
        if (!archboot::validNonce(token)) return {};
        unique_fd arch = childDirectory(media, "arch", false, 0755);
        unique_fd board = arch.ok() ? childDirectory(arch.get(), "tb132fu", false, 0755) : unique_fd{};
        unique_fd updates = board.ok() ? childDirectory(board.get(), "updates", false, 0755) : unique_fd{};
        return updates.ok() ? childDirectory(updates.get(), token, false, 0755) : unique_fd{};
    }
    bool readyForVerification(int media, const archboot::SupportUpdateJournal& journal,
                              archboot::snapshot::Proof* proof = nullptr) const {
        if (journal.phase != "requested" || journal.targetImage != kKernelImage) return false;
        unique_fd arch = childDirectory(media, "arch", false, 0755);
        unique_fd board = arch.ok() ? childDirectory(arch.get(), "tb132fu", false, 0755) : unique_fd{};
        unique_fd boot = board.ok() ? childDirectory(board.get(), "boot", false, 0755) : unique_fd{};
        unique_fd update = supportDirectory(media, journal.operation);
        if (!boot.ok() || !update.ok()) return false;
        archboot::SupportRequest queued;
        bool pending = false;
        std::string retired, saved;
        Json::Value status;
        return archboot::readSupportRequest(boot.get(), kKernelImage, &queued, &pending).ok() &&
            !pending &&
            readSmallAt(boot.get(), ("support-consumed-" + journal.operation).c_str(), 4096, &retired, false) &&
            readSmallAt(update.get(), "result.json", 16384, &saved, false) && parseObject(saved, &status) &&
            archboot::supportFinishReady(journal, kKernelImage, kGeneration, pending, retired, status) &&
            (!journal.snapshot || archboot::snapshotProof(journal, status, proof));
    }
    bool supportAssets(const StorageContext& context, const archboot::SupportUpdateJournal& journal,
                        const archboot::SupportManifest& manifest, const std::string& document,
                        const std::vector<uint8_t>& signature, archboot::ImageResult* errors) const {
        unique_fd update = supportDirectory(context.media.get(), journal.operation);
        std::string text, proof, metadata;
        if (!update.ok() || !readSmallAt(update.get(), "manifest.json", kMaxSupportDocumentBytes, &text, false) ||
            !readSmallAt(update.get(), "manifest.json.sig", 16384, &proof, false) ||
            text != document || proof != std::string(signature.begin(), signature.end()) ||
            !readSmallAt(update.get(), "context.json", 8192, &metadata, false)) {
            errors->add("support-assets-incomplete", EBADMSG); return false;
        }
        Json::Value source;
        if (!parseObject(metadata, &source) || source["operation"] != journal.operation ||
            source["installed_id"] != journal.parentId || source["manifest_sha256"] != journal.manifestSha256 ||
            !source["source_index"].isUInt() || source["source_index"].asUInt() != journal.sourceIndex ||
            !source["image_bytes"].isUInt64() || source["image_bytes"].asUInt64() != journal.bytes) {
            errors->add("support-assets-context", ESTALE); return false;
        }
        unique_fd packages = childDirectory(update.get(), "packages", false, 0755);
        if (!packages.ok()) { errors->add("support-assets-packages", ENOENT); return false; }
        for (const auto& package : manifest.packages) {
            unique_fd file(openat(packages.get(), package.filename.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC));
            std::string digest;
            if (!file.ok() || !archboot::hashRegularFile(file.get(), package.bytes, &digest, errors, "support-assets-package") ||
                digest != package.sha256) { errors->add("support-assets-digest", EBADMSG); return false; }
            closeChecked(&file, errors);
            if (!errors->ok()) return false;
        }
        return true;
    }
    void resumeSupportWorker(StorageContext context, archboot::SupportUpdateJournal journal,
                              archboot::SupportManifest manifest, std::string document,
                              std::vector<uint8_t> signature, archboot::ContinueSupport action) {
        const bool cancelling = action == archboot::ContinueSupport::Cancel;
        archboot::SupportUpdateStore updates(context.images.get(), context.state.get(),
                                             context.mount.uuid, context.card, kRootUuid);
        auto work = [&]() -> archboot::ImageResult {
            archboot::ImageResult errors;
            if (!sameMedia(context) || !kernelCompatible()) { errors.add("support-resume-device", ESTALE); return errors; }
            std::string requestPath;
            if (!requestDirectory(context.mount, &requestPath)) { errors.add("support-resume-boot-directory", EIO); return errors; }
            unique_fd boot = writableDirectory(requestPath);
            if (!boot.ok()) { errors.add("support-resume-boot-open", errno); return errors; }
            archboot::SupportRequest queued;
            bool pending = false;
            errors = archboot::readSupportRequest(boot.get(), journal.targetImage, &queued, &pending);
            if (!errors.ok()) return errors;
            if (pending && (queued.operation != journal.operation ||
                    !archboot::consumedSupportMatches(journal, kGeneration, archboot::supportRequestDocument(queued)))) {
                errors.add("support-resume-other-request", ESTALE); return errors;
            }
            auto snapshotFinish = [&](const archboot::snapshot::Proof* proof) {
                unique_fd dir = supportDirectory(context.media.get(), journal.operation);
                if (!sameMedia(context) || !noBootRequest(context)) {
                    errors.add("snapshot-finish-device", ESTALE); return errors;
                }
                if (proof && (!dir.ok() || !supportAssets(context, journal, manifest, document, signature, &errors))) {
                    if (errors.ok()) errors.add("snapshot-assets", ESTALE);
                    return errors;
                }
                return updates.finishSnapshot(&journal, cancelling ? nullptr : &manifest, dir.get(),
                    proof, cancelling, [](const char* label, uint64_t done, uint64_t total, void* self) noexcept {
                        static_cast<ArchBoot*>(self)->progress(label, done, total);
                    }, this);
            };
            if (cancelling) {
                if (pending) {
                    errors = archboot::retireSupportRequest(boot.get(), journal.targetImage, journal.operation, false, &queued);
                    if (!errors.ok()) return errors;
                }
                progress("Keeping your original Arch installation");
                if (journal.snapshot) return snapshotFinish(nullptr);
                return updates.cancel(&journal);
            }
            if (!supportKernelCompatible() || journal.targetImage != manifest.kernelImage ||
                journal.targetImage != kKernelImage) {
                errors.add("support-resume-kernel", ESTALE); return errors;
            }
            auto publish = [&]() {
                {
                    std::lock_guard<std::mutex> guard(lock_);
                    operation_.kind = "support_finish";
                    operation_.canCancel = false;
                }
                progress("Checking the updated Arch support files");
                if (journal.snapshot) {
                    if (journal.hasRecovery()) return snapshotFinish(nullptr);
                    archboot::snapshot::Proof proof;
                    if (!manifest.allowSnapshot || !readyForVerification(context.media.get(), journal, &proof)) {
                        errors.add("snapshot-not-prepared", EBADMSG); return errors;
                    }
                    return snapshotFinish(&proof);
                }
                return updates.publish(&journal, manifest,
                    [](uint64_t done, uint64_t total, void* context) noexcept {
                        static_cast<ArchBoot*>(context)->progress(
                            "Verifying your original Arch copy", done, total);
                    }, this);
            };
            // A notification may outlive its card or transaction. It may
            // finish an existing update, never re-arm maintenance.
            if (action == archboot::ContinueSupport::FinishOnly) {
                if (pending || !readyForVerification(context.media.get(), journal) ||
                    !noBootRequest(context) || !sameMedia(context)) {
                    errors.add("support-verification-not-ready", ESTALE);
                    return errors;
                }
                return publish();
            }
            if (journal.hasRecovery()) {
                if (pending || journal.phase == "rolling_back" || journal.phase == "restored") {
                    errors.add("snapshot-recovery-action", EBUSY); return errors;
                }
                return publish();
            }
            bool consumed = false;
            std::string retired;
            if (readSmallAt(boot.get(), ("support-consumed-" + journal.operation).c_str(), 4096, &retired, false)) {
                consumed = archboot::consumedSupportMatches(journal, kGeneration, retired);
                if (!consumed) { errors.add("support-retired-request-context", ESTALE); return errors; }
            }
            if (journal.phase == "handoff" || consumed) {
                if (pending) { errors.add("support-consumed-and-pending", ESTALE); return errors; }
                unique_fd update = supportDirectory(context.media.get(), journal.operation);
                std::string saved;
                Json::Value status;
                if (journal.phase != "handoff" && update.ok() &&
                    readSmallAt(update.get(), "result.json", 16384, &saved, false) && parseObject(saved, &status) &&
                    status["operation"] == journal.operation && status["manifest_sha256"] == journal.manifestSha256 &&
                    status["status"] == "FAILED_ORIGINAL_RETAINED") {
                    errors.add("support-previous-package-step-failed", EIO); return errors;
                }
                return publish();
            }
            if (journal.phase != "prepared" && journal.phase != "requested") {
                errors.add("support-resume-phase", EBUSY); return errors;
            }
            if (!supportAssets(context, journal, manifest, document, signature, &errors)) return errors;
            {
                std::lock_guard<std::mutex> guard(lock_);
                operation_.kind = "support_prepare";
                operation_.canCancel = false;
            }
            queueSupportRequest(context, updates, &journal, &errors);
            return errors;
        };
        const auto errors = work();
        bool released = true;
        if (errors.ok() && (journal.phase == "complete" || journal.phase == "cancelled") &&
            sameMedia(context) && noBootRequest(context)) {
            // Cancelling must still work when the old signed manifest has
            // become unavailable. Cleanup is separate from the install result.
            if (!cancelling || loadSupport(journal.manifestSha256, &manifest, &document, &signature)) {
                unique_fd dir = supportDirectory(context.media.get(), journal.operation);
                unique_fd packages = dir.ok() ? childDirectory(dir.get(), "packages", false, 0755) : unique_fd{};
                unique_fd downloads = privateDirectory("downloads", "", false);
                archboot::snapshot::Proof proof;
                const archboot::snapshot::Proof* selected = nullptr;
                if (journal.snapshot && dir.ok()) {
                    std::string text;
                    Json::Value report;
                    if (readSmallAt(dir.get(), "result.json", 16384, &text, false) && parseObject(text, &report) &&
                        report["operation"] == journal.operation && report["manifest_sha256"] == journal.manifestSha256 &&
                        report["status"] == "READY_FOR_ANDROID_VERIFICATION" &&
                        archboot::snapshotProof(journal, report, &proof)) selected = &proof;
                }
                progress("Removing temporary support files");
                const auto cleanup = updates.releasePayloads(journal, manifest, dir.get(), packages.get(),
                                                             downloads.get(), selected);
                if (!cleanup.ok()) {
                    released = false;
                    for (size_t i = 0; i < cleanup.count; ++i)
                        ALOGW("Arch temporary file phase=%s error=%lld", cleanup.failures[i].operation,
                              static_cast<long long>(cleanup.failures[i].code));
                }
            }
        }
        std::string message;
        if (errors.ok()) {
            if (cancelling) message = "Your original Arch installation has been kept.";
            else if (journal.phase == "complete")
                message = "Arch support is updated. Your accounts, apps and files have been kept.";
            else message = "Ready to restart and apply the verified Arch support update.";
            if (!released) message += " Some temporary files could not be removed.";
        }
        finishJob(errors, message);
    }
    bool startOperation(const std::string& uuid, const std::string& kind, std::string* token) {
        if (operation_.running || !nonce(token)) return false;
        if (worker_.joinable()) worker_.join();
        operation_ = ArchOperation{};
        operation_.id = *token; operation_.volumeUuid = uuid; operation_.kind = kind;
        operation_.phase = "Preparing"; operation_.running = true; operation_.canCancel = true;
        cancelled_.store(false);
        return true;
    }
    Status verifyAndCacheSupport(const std::string& text,
                                 const std::vector<uint8_t>& signature,
                                 ArchSupportUpdate* result) {
        std::lock_guard<std::mutex> guard(lock_);
        if (!supportKernelCompatible()) return failure("A matching Pure Pixel kernel is required for this update.");
        archboot::SupportManifest candidate;
        std::string error;
        const std::vector<uint8_t> key(kCatalogPublicKey, kCatalogPublicKey + sizeof(kCatalogPublicKey));
        if (!archboot::verifySupportManifest(text, signature, key, kKernelImage, kKernelBuildId,
                                             kKernelBtf, kRootUuid, archboot::kSupportReaderVersion,
                                             &candidate, &error)) return failure(error);
        const auto id = digestText(text);
        unique_fd directory = privateDirectory("support", id, true);
        archboot::ImageResult stored;
        const std::string proof(signature.begin(), signature.end());
        if (!directory.ok() || !cachedDocumentAt(directory.get(), "manifest.json", text, &stored) ||
            !cachedDocumentAt(directory.get(), "manifest.json.sig", proof, &stored))
            return failure("The verified support update could not be saved.");
        supportInfo(candidate, id, result);
        support_ = std::move(candidate); supportId_ = id;
        supportDocument_ = text; supportSignature_ = signature;
        return Status::ok();
    }

public:
    ~ArchBoot() override {
        cancelled_.store(true);
        if (worker_.joinable()) worker_.join();
    }
    Status checkSupportUpdate(const std::vector<uint8_t>& document,
                              const std::vector<uint8_t>& signature,
                              ArchSupportUpdate* result) override {
        if (!authorized()) return denied();
        if (document.empty() || document.size() > kMaxSupportDocumentBytes)
            return failure("Invalid Arch support metadata.");
        return verifyAndCacheSupport(std::string(document.begin(), document.end()), signature, result);
    }

    Status openSupportManifestInput(android::os::ParcelFileDescriptor* result) override {
        if (!authorized()) return denied();
        unique_fd downloads = privateDirectory("downloads", "", true);
        if (!downloads.ok()) return failure("Could not prepare the Arch support manifest.");
        // Use the same daemon-owned label as the approved download FDs.
        // The anonymous F2FS inode is retired when both sides close it.
        unique_fd input(openat(downloads.get(), ".", O_RDWR | O_TMPFILE | O_CLOEXEC, 0600));
        if (!input.ok()) return failure("Could not prepare the Arch support manifest.");
        *result = android::os::ParcelFileDescriptor(std::move(input));
        return Status::ok();
    }

    Status checkSupportManifest(const android::os::ParcelFileDescriptor& document,
                               const std::vector<uint8_t>& signature,
                               ArchSupportUpdate* result) override {
        if (!authorized()) return denied();
        struct stat info{};
        std::string text;
        if (fstat(document.get(), &info) || !S_ISREG(info.st_mode) || info.st_nlink != 0 ||
            info.st_uid != 0 || (info.st_mode & 0077) ||
            !readSmallFile(document.get(), info, kMaxSupportDocumentBytes, &text))
            return failure("Could not read the Arch support manifest.");
        return verifyAndCacheSupport(text, signature, result);
    }

    Status checkCatalog(const std::vector<uint8_t>& document,
                        const std::vector<uint8_t>& signature, ArchCatalog* result) override {
        if (!authorized()) return denied();
        std::lock_guard<std::mutex> guard(lock_);
        if (!kernelCompatible()) return failure("A compatible Pure Pixel kernel is required.");
        archboot::ReleaseCatalog candidate;
        std::string error;
        const std::vector<uint8_t> key(kCatalogPublicKey, kCatalogPublicKey + sizeof(kCatalogPublicKey));
        const std::string text(document.begin(), document.end());
        if (!archboot::verifyCatalog(text, signature, key, kKernelImage, kRootUuid,
                                     archboot::kSupportReaderVersion, &candidate, &error)) return failure(error);
        std::array<uint8_t, SHA256_DIGEST_LENGTH> digest{};
        SHA256(document.data(), document.size(), digest.data());
        constexpr char digits[] = "0123456789abcdef";
        std::string id;
        for (uint8_t byte : digest) { id += digits[byte >> 4]; id += digits[byte & 15]; }
        result->version = 1;
        result->catalogId = id;
        result->latest = candidate.latest;
        result->images.clear();
        for (const auto& source : candidate.images) {
            ArchRelease image;
            image.buildId = source.buildId;
            image.downloadUrl = source.downloadUrl;
            image.compressedBytes = static_cast<int64_t>(source.compressedBytes);
            image.compressedSha256 = source.compressedSha256;
            image.imageBytes = static_cast<int64_t>(source.imageBytes);
            image.imageSha256 = source.imageSha256;
            result->images.push_back(std::move(image));
        }
        catalog_ = std::move(candidate);
        catalogId_ = std::move(id);
        return Status::ok();
    }

    Status openDownload(const std::string& catalog, const std::string& build, bool reset,
                        android::os::ParcelFileDescriptor* result) override {
        if (!authorized()) return denied();
        std::lock_guard<std::mutex> guard(lock_);
        const auto* selected = release(catalog, build);
        if (!selected || !kernelCompatible() || operation_.running)
            return failure("Select an available Arch image after the current operation finishes.");
        return openPrivateDownload(selected->compressedSha256, selected->compressedBytes, reset, result);
    }

    Status openSupportDownload(const std::string& manifestId, const std::string& role, bool reset,
                               android::os::ParcelFileDescriptor* result) override {
        if (!authorized()) return denied();
        std::lock_guard<std::mutex> guard(lock_);
        if (operation_.running || !supportKernelCompatible()) return failure("Finish the current operation before downloading support.");
        archboot::SupportManifest manifest; std::string text; std::vector<uint8_t> proof;
        if (!loadSupport(manifestId, &manifest, &text, &proof)) return failure("Check for a verified Arch support update first.");
        for (const auto& package : manifest.packages)
            if (package.role == role) return openPrivateDownload(package.sha256, package.bytes, reset, result);
        return failure("The selected support package is unavailable.");
    }

    Status updateSupport(const std::string& uuid, const std::string& selected,
                          const std::string& manifestId, const std::string& expected,
                          std::string* result) override {
        return beginSupport(uuid, selected, manifestId, expected, false, result);
    }

    Status updateSupportSnapshot(const std::string& uuid, const std::string& selected,
                                 const std::string& manifestId, const std::string& expected,
                                 std::string* result) override {
        return beginSupport(uuid, selected, manifestId, expected, true, result);
    }

    Status beginSupport(const std::string& uuid, const std::string& selected,
                        const std::string& manifestId, const std::string& expected,
                        bool snapshot, std::string* result) {
        if (!authorized()) return denied();
        std::lock_guard<std::mutex> guard(lock_);
        if (operation_.running || !supportKernelCompatible() || !archboot::validNonce(expected))
            return failure("Refresh the managed Arch installation before updating it.");
        archboot::SupportManifest manifest; std::string document; std::vector<uint8_t> signature;
        if (!loadSupport(manifestId, &manifest, &document, &signature))
            return failure("Check for a verified support update first.");
        StorageContext context;
        if (!storageContext(uuid, selected, mounts(), false, &context) || !noBootRequest(context))
            return failure("Reconnect the selected SD card and cancel any pending boot choice.");
        archboot::SupportUpdateStore updates(context.images.get(), context.state.get(), uuid, context.card, kRootUuid);
        archboot::SupportUpdateJournal pending; bool updateExists = false;
        if (!updates.read(&pending, &updateExists).ok() || (updateExists && archboot::SupportUpdateStore::active(pending)))
            return failure("Continue or cancel the pending support update first.");
        struct stat identity{};
        unique_fd image = openImage(context.mount, &identity);
        archboot::ImageDetails details;
        if (!image.ok() || !archboot::inspectBootImageDetails(image.get(), identity.st_size, kRootUuid, &details).ok())
            return failure("The existing Arch installation could not be checked.");
        Json::Value marker;
        if (!parseObject(details.installationDocument, &marker) || marker["id"] != expected)
            return failure("The installed Arch selection changed. Refresh it first.");
        uint32_t chosen = 0;
        bool accepted = false;
        for (uint32_t i = 0; i < manifest.sources.size(); ++i) {
            const auto& source = manifest.sources[i];
            if (!source.hasPayloads() || !supportSourceMetadata(details, source)) continue;
            const auto checked = archboot::verifyImageSupportFiles(image.get(), identity.st_size, kRootUuid,
                *source.payloads, true, source.kernelRelease);
            if (checked.ok()) { chosen = i; accepted = true; break; }
            for (size_t n = 0; n < checked.count; ++n)
                ALOGI("Support predecessor phase=%s code=%lld index=%d", checked.failures[n].operation,
                    static_cast<long long>(checked.failures[n].code), checked.failures[n].fileIndex);
        }
        archboot::ImageResult closed;
        closeChecked(&image, &closed);
        if (!accepted || !closed.ok())
            return failure("This installed support set needs review before updating. Your Arch files have been kept.");
        std::string token;
        if (snapshot && (!manifest.allowSnapshot ||
                !archboot::SupportUpdateStore::snapshotFits(context.state.get(), identity.st_size)))
            return failure("The faster update needs more internal space. Refresh or use a full SD copy.");
        if (!startOperation(uuid, "support_prepare", &token)) return failure("Another Arch operation is running.");
        worker_ = std::thread(&ArchBoot::supportWorker, this, std::move(context), std::move(manifest),
            manifestId, std::move(document), std::move(signature), expected, chosen, token, snapshot);
        *result = token;
        return Status::ok();
    }

    Status resumeSupport(const std::string& uuid, const std::string& selected,
                          const std::string& operation, std::string* result) override {
        return continueSupport(uuid, selected, operation, archboot::ContinueSupport::Resume, result);
    }

    Status finishSupport(const std::string& uuid, const std::string& selected,
                         const std::string& operation, std::string* result) override {
        return continueSupport(uuid, selected, operation, archboot::ContinueSupport::FinishOnly, result);
    }

    Status continueSupport(const std::string& uuid, const std::string& selected,
                           const std::string& operation, archboot::ContinueSupport action,
                           std::string* result) {
        if (!authorized()) return denied();
        std::lock_guard<std::mutex> guard(lock_);
        if (operation_.running || !archboot::validNonce(operation)) return failure("Wait for the current Arch operation.");
        StorageContext context;
        if (!storageContext(uuid, selected, mounts(), false, &context)) return failure("Reconnect the original SD card.");
        archboot::SupportUpdateStore updates(context.images.get(), context.state.get(), uuid, context.card, kRootUuid);
        archboot::SupportUpdateJournal journal; bool exists = false;
        if (!updates.read(&journal, &exists).ok() || !exists || journal.operation != operation ||
            !archboot::SupportUpdateStore::active(journal) || journal.phase == "copying" || journal.phase == "conflict")
            return failure("This update cannot continue. Check its status and keep the original installation.");
        if (action == archboot::ContinueSupport::FinishOnly &&
            !readyForVerification(context.media.get(), journal))
            return failure("Verification is no longer ready. Open Boot Arch to check the update.");
        archboot::SupportManifest manifest; std::string document; std::vector<uint8_t> signature;
        if (!loadSupport(journal.manifestSha256, &manifest, &document, &signature))
            return failure("The saved update metadata is unavailable. Check for the matching update again.");
        std::string token;
        if (!startOperation(uuid, "support_finish", &token)) return failure("Another Arch operation is running.");
        operation_.canCancel = false;
        worker_ = std::thread(&ArchBoot::resumeSupportWorker, this, std::move(context), journal,
            std::move(manifest), std::move(document), std::move(signature), action);
        *result = token;
        return Status::ok();
    }

    Status cancelSupport(const std::string& uuid, const std::string& selected,
                          const std::string& operation, std::string* result) override {
        if (!authorized()) return denied();
        std::lock_guard<std::mutex> guard(lock_);
        if (operation_.running || !archboot::validNonce(operation)) return failure("Wait for the current Arch operation.");
        StorageContext context;
        if (!storageContext(uuid, selected, mounts(), false, &context)) return failure("Reconnect the original SD card.");
        archboot::SupportUpdateStore updates(context.images.get(), context.state.get(), uuid, context.card, kRootUuid);
        archboot::SupportUpdateJournal journal; bool exists = false;
        if (!updates.read(&journal, &exists).ok() || !exists || journal.operation != operation ||
            !archboot::SupportUpdateStore::active(journal)) return failure("The pending support update changed. Refresh it first.");
        std::string token;
        if (!startOperation(uuid, "support_cancel", &token)) return failure("Another Arch operation is running.");
        operation_.canCancel = false;
        worker_ = std::thread(&ArchBoot::resumeSupportWorker, this, std::move(context), journal,
            archboot::SupportManifest{}, std::string{}, std::vector<uint8_t>{}, archboot::ContinueSupport::Cancel);
        *result = token;
        return Status::ok();
    }

    Status install(const std::string& uuid, const std::string& selectedId, const std::string& catalog,
                   const std::string& build, const android::os::ParcelFileDescriptor& package,
                   int64_t bytes, const std::string& expected, std::string* result) override {
        if (!authorized()) return denied();
        std::lock_guard<std::mutex> guard(lock_);
        const auto* selected = release(catalog, build);
        if (!selected || !kernelCompatible() || operation_.running ||
            (bytes != static_cast<int64_t>(16 * kGiB) && bytes != static_cast<int64_t>(32 * kGiB)) ||
            static_cast<uint64_t>(bytes) < selected->imageBytes ||
            (!expected.empty() && !archboot::validNonce(expected)))
            return failure("Select a compatible image, storage size and SD card.");
        unique_fd downloads = privateDirectory("downloads", "", false);
        struct stat sourceInfo{}, named{};
        if (!downloads.ok() || fstat(package.get(), &sourceInfo) || !S_ISREG(sourceInfo.st_mode) ||
            sourceInfo.st_nlink != 1 || sourceInfo.st_uid != 0 || sourceInfo.st_size < 0 ||
            static_cast<uint64_t>(sourceInfo.st_size) != selected->compressedBytes ||
            fstatat(downloads.get(), (selected->compressedSha256 + ".download").c_str(), &named, AT_SYMLINK_NOFOLLOW) ||
            sourceInfo.st_dev != named.st_dev || sourceInfo.st_ino != named.st_ino)
            return failure("Complete the verified Arch download or local import first.");
        unique_fd source(fcntl(package.get(), F_DUPFD_CLOEXEC, 3));
        if (!source.ok()) return failure("The downloaded image could not be opened.");
        archboot::FirmwareSnapshot firmware;
        std::string problem;
        if (!firmwareSnapshot(&firmware, &problem)) return failure(problem);
        StorageContext context;
        if (!storageContext(uuid, selectedId, mounts(), true, &context) || !noBootRequest(context))
            return failure("Reconnect the selected SD card and cancel any pending Arch boot choice.");
        struct statvfs space{}, internal{};
        if (fstatvfs(context.media.get(), &space) || fstatvfs(context.state.get(), &internal) ||
            space.f_flag & ST_RDONLY ||
            static_cast<uint64_t>(space.f_bavail) * space.f_frsize < static_cast<uint64_t>(bytes) + 512 * 1024 * 1024 ||
            static_cast<uint64_t>(internal.f_bavail) * internal.f_frsize < selected->compressedBytes + 256 * 1024 * 1024)
            return failure("The SD card needs room for the complete new image while the previous installation is kept.");
        std::string token;
        if (!startOperation(uuid, expected.empty() ? "install" : "reinstall", &token))
            return failure("Another Arch operation is in progress.");
        const auto image = *selected;
        worker_ = std::thread([this, context = std::move(context), image,
                               firmware = std::move(firmware), source = std::move(source),
                               token, expected, bytes]() mutable {
            installWorker(std::move(context), image, std::move(firmware), std::move(source),
                          token, expected, static_cast<uint64_t>(bytes));
        });
        *result = token;
        return Status::ok();
    }

    Status remove(const std::string& uuid, const std::string& selected, const std::string& expected,
                  std::string* result) override {
        if (!authorized()) return denied();
        std::lock_guard<std::mutex> guard(lock_);
        if (operation_.running || !kernelCompatible() || !archboot::validNonce(expected))
            return failure("Select a managed Arch installation after the current operation finishes.");
        StorageContext context;
        if (!storageContext(uuid, selected, mounts(), false, &context) || !noBootRequest(context))
            return failure("Reconnect the SD card and cancel its pending Arch boot choice.");
        std::string token;
        if (!startOperation(uuid, "remove", &token)) return failure("Another Arch operation is in progress.");
        worker_ = std::thread([this, context = std::move(context), expected, token]() mutable {
            archboot::InstallationStore store(context.images.get(), context.state.get(),
                                              context.mount.uuid, context.card, kRootUuid);
            archboot::InstallationJournal journal;
            auto errors = store.begin("remove", token, expected, "", 0, &journal);
            if (errors.ok() && commitAdmission(context, &errors)) errors = store.commit(&journal);
            if (!errors.ok() && errors.failures[0].code == ECANCELED && sameMedia(context)) {
                const auto inverse = store.recover(&journal);
                for (size_t i = 0; i < inverse.count; ++i)
                    errors.add(inverse.failures[i].operation, inverse.failures[i].code, inverse.failures[i].fileIndex);
            }
            finishJob(errors);
        });
        *result = token;
        return Status::ok();
    }

    Status recover(const std::string& uuid, const std::string& selected, const std::string& operation,
                   std::string* result) override {
        if (!authorized()) return denied();
        std::lock_guard<std::mutex> guard(lock_);
        if (operation_.running || !kernelCompatible() || !archboot::validNonce(operation))
            return failure("Wait for the current Arch operation to finish.");
        StorageContext context;
        if (!storageContext(uuid, selected, mounts(), false, &context) || !noBootRequest(context))
            return failure("Reconnect the original SD card and cancel its pending boot choice.");
        archboot::InstallationStore store(context.images.get(), context.state.get(), uuid, context.card, kRootUuid);
        archboot::InstallationJournal journal;
        bool exists = false;
        const auto loaded = store.read(&journal, &exists);
        if (!loaded.ok() || !exists || journal.operation != operation || !archboot::InstallationStore::active(journal))
            return failure("The saved setup operation changed. Refresh before trying again.");
        std::string token;
        if (!startOperation(uuid, "recover", &token)) return failure("Another Arch operation is in progress.");
        worker_ = std::thread([this, context = std::move(context), journal]() mutable {
            archboot::InstallationStore recovery(context.images.get(), context.state.get(),
                                                 context.mount.uuid, context.card, kRootUuid);
            archboot::ImageResult errors;
            if (commitAdmission(context, &errors)) errors = recovery.recover(&journal);
            finishJob(errors);
        });
        *result = token;
        return Status::ok();
    }

    Status cancelOperation(const std::string& operation) override {
        if (!authorized()) return denied();
        std::lock_guard<std::mutex> guard(lock_);
        if (operation_.id != operation || !operation_.running)
            return failure("The selected operation is no longer running.");
        if (!operation_.canCancel) return failure("The installation is finishing. Wait for it to complete.");
        cancelled_.store(true);
        return Status::ok();
    }

    Status getState(ArchState* result) override {
        if (!authorized()) return denied();
        std::lock_guard<std::mutex> guard(lock_);
        if (operation_.running) {
            *result = cached_;
            result->operation = operation_;
            return Status::ok();  // Do not reopen an image while its commit owns leases.
        }
        result->version = 2;
        result->operation = operation_;
        result->kernelCompatible = kernelCompatible();
        result->problem = result->kernelCompatible ? "" : "A compatible Pure Pixel kernel is required.";
        result->setupProblem.clear();
        archboot::FirmwareSnapshot firmware;
        result->setupSupported = result->kernelCompatible &&
            (setupChecked_ || firmwareSnapshot(&firmware, &result->setupProblem));
        setupChecked_ = result->setupSupported;
        result->installs.clear();
        for (const auto& mount : mounts()) {
            unique_fd media = openMedia(mount);
            if (!media.ok()) continue;
            ArchInstall install;
            install.volumeUuid = mount.uuid;
            install.description = "SD card · " + mount.uuid;
            install.availableBytes = 0;
            install.imageBytes = 0;
            install.installed = false;
            install.requestPending = false;
            install.pendingNonce = "";
            install.problem = "";
            install.buildId.clear(); install.installedId.clear(); install.usedBytes = 0;
            install.managed = false; install.interruptedOperation.clear();
            const std::string card = volumeIdentity(mount);
            install.selectionId = selectionId(mount, card);
            struct statvfs space{};
            if (!fstatvfs(media.get(), &space)) {
                install.availableBytes = static_cast<int64_t>(space.f_bavail) * space.f_frsize;
            }
            struct stat identity{};
            unique_fd image = openImage(mount, &identity);
            archboot::ImageDetails details;
            bool inspectedImage = false;
            bool bootSelectionClear = false;
            if (image.ok()) {
                install.installed = true;
                install.imageBytes = identity.st_size;
                const auto inspected = archboot::inspectBootImageDetails(image.get(), identity.st_size, kRootUuid, &details);
                if (inspected.ok()) {
                    inspectedImage = true;
                    install.usedBytes = static_cast<int64_t>(details.usedBytes);
                    Json::Value release, marker;
                    if (parseObject(details.releaseDocument, &release) && release["build_id"].isString())
                        install.buildId = release["build_id"].asString();
                    if (release["support_update"]["id"].isString())
                        install.supportVersion = release["support_update"]["id"].asString();
                    if (parseObject(details.installationDocument, &marker) && marker["id"].isString() &&
                        archboot::validNonce(marker["id"].asString())) install.installedId = marker["id"].asString();
                    if (!archboot::imageSupportMatches(details, kKernelImage, kKernelBuildId))
                        install.problem = "This installation needs support for the current kernel. Check for an Arch support update first.";
                } else {
                    install.problem = "This Arch image could not be checked. Its files have been left unchanged.";
                }
                std::string directory;
                if (!requestDirectory(mount, &directory)) {
                    install.problem = "The Arch boot folder is unavailable.";
                } else {
                    const auto saved = helper({"inspect", directory, kKernelImage});
                    if (saved.code == 0 && !saved.captureError) {
                        const std::string prefix = std::string("arch ") + kGeneration + " ";
                        if (saved.output.rfind(prefix, 0) == 0 && saved.output.size() == prefix.size() + 33 &&
                            saved.output.back() == '\n' &&
                            archboot::validNonce(saved.output.substr(prefix.size(), 32))) {
                            install.requestPending = true;
                            install.pendingNonce = saved.output.substr(prefix.size(), 32);
                        } else install.problem = "The saved boot choice is incompatible.";
                    } else if (saved.code != 3 || saved.captureError || saved.spawnError || saved.waitError) {
                        install.problem = "The saved boot choice could not be checked.";
                    } else {
                        bootSelectionClear = true;
                    }
                }
            }
            unique_fd state = card.empty() ? unique_fd{} : privateDirectory("cards", mount.uuid, false);
            unique_fd images = writableDirectory(mount.path + "/arch/tb132fu/a01");
            if (state.ok() && images.ok() && !card.empty()) {
                archboot::InstallationStore store(images.get(), state.get(), mount.uuid, card, kRootUuid);
                archboot::InstallationJournal journal;
                bool exists = false;
                const auto loaded = store.read(&journal, &exists);
                if (!loaded.ok()) install.problem = "The saved SD setup record could not be checked.";
                else if (exists && archboot::InstallationStore::active(journal)) {
                    install.interruptedOperation = journal.operation;
                    install.problem = "Setup was interrupted. Recover it before booting Arch.";
                } else if (exists) install.managed = !install.installedId.empty() &&
                    archboot::InstallationStore::installedId(journal) == install.installedId;
                archboot::SupportUpdateStore updates(images.get(), state.get(), mount.uuid, card, kRootUuid);
                archboot::SupportUpdateJournal update;
                bool updateExists = false;
                const auto updateState = updates.read(&update, &updateExists);
                if (!updateState.ok()) install.supportProblem = "The saved Arch update record could not be checked.";
                else if (updateExists && archboot::SupportUpdateStore::active(update)) {
                    install.supportOperation = update.operation;
                    install.supportPhase = update.phase;
                    install.supportSnapshot = update.snapshot;
                    if (update.hasRecovery() && exists &&
                        archboot::InstallationStore::installedId(journal) == update.operation) install.supportPhase = "published";
                    install.supportCanResume = update.phase == "prepared" || update.phase == "requested" ||
                        update.phase == "handoff" || update.phase == "applying" || update.phase == "published";
                    install.supportReadyToFinish = result->kernelCompatible && bootSelectionClear &&
                        install.managed && install.installedId == update.parentId &&
                        install.buildId == update.imageBuild && install.imageBytes > 0 &&
                        static_cast<uint64_t>(install.imageBytes) == update.bytes &&
                        readyForVerification(media.get(), update);
                    install.supportProblem = update.phase == "conflict" ?
                        "The original Arch install changed. Both copies have been kept." :
                        install.supportReadyToFinish ? "Finish verification before booting Arch." :
                        "An Arch support update is pending. Continue or cancel it before booting.";
                    if (update.hasRecovery()) {
                        if (install.supportPhase == "published")
                            install.supportProblem = "Finish the update to release temporary recovery space.";
                        else if (update.phase == "rolling_back" || update.phase == "restored")
                            install.supportProblem = "Finish restoring the original installation on this card.";
                        else install.supportProblem = "Continue the interrupted update or restore the original. Keep this card inserted.";
                    }
                    install.problem = install.supportProblem;
                    if (exists && journal.operation == update.operation) install.interruptedOperation.clear();
                } else if (install.managed && inspectedImage && !supportId_.empty() &&
                           install.supportVersion != support_.id) {
                    for (const auto& source : support_.sources) if (supportSourceMetadata(details, source)) {
                        install.supportAvailable = true;
                        install.supportTemporaryBytes = install.imageBytes + 32 * 1024 * 1024;
                        for (const auto& package : support_.packages)
                            install.supportTemporaryBytes += static_cast<int64_t>(package.bytes);
                        install.supportFullCopyBytes = install.supportTemporaryBytes;
                        if (support_.allowSnapshot &&
                            archboot::SupportUpdateStore::snapshotFits(state.get(), install.imageBytes)) {
                            install.supportSnapshot = true;
                            install.supportInternalBytes = install.imageBytes + archboot::snapshot::fileLimit;
                            install.supportTemporaryBytes += static_cast<int64_t>(archboot::snapshot::fileLimit) - install.imageBytes;
                        }
                        if (!archboot::imageSupportMatches(details, kKernelImage, kKernelBuildId))
                            install.problem = "Install the matching support update to boot this Arch installation.";
                        break;
                    }
                }
            }
            result->installs.push_back(std::move(install));
        }
        cached_ = *result;
        return Status::ok();
    }

    Status select(const std::string& uuid, std::string* result) override {
        if (!authorized()) return denied();
        std::lock_guard<std::mutex> guard(lock_);
        if (operation_.running) return failure("Wait for the current SD operation to finish.");
        if (!archboot::validUuid(uuid) || !kernelCompatible()) return failure("The current installation is incompatible.");
        for (const auto& mount : mounts()) if (mount.uuid == uuid) {
            struct stat before{};
            unique_fd image = openImage(mount, &before);
            std::string directory;
            if (!image.ok() || !requestDirectory(mount, &directory)) return failure("The Arch SD installation is unavailable.");
            archboot::ImageDetails details;
            const auto inspected = archboot::inspectBootImageDetails(image.get(), before.st_size, kRootUuid, &details);
            if (!inspected.ok() || !archboot::imageSupportMatches(details, kKernelImage, kKernelBuildId))
                return failure("Arch support could not be verified for this kernel. Check for an Arch support update first.");
            const std::string card = volumeIdentity(mount);
            if (card.empty()) return failure("The SD card identity could not be checked.");
            unique_fd state = privateDirectory("cards", uuid, false);
            if (!state.ok() && errno != ENOENT) return failure("The saved SD setup state is unavailable.");
            if (state.ok()) {
                unique_fd images = writableDirectory(mount.path + "/arch/tb132fu/a01");
                if (!images.ok()) return failure("The Arch image directory is unavailable.");
                archboot::InstallationStore store(images.get(), state.get(), uuid, card, kRootUuid);
                archboot::InstallationJournal journal;
                bool exists = false;
                const auto checked = store.read(&journal, &exists);
                if (!checked.ok() || (exists && archboot::InstallationStore::active(journal)))
                    return failure("Recover the interrupted SD setup before booting Arch.");
                archboot::SupportUpdateStore updates(images.get(), state.get(), uuid, card, kRootUuid);
                archboot::SupportUpdateJournal pending;
                bool updateExists = false;
                const auto updateState = updates.read(&pending, &updateExists);
                if (!updateState.ok() || (updateExists && archboot::SupportUpdateStore::active(pending)))
                    return failure("Finish or cancel the pending Arch support update before booting.");
            }
            unique_fd boot = writableDirectory(directory);
            archboot::SupportRequest pendingRequest;
            bool supportPending = false;
            if (!boot.ok() || !archboot::readSupportRequest(boot.get(), kKernelImage, &pendingRequest, &supportPending).ok() || supportPending)
                return failure("A support update is selected. Finish or cancel it before booting Arch.");
            std::string token;
            if (!nonce(&token)) return failure("Could not create a boot request.");
            auto operation = helper({"arm", directory, kKernelImage, kGeneration, token});
            if (operation.code != 0 || operation.captureError || operation.output != std::string("armed ") + kGeneration + " " + token + "\n") {
                return failure("The boot choice could not be published. A selection may still be pending; open Boot Arch to check it.");
            }
            const auto checked = helper({"inspect", directory, kKernelImage});
            struct stat after{};
            unique_fd current = openImage(mount, &after);
            if (checked.code != 0 || checked.captureError || checked.output != std::string("arch ") + kGeneration + " " + token + "\n" ||
                !current.ok() || before.st_dev != after.st_dev || before.st_ino != after.st_ino || before.st_size != after.st_size) {
                // Only retire our own exact nonce, and only after the helper joined.
                const auto retired = helper({"cancel", directory, kKernelImage, token});
                if (retired.code != 0 || retired.captureError) ALOGE("Selection retirement incomplete; original preparation error retained.");
                return failure("The SD installation changed while preparing Arch. No restart was requested.");
            }
            *result = token;
            return Status::ok();
        }
        return failure("The selected SD card is no longer connected.");
    }

    Status cancel(const std::string& uuid, const std::string& token) override {
        if (!authorized()) return denied();
        std::lock_guard<std::mutex> guard(lock_);
        if (operation_.running) return failure("Wait for the current SD operation to finish.");
        if (!archboot::validUuid(uuid) || !archboot::validNonce(token)) return failure("Invalid boot selection.");
        for (const auto& mount : mounts()) if (mount.uuid == uuid) {
            unique_fd media = openMedia(mount);
            std::string directory;
            if (!media.ok() || !requestDirectory(mount, &directory)) return failure("The SD card is unavailable.");
            const auto operation = helper({"cancel", directory, kKernelImage, token});
            if (!operation.captureError && (operation.code == 3 || (operation.code == 0 &&
                operation.output == std::string("cancelled ") + kGeneration + " " + token + "\n"))) return Status::ok();
            return failure("The saved selection could not be cancelled. It may still be pending.");
        }
        return failure("Reconnect the SD card to cancel its saved boot choice.");
    }
};
}  // namespace

int main() {
    if (geteuid() != 0) return 1;
    android::ProcessState::self()->startThreadPool();
    auto service = android::sp<ArchBoot>::make();
    if (android::defaultServiceManager()->addService(android::String16("purepixel_arch"), service) != android::OK) {
        ALOGE("Could not register Arch service");
        return 1;
    }
    android::IPCThreadState::self()->joinThreadPool();
    return 0;
}
