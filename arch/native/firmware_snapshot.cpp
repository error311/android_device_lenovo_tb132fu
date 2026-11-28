#include "firmware_snapshot.h"

#include <json/json.h>
#include <algorithm>
#include <cerrno>
#include <fcntl.h>
#include <memory>
#include <set>
#include <sys/stat.h>
#include <sys/vfs.h>

namespace archboot {
namespace {
bool filename(const std::string& name) {
    return !name.empty() && name.size() <= 128 && name != "." && name != ".." &&
        std::all_of(name.begin(), name.end(), [](char c) {
            return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                   (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-';
        });
}

bool unsignedInteger(const Json::Value& value, uint64_t* out) {
    if (value.type() != Json::uintValue && value.type() != Json::intValue) return false;
    if (value.type() == Json::intValue && value.asInt64() < 0) return false;
    *out = value.asUInt64();
    return true;
}

bool same(const struct stat& a, const struct stat& b) {
    return a.st_dev == b.st_dev && a.st_ino == b.st_ino && a.st_size == b.st_size &&
        a.st_uid == b.st_uid && a.st_gid == b.st_gid && a.st_mode == b.st_mode &&
        a.st_mtim.tv_sec == b.st_mtim.tv_sec && a.st_mtim.tv_nsec == b.st_mtim.tv_nsec &&
        a.st_ctim.tv_sec == b.st_ctim.tv_sec && a.st_ctim.tv_nsec == b.st_ctim.tv_nsec;
}
}  // namespace

bool parseFirmwareRules(const std::string& document, std::vector<FirmwareCohort>* cohorts,
                        std::string* error) {
    auto fail = [error] { *error = "The ROM's Arch firmware configuration is invalid."; return false; };
    if (document.empty() || document.size() > 128 * 1024) return fail();
    Json::CharReaderBuilder builder;
    Json::CharReaderBuilder::strictMode(&builder.settings_);
    builder["collectComments"] = false;
    builder["stackLimit"] = 32;
    std::unique_ptr<Json::CharReader> reader(builder.newCharReader());
    Json::Value root;
    std::string detail;
    if (!reader->parse(document.data(), document.data() + document.size(), &root, &detail) ||
        !root.isObject() || root["schema_version"] != 1 || root["model"] != "TB132FU" ||
        root["firmware_source_directory"] != "/vendor/firmware") return fail();
    uint64_t maximum = 0;
    if (!unsignedInteger(root["firmware_max_file_bytes"], &maximum) || !maximum || maximum > 16 * 1024 * 1024 ||
        !root["firmware_basenames"].isArray() || root["firmware_basenames"].empty() ||
        root["firmware_basenames"].size() > 64) return fail();
    std::set<std::string> names;
    for (const auto& value : root["firmware_basenames"]) {
        if (!value.isString() || !filename(value.asString()) || !names.insert(value.asString()).second) return fail();
    }
    const auto& list = root["firmware_cohorts"];
    if (!list.isArray() || list.empty() || list.size() > 16) return fail();
    std::set<std::string> ids;
    std::vector<FirmwareCohort> candidate;
    for (const auto& entry : list) {
        if (!entry.isObject() || !entry["id"].isString() || !filename(entry["id"].asString()) ||
            !ids.insert(entry["id"].asString()).second || !entry["files"].isObject()) return fail();
        const auto members = entry["files"].getMemberNames();
        if (std::set<std::string>(members.begin(), members.end()) != names) return fail();
        FirmwareCohort cohort;
        cohort.id = entry["id"].asString();
        for (const auto& name : names) {
            const auto& rule = entry["files"][name];
            FirmwareRule file;
            file.basename = name;
            if (!rule.isObject() || !unsignedInteger(rule["bytes"], &file.bytes) || !file.bytes ||
                file.bytes > maximum || !rule["sha256"].isString()) return fail();
            file.sha256 = rule["sha256"].asString();
            if (file.sha256.size() != 64 || !std::all_of(file.sha256.begin(), file.sha256.end(), [](char c) {
                return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
            })) return fail();
            cohort.files.push_back(std::move(file));
        }
        candidate.push_back(std::move(cohort));
    }
    *cohorts = std::move(candidate);
    error->clear();
    return true;
}

bool readFirmwareSnapshot(int directory, const std::vector<FirmwareCohort>& cohorts,
                          FirmwareSnapshot* result, ImageResult* error,
                          uid_t expectedUid, gid_t expectedGid) {
    constexpr long tmpfs = 0x01021994;
    struct stat parent{}, after{};
    struct statfs filesystem{};
    if (fstat(directory, &parent) || fstatfs(directory, &filesystem)) {
        error->add("snapshot-directory", errno); return false;
    }
    if (!S_ISDIR(parent.st_mode) || parent.st_uid != expectedUid || parent.st_gid != expectedGid ||
        (parent.st_mode & 07777) != 0700 || filesystem.f_type != tmpfs || cohorts.empty() ||
        cohorts[0].files.empty() || cohorts[0].files.size() > 64) {
        error->add("snapshot-admission", EACCES); return false;
    }
    FirmwareSnapshot candidate;
    std::vector<struct stat> identities;
    for (const auto& rule : cohorts[0].files) {
        if (!filename(rule.basename)) { error->add("snapshot-name", EINVAL); return false; }
        android::base::unique_fd file(openat(directory, rule.basename.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC));
        if (!file.ok()) { error->add("snapshot-open", errno); return false; }
        struct stat metadata{};
        if (fstat(file.get(), &metadata)) { error->add("snapshot-stat", errno); return false; }
        if (!S_ISREG(metadata.st_mode) || metadata.st_nlink != 1 || metadata.st_dev != parent.st_dev ||
            metadata.st_uid != expectedUid || metadata.st_gid != expectedGid ||
            (metadata.st_mode & 07777) != 0600 || metadata.st_size <= 0 || metadata.st_size > 16 * 1024 * 1024) {
            error->add("snapshot-file", EACCES); return false;
        }
        FirmwareInput input{rule.basename, file.get(), static_cast<uint64_t>(metadata.st_size), {}};
        if (!hashRegularFile(file.get(), input.bytes, &input.sha256, error, "snapshot-hash")) return false;
        identities.push_back(metadata);
        candidate.files.push_back(std::move(input));
        candidate.descriptors.push_back(std::move(file));
    }
    for (const auto& cohort : cohorts) {
        if (cohort.files.size() != candidate.files.size()) continue;
        bool match = true;
        for (size_t i = 0; i < cohort.files.size(); ++i) {
            const auto& actual = candidate.files[i];
            const auto& expected = cohort.files[i];
            match &= actual.basename == expected.basename && actual.bytes == expected.bytes && actual.sha256 == expected.sha256;
        }
        if (match) { candidate.cohort = cohort.id; break; }
    }
    if (candidate.cohort.empty()) { error->add("snapshot-cohort", EPROTO); return false; }
    for (size_t i = 0; i < candidate.descriptors.size(); ++i) {
        struct stat metadata{};
        if (fstat(candidate.descriptors[i].get(), &metadata)) { error->add("snapshot-recheck", errno); return false; }
        if (!same(metadata, identities[i])) { error->add("snapshot-changed", ESTALE); return false; }
    }
    if (fstat(directory, &after)) { error->add("snapshot-dir-recheck", errno); return false; }
    if (!same(parent, after)) { error->add("snapshot-dir-changed", ESTALE); return false; }
    *result = std::move(candidate);
    return true;
}
}  // namespace archboot
