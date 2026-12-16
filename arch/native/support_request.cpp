#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "support_request.h"

#include <android-base/unique_fd.h>
#include <json/json.h>

#include <algorithm>
#include <cerrno>
#include <fcntl.h>
#include <memory>
#include <set>
#include <sys/stat.h>
#include <unistd.h>

namespace archboot {
namespace {
using android::base::unique_fd;
constexpr char kRequest[] = "support-request.json";
constexpr size_t kMaximum = 4096;

bool hex(const std::string& text, size_t bytes) {
    return text.size() == bytes && std::all_of(text.begin(), text.end(), [](char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
    });
}

bool volume(const std::string& text) {
    if (text.size() != 9 || text[4] != '-') return false;
    for (size_t i = 0; i < text.size(); ++i) {
        if (i == 4) continue;
        if (!((text[i] >= '0' && text[i] <= '9') || (text[i] >= 'A' && text[i] <= 'F')))
            return false;
    }
    return true;
}

bool valid(const SupportRequest& r) {
    return (r.schemaVersion == 1 || r.schemaVersion == kSupportRequestVerifyBeforeMaintenanceWrites ||
            r.schemaVersion == kSupportRequestPrepareSnapshot) &&
           hex(r.kernelImage, 64) && hex(r.manifestSha256, 64) && hex(r.originalSha256, 64) &&
           volume(r.volume) && hex(r.card, 32) && hex(r.installedId, 32) && hex(r.operation, 32) &&
           !r.generation.empty() && r.generation.size() <= 32 &&
           ((r.generation.front() >= 'a' && r.generation.front() <= 'z') ||
            (r.generation.front() >= '0' && r.generation.front() <= '9')) &&
           std::all_of(r.generation.begin(), r.generation.end(), [](char c) {
               return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_';
           });
}

std::string encode(const SupportRequest& r) {
    Json::Value v;
    v["schema_version"] = r.schemaVersion;
    v["kind"] = "support-update";
    v["kernel_image_sha256"] = r.kernelImage;
    v["manifest_sha256"] = r.manifestSha256;
    v[r.schemaVersion == kSupportRequestPrepareSnapshot ?
      "source_anchor_sha256" : "original_sha256"] = r.originalSha256;
    v["volume_uuid"] = r.volume;
    v["card_id"] = r.card;
    v["installed_id"] = r.installedId;
    v["operation"] = r.operation;
    v["generation"] = r.generation;
    Json::StreamWriterBuilder writer;
    writer["indentation"] = "";
    return Json::writeString(writer, v) + '\n';
}

bool decode(const std::string& bytes, SupportRequest* output) {
    Json::CharReaderBuilder builder;
    Json::CharReaderBuilder::strictMode(&builder.settings_);
    builder["collectComments"] = false;
    builder["stackLimit"] = 8;
    std::unique_ptr<Json::CharReader> reader(builder.newCharReader());
    Json::Value v;
    std::string error;
    if (!reader->parse(bytes.data(), bytes.data() + bytes.size(), &v, &error) || !v.isObject())
        return false;
    const auto names = v.getMemberNames();
    const char* binding = v["schema_version"].isUInt() &&
        v["schema_version"].asUInt() == kSupportRequestPrepareSnapshot ?
        "source_anchor_sha256" : "original_sha256";
    const std::set<std::string> expected = {"schema_version", "kind", "kernel_image_sha256",
        "manifest_sha256", binding, "volume_uuid", "card_id", "installed_id",
        "operation", "generation"};
    const auto& schema = v["schema_version"];
    if (std::set<std::string>(names.begin(), names.end()) != expected ||
        (schema.type() != Json::intValue && schema.type() != Json::uintValue) || !schema.isUInt() ||
        v["kind"] != "support-update") return false;
    for (const auto& key : expected)
        if (key != "schema_version" && !v[key].isString()) return false;
    SupportRequest r{v["kernel_image_sha256"].asString(), v["manifest_sha256"].asString(),
        v[binding].asString(), v["volume_uuid"].asString(), v["card_id"].asString(),
        v["installed_id"].asString(), v["operation"].asString(), v["generation"].asString(),
        schema.asUInt()};
    if (!valid(r)) return false;
    *output = std::move(r);
    return true;
}

bool same(const struct stat& a, const struct stat& b) {
    return a.st_dev == b.st_dev && a.st_ino == b.st_ino && a.st_size == b.st_size &&
           a.st_mode == b.st_mode && a.st_nlink == 1 && b.st_nlink == 1 &&
           a.st_mtim.tv_sec == b.st_mtim.tv_sec && a.st_mtim.tv_nsec == b.st_mtim.tv_nsec &&
           a.st_ctim.tv_sec == b.st_ctim.tv_sec && a.st_ctim.tv_nsec == b.st_ctim.tv_nsec;
}

bool closeChecked(unique_fd* fd, ImageResult* result) {
    if (!fd->ok()) return true;
    if (close(fd->release())) { result->add("support-request-close", errno); return false; }
    return true;
}

ImageResult readNamed(int directory, const std::string& name, SupportRequest* output,
                      bool* exists, struct stat* identity, std::string* raw) {
    ImageResult result;
    *exists = false;
    unique_fd file(openat(directory, name.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC));
    if (!file.ok()) {
        if (errno != ENOENT) result.add("support-request-open", errno);
        return result;
    }
    *exists = true;
    struct stat before{}, after{};
    if (fstat(file.get(), &before)) result.add("support-request-stat", errno);
    else if (!S_ISREG(before.st_mode) || before.st_nlink != 1 || before.st_size <= 0 ||
             static_cast<uint64_t>(before.st_size) > kMaximum)
        result.add("support-request-identity", EINVAL);
    std::string bytes;
    if (result.ok()) {
        bytes.resize(static_cast<size_t>(before.st_size));
        size_t offset = 0;
        while (offset < bytes.size()) {
            const auto n = read(file.get(), bytes.data() + offset, bytes.size() - offset);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) { result.add("support-request-read", n < 0 ? errno : EIO); break; }
            offset += static_cast<size_t>(n);
        }
        if (fstat(file.get(), &after)) result.add("support-request-recheck", errno);
        else if (!same(before, after)) result.add("support-request-changed", ESTALE);
    }
    closeChecked(&file, &result);
    if (!result.ok()) return result;
    SupportRequest parsed;
    if (!decode(bytes, &parsed)) { result.add("support-request-format", EBADMSG); return result; }
    *output = std::move(parsed);
    if (identity) *identity = before;
    if (raw) *raw = std::move(bytes);
    return result;
}

bool absent(int directory, const std::string& name, ImageResult* errors) {
    struct stat metadata{};
    if (!fstatat(directory, name.c_str(), &metadata, AT_SYMLINK_NOFOLLOW)) {
        errors->add("support-request-already-present", EEXIST); return false;
    }
    if (errno != ENOENT) { errors->add("support-request-observe", errno); return false; }
    return true;
}
}  // namespace

std::string supportRequestDocument(const SupportRequest& request) {
    return valid(request) ? encode(request) : std::string{};
}

ImageResult readSupportRequest(int directory, const std::string& kernelImage,
                               SupportRequest* request, bool* exists) {
    SupportRequest parsed;
    auto result = readNamed(directory, kRequest, &parsed, exists, nullptr, nullptr);
    if (!result.ok() || !*exists) return result;
    if (parsed.kernelImage != kernelImage) {
        result.add("support-request-kernel", ESTALE); return result;
    }
    *request = std::move(parsed);
    return result;
}

ImageResult armSupportRequest(int directory, const SupportRequest& request) {
    ImageResult result;
    if (!valid(request)) { result.add("support-request-arguments", EINVAL); return result; }
    if (!absent(directory, "request", &result) || !absent(directory, kRequest, &result) ||
        !absent(directory, "support-consumed-" + request.operation, &result) ||
        !absent(directory, "support-cancelled-" + request.operation, &result)) return result;
    const std::string temporary = "support-pending-" + request.operation;
    unique_fd file(openat(directory, temporary.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600));
    if (!file.ok()) { result.add("support-request-create", errno); return result; }
    const auto bytes = encode(request);
    size_t offset = 0;
    while (offset < bytes.size()) {
        const auto n = write(file.get(), bytes.data() + offset, bytes.size() - offset);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) { result.add("support-request-write", n < 0 ? errno : EIO); break; }
        offset += static_cast<size_t>(n);
    }
    if (result.ok() && fsync(file.get())) result.add("support-request-file-sync", errno);
    closeChecked(&file, &result);
    if (!result.ok()) return result;
    if (renameat2(directory, temporary.c_str(), directory, kRequest, RENAME_NOREPLACE))
        result.add("support-request-publish", errno);
    else if (fsync(directory)) result.add("support-request-directory-sync", errno);
    return result;
}

ImageResult retireSupportRequest(int directory, const std::string& kernelImage,
                                 const std::string& operation, bool consumed,
                                 SupportRequest* request) {
    ImageResult result;
    if (!hex(operation, 32)) { result.add("support-request-operation", EINVAL); return result; }
    SupportRequest parsed;
    bool exists = false;
    struct stat before{}, named{};
    std::string bytes;
    result = readNamed(directory, kRequest, &parsed, &exists, &before, &bytes);
    if (!result.ok()) return result;
    if (!exists || parsed.kernelImage != kernelImage || parsed.operation != operation) {
        result.add("support-request-selection", ESTALE); return result;
    }
    if (fstatat(directory, kRequest, &named, AT_SYMLINK_NOFOLLOW)) {
        result.add("support-request-name-recheck", errno); return result;
    }
    if (!same(before, named)) { result.add("support-request-name-changed", ESTALE); return result; }
    const std::string retired = std::string(consumed ? "support-consumed-" : "support-cancelled-") + operation;
    if (renameat2(directory, kRequest, directory, retired.c_str(), RENAME_NOREPLACE)) {
        result.add("support-request-retire", errno); return result;
    }
    if (fsync(directory)) { result.add("support-request-retired-sync", errno); return result; }
    SupportRequest check;
    struct stat after{};
    std::string moved;
    result = readNamed(directory, retired, &check, &exists, &after, &moved);
    // Rename changes ctime. Its identity and exact bytes must still be retained.
    if (result.ok() && (!exists || before.st_dev != after.st_dev || before.st_ino != after.st_ino ||
        before.st_size != after.st_size || before.st_mode != after.st_mode || after.st_nlink != 1 ||
        bytes != moved)) result.add("support-request-retired-readback", ESTALE);
    if (result.ok()) *request = std::move(check);
    return result;
}
}  // namespace archboot
