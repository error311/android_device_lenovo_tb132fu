#include "catalog.h"
#include "signed_document.h"

#include <json/json.h>
#include <openssl/evp.h>
#include <openssl/x509.h>

#include <algorithm>
#include <memory>
#include <set>
#include <utility>

namespace archboot {
namespace {
constexpr char kDomain[] = "PurePixelArchCatalogV1";
constexpr uint64_t kGiB = 1024ULL * 1024 * 1024;
constexpr char kReleasePrefix[] =
    "https://sourceforge.net/projects/purepixel17-tb132fu/files/arch/releases/";
constexpr char kDownloadPrefix[] =
    "https://sourceforge.net/projects/purepixel17-tb132fu/files/arch/preview/";

bool exactKeys(const Json::Value& object, const std::set<std::string>& expected) {
    if (!object.isObject()) return false;
    const auto names = object.getMemberNames();
    return std::set<std::string>(names.begin(), names.end()) == expected;
}

bool unsignedInteger(const Json::Value& value, uint64_t* result) {
    if (value.type() != Json::uintValue && value.type() != Json::intValue) return false;
    if (value.type() == Json::intValue && value.asInt64() < 0) return false;
    *result = value.asUInt64();
    return true;
}

bool digest(const Json::Value& value) {
    if (!value.isString()) return false;
    const auto text = value.asString();
    return text.size() == 64 && std::all_of(text.begin(), text.end(), [](char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
    });
}

bool buildId(const Json::Value& value) {
    if (!value.isString()) return false;
    const auto text = value.asString();
    if (text.size() < 9 || text.size() > 104 ||
        (text.rfind("preview-", 0) != 0 && text.rfind("release-", 0) != 0)) return false;
    if (!((text[8] >= 'a' && text[8] <= 'z') || (text[8] >= '0' && text[8] <= '9'))) return false;
    return std::all_of(text.begin() + 8, text.end(), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
               c == '.' || c == '_' || c == '-';
    });
}

bool authentic(const std::string& document, const std::vector<uint8_t>& signature,
               const std::vector<uint8_t>& publicKeyDer) {
    return verifySignedDocument(kDomain, document, signature, publicKeyDer);
}
}  // namespace

bool verifyCatalog(const std::string& document, const std::vector<uint8_t>& signature,
                   const std::vector<uint8_t>& publicKeyDer,
                   const std::string& kernelImage, const std::string& rootUuid,
                   uint32_t appVersion, ReleaseCatalog* result, std::string* error) {
    auto fail = [error](const char* message) {
        if (error) *error = message;
        return false;
    };
    if (!result || document.empty() || document.size() > 128 * 1024)
        return fail("The Arch catalog has an invalid size.");
    if (!authentic(document, signature, publicKeyDer))
        return fail("The Arch catalog signature could not be verified.");
    Json::CharReaderBuilder builder;
    Json::CharReaderBuilder::strictMode(&builder.settings_);
    builder["collectComments"] = false;
    builder["stackLimit"] = 32;
    std::unique_ptr<Json::CharReader> reader(builder.newCharReader());
    Json::Value root;
    std::string details;
    if (!reader->parse(document.data(), document.data() + document.size(), &root, &details) ||
        !exactKeys(root, {"schema_version", "model", "kernel_image_sha256", "root_uuid", "latest", "images"}))
        return fail("The Arch catalog format is invalid.");
    uint64_t version = 0;
    if (!unsignedInteger(root["schema_version"], &version) || version != 1 ||
        !root["model"].isString() || root["model"].asString() != "TB132FU" ||
        !digest(root["kernel_image_sha256"]) || !root["root_uuid"].isString() ||
        root["kernel_image_sha256"].asString() != kernelImage || root["root_uuid"].asString() != rootUuid)
        return fail("This Arch catalog requires a different Pure Pixel kernel.");
    if (!buildId(root["latest"]) || !root["images"].isArray() ||
        root["images"].empty() || root["images"].size() > 32)
        return fail("The Arch catalog has no valid release list.");
    ReleaseCatalog candidate;
    candidate.latest = root["latest"].asString();
    std::set<std::string> seen;
    for (const auto& entry : root["images"]) {
        if (!exactKeys(entry, {"build_id", "filename", "compressed_bytes", "compressed_sha256",
                              "image_bytes", "image_sha256", "image_profile", "minimum_app_version"}) ||
            !buildId(entry["build_id"]) || !entry["filename"].isString() ||
            !entry["image_profile"].isString() || entry["image_profile"].asString() != "clean-first-user-gnome" ||
            !digest(entry["compressed_sha256"]) || !digest(entry["image_sha256"]))
            return fail("The Arch catalog contains an invalid image entry.");
        ReleaseImage image;
        image.buildId = entry["build_id"].asString();
        image.filename = entry["filename"].asString();
        uint64_t minimumVersion = 0;
        if (image.filename != "ArchLinuxARM-TB132FU-" + image.buildId + ".ext4.zst" ||
            !seen.insert(image.buildId).second ||
            !unsignedInteger(entry["compressed_bytes"], &image.compressedBytes) ||
            !unsignedInteger(entry["image_bytes"], &image.imageBytes) ||
            !unsignedInteger(entry["minimum_app_version"], &minimumVersion) ||
            minimumVersion == 0 || minimumVersion > appVersion ||
            image.imageBytes < 8 * kGiB || image.imageBytes > 256 * kGiB || image.imageBytes % 4096 ||
            image.compressedBytes == 0 || image.compressedBytes > image.imageBytes)
            return fail("The Arch image size, filename or app requirement is invalid.");
        image.downloadUrl = std::string(image.buildId.rfind("release-", 0) == 0 ?
                                        kReleasePrefix : kDownloadPrefix) + image.filename + "/download";
        image.compressedSha256 = entry["compressed_sha256"].asString();
        image.imageSha256 = entry["image_sha256"].asString();
        candidate.images.push_back(std::move(image));
    }
    if (!seen.count(candidate.latest)) return fail("The catalog's latest release is missing.");
    *result = std::move(candidate);
    if (error) error->clear();
    return true;
}
}  // namespace archboot
