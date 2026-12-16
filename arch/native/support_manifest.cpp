#include "support_manifest.h"
#include "signed_document.h"

#include <json/json.h>

#include <algorithm>
#include <filesystem>
#include <memory>
#include <set>

namespace archboot {
namespace {
constexpr char kDomain[] = "PurePixelArchSupportV1";
constexpr uint64_t kMiB = 1024ULL * 1024;
const std::map<std::string, std::string> kPackages = {
    {"kernel", "purepixel-tb132fu-kernel-support"},
    {"mesa", "purepixel-tb132fu-mesa-runtime"},
    {"platform", "purepixel-tb132fu-platform"},
};

bool exact(const Json::Value& object, const std::set<std::string>& keys) {
    if (!object.isObject()) return false;
    const auto names = object.getMemberNames();
    return std::set<std::string>(names.begin(), names.end()) == keys;
}

bool number(const Json::Value& value, uint64_t* out) {
    if (value.type() != Json::uintValue && value.type() != Json::intValue) return false;
    if (value.type() == Json::intValue && value.asInt64() < 0) return false;
    *out = value.asUInt64();
    return true;
}

bool hex(const std::string& text, size_t size) {
    return text.size() == size && std::all_of(text.begin(), text.end(), [](char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
    });
}

bool digest(const Json::Value& value, size_t size = 64) {
    return value.isString() && hex(value.asString(), size);
}

bool slug(const std::string& text, size_t maximum) {
    return !text.empty() && text.size() <= maximum && text != "." && text != ".." &&
        std::all_of(text.begin(), text.end(), [](char c) {
            return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                   (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-' || c == '+';
        });
}

bool path(const std::string& name) {
    if (name.empty() || name.size() > 512 || name.front() == '/' ||
        name.back() == '/' || name.find("//") != std::string::npos) return false;
    const std::filesystem::path parsed(name);
    if (parsed.lexically_normal().generic_string() != name) return false;
    for (const auto& component : parsed) {
        const auto text = component.generic_string();
        if (component == "." || component == ".." || text.size() > 192 ||
            !std::all_of(text.begin(), text.end(), [](char c) {
                return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                       (c >= '0' && c <= '9') || c == '.' || c == '_' ||
                       c == '-' || c == '+' || c == '@';
            })) return false;
    }
    return true;
}

bool ownedPath(const std::string& role, const std::string& name,
               const std::string& release) {
    if (!path(name)) return false;
    if (role == "kernel")
        return name.rfind("usr/lib/modules/" + release + "/", 0) == 0 ||
               name == "usr/lib/tb132fu/oled-brightness-profile.json" ||
               name == "usr/share/purepixel/kernel-contract.json" ||
               name == "usr/share/purepixel/kernel-files.json";
    if (role == "mesa")
        return name.rfind("opt/tb132fu/gpu-", 0) == 0 ||
               name.rfind("usr/share/licenses/purepixel-tb132fu-mesa-runtime/", 0) == 0;
    return role == "platform" &&
           (name.rfind("etc/", 0) == 0 || name.rfind("usr/", 0) == 0) &&
           name.rfind("etc/pacman", 0) != 0 && name != "etc/fstab" &&
           name != "etc/passwd" && name != "etc/group" && name != "etc/shadow" &&
           name != "etc/gshadow" && name != "etc/hostname" && name != "etc/machine-id" &&
           name.rfind("etc/ssh/", 0) != 0 && name.rfind("etc/NetworkManager/system-connections/", 0) != 0 &&
           name != "etc/modprobe.d/tb132fu-native-bluetooth.conf";
}

bool linkTarget(const std::string& name, const std::string& target) {
    if (target.empty() || target.size() > 512 ||
        !std::all_of(target.begin(), target.end(), [](char c) {
            return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                   (c >= '0' && c <= '9') || c == '.' || c == '_' ||
                   c == '-' || c == '+' || c == '@' || c == '/';
        }))
        return false;
    const auto absolute = target.front() == '/' ? std::filesystem::path(target) :
        std::filesystem::path("/") / std::filesystem::path(name).parent_path() / target;
    const auto resolved = absolute.lexically_normal().generic_string();
    return resolved == "/dev/null" || resolved.rfind("/usr/", 0) == 0 ||
           resolved.rfind("/etc/", 0) == 0 || resolved.rfind("/opt/tb132fu/", 0) == 0;
}

bool payload(const std::string& role, const Json::Value& files, const Json::Value& links,
             const std::string& release, std::set<std::string>* names,
             uint64_t* installedBytes, SupportPackage* result) {
    if (!files.isObject() || files.empty() || files.size() > 2048 ||
        !links.isObject() || links.size() > 512) return false;
    for (const auto& name : files.getMemberNames()) {
        const auto& value = files[name];
        SupportFile file;
        uint64_t mode = 0;
        if (!ownedPath(role, name, release) || !names->insert(name).second ||
            !exact(value, {"bytes", "mode", "sha256"}) ||
            !number(value["bytes"], &file.bytes) || file.bytes > 512 * kMiB ||
            *installedBytes > 2048 * kMiB - file.bytes ||
            !number(value["mode"], &mode) ||
            (mode != 0644 && mode != 0755 && mode != 0600 && mode != 0640 &&
             mode != 0440 && mode != 0444) || !digest(value["sha256"])) return false;
        file.mode = static_cast<uint32_t>(mode);
        file.sha256 = value["sha256"].asString();
        *installedBytes += file.bytes;
        result->files.emplace(name, std::move(file));
    }
    for (const auto& name : links.getMemberNames()) {
        const auto& value = links[name];
        if (!ownedPath(role, name, release) || !names->insert(name).second ||
            !value.isString() || !linkTarget(name, value.asString())) return false;
        result->links.emplace(name, value.asString());
    }
    return true;
}
}  // namespace

bool verifySupportManifest(const std::string& document,
                           const std::vector<uint8_t>& signature,
                           const std::vector<uint8_t>& publicKeyDer,
                           const std::string& kernelImage,
                           const std::string& kernelElf,
                           const std::string& kernelBtf,
                           const std::string& rootUuid,
                           uint32_t appVersion,
                           SupportManifest* result, std::string* error) {
    auto fail = [error](const char* message) {
        if (error) *error = message;
        return false;
    };
    if (!result || document.empty() || document.size() > kMaxSupportDocumentBytes ||
        !hex(kernelImage, 64) || !hex(kernelElf, 40) || !hex(kernelBtf, 64))
        return fail("The support update has invalid input identities or size.");
    if (!verifySignedDocument(kDomain, document, signature, publicKeyDer))
        return fail("The support update signature could not be verified.");
    Json::CharReaderBuilder builder;
    Json::CharReaderBuilder::strictMode(&builder.settings_);
    builder["collectComments"] = false;
    builder["stackLimit"] = 32;
    std::unique_ptr<Json::CharReader> reader(builder.newCharReader());
    Json::Value root;
    std::string detail;
    if (!reader->parse(document.data(), document.data() + document.size(), &root, &detail) ||
        !exact(root, {"schema_version", "model", "id", "workflow", "root_uuid", "minimum_app_version",
                      "target", "changes", "sources", "packages"}))
        return fail("The support update format is invalid.");
    uint64_t version = 0, minimum = 0;
    if (!number(root["schema_version"], &version) || (version != 1 && version != 2 && version != 3) ||
        !number(root["minimum_app_version"], &minimum) || minimum > appVersion ||
        minimum < (version == 1 ? 3u : version == 2 ? 4u : 5u) ||
        root["model"] != "TB132FU" || root["workflow"] != (version == 3 ? "snapshot-or-clone-v1" : "clone-before-update-v1") ||
        !root["root_uuid"].isString() || root["root_uuid"].asString() != rootUuid ||
        !root["id"].isString() || root["id"].asString().rfind("support-", 0) != 0 ||
        !slug(root["id"].asString(), 104))
        return fail("This support update requires a different device, app or workflow.");
    const auto& target = root["target"];
    if (!exact(target, {"kernel_image_sha256", "kernel_elf_build_id", "kernel_btf_sha256", "kernel_release"}) ||
        !digest(target["kernel_image_sha256"]) || !digest(target["kernel_elf_build_id"], 40) ||
        !digest(target["kernel_btf_sha256"]) || !target["kernel_release"].isString() ||
        !slug(target["kernel_release"].asString(), 96) ||
        target["kernel_release"].asString().rfind("6.12.", 0) != 0 ||
        target["kernel_image_sha256"].asString() != kernelImage ||
        target["kernel_elf_build_id"].asString() != kernelElf ||
        target["kernel_btf_sha256"].asString() != kernelBtf)
        return fail("This support update requires a different Pure Pixel kernel.");
    SupportManifest candidate;
    candidate.allowSnapshot = version == 3;
    candidate.id = root["id"].asString();
    candidate.kernelImage = kernelImage;
    candidate.kernelElf = kernelElf;
    candidate.kernelBtf = kernelBtf;
    candidate.kernelRelease = target["kernel_release"].asString();
    candidate.rootUuid = rootUuid;
    if (!root["changes"].isArray() || root["changes"].empty() || root["changes"].size() > 16)
        return fail("The support update has no bounded change description.");
    for (const auto& entry : root["changes"]) {
        if (!entry.isString() || entry.asString().empty() || entry.asString().size() > 240 ||
            entry.asString().find('\0') != std::string::npos)
            return fail("The support update change description is invalid.");
        candidate.changes.push_back(entry.asString());
    }
    const auto maxSources = version == 1 ? kLegacySupportSources : kMaxSupportSources;
    if (!root["sources"].isArray() || root["sources"].empty() || root["sources"].size() > maxSources)
        return fail("The support update has no supported installed version.");
    std::set<std::string> sourceIds;
    auto appendSource = [&](SupportSource source) {
        std::string id = source.imageBuild + ":" + source.releaseKernelImage + ":" +
            source.moduleKernelImage + ":" + source.kernelElf + ":" + source.kernelBtf + ":" +
            source.kernelRelease;
        for (const auto& package : *source.payloads) id += ":" + package.version;
        if (!sourceIds.insert(id).second) return false;
        candidate.sources.push_back(std::move(source));
        return true;
    };
    for (const auto& entry : root["sources"]) {
        if (!entry.isObject() || !entry["image_build_id"].isString() ||
            !slug(entry["image_build_id"].asString(), 104) ||
            (entry["image_build_id"].asString().rfind("preview-", 0) != 0 &&
             entry["image_build_id"].asString().rfind("release-", 0) != 0))
            return fail("A supported image family is invalid.");
        if (version >= 2 && entry.isMember("same_profile_as")) {
            // One backward reference to a fully validated profile in this
            // signed document. The original row index stays in the journal.
            uint64_t ref = 0;
            if (!exact(entry, {"image_build_id", "same_profile_as"}) ||
                !number(entry["same_profile_as"], &ref) || ref >= candidate.sources.size() ||
                root["sources"][static_cast<Json::ArrayIndex>(ref)].isMember("same_profile_as"))
                return fail("An installed support profile reference is invalid.");
            auto source = candidate.sources[static_cast<size_t>(ref)];
            source.imageBuild = entry["image_build_id"].asString();
            if (!appendSource(std::move(source))) return fail("A supported version is repeated.");
            continue;
        }
        if (!exact(entry, {"image_build_id", "release_kernel_image_sha256", "module_kernel_image_sha256",
                           "kernel_elf_build_id", "kernel_btf_sha256", "module_kernel_release",
                           "package_versions", "payloads"}) ||
            !digest(entry["release_kernel_image_sha256"]) || !digest(entry["module_kernel_image_sha256"]) ||
            !digest(entry["kernel_elf_build_id"], 40) || !digest(entry["kernel_btf_sha256"]) ||
            !entry["module_kernel_release"].isString() ||
            !slug(entry["module_kernel_release"].asString(), 96) ||
            entry["module_kernel_release"].asString().rfind("6.12.", 0) != 0 ||
            !exact(entry["package_versions"], {"kernel", "mesa", "platform"}) ||
            !exact(entry["payloads"], {"kernel", "mesa", "platform"}))
            return fail("A supported installed version is invalid.");
        SupportSource source;
        source.imageBuild = entry["image_build_id"].asString();
        source.releaseKernelImage = entry["release_kernel_image_sha256"].asString();
        source.moduleKernelImage = entry["module_kernel_image_sha256"].asString();
        source.kernelElf = entry["kernel_elf_build_id"].asString();
        source.kernelBtf = entry["kernel_btf_sha256"].asString();
        source.kernelRelease = entry["module_kernel_release"].asString();
        std::vector<SupportPackage> packages;
        packages.reserve(kPackages.size());
        std::set<std::string> sourceNames;
        uint64_t sourceBytes = 0;
        for (const auto& [role, name] : kPackages) {
            const auto& value = entry["package_versions"][role];
            if (!value.isString() || !slug(value.asString(), 96))
                return fail("An installed support package version is invalid.");
            const auto& owned = entry["payloads"][role];
            SupportPackage description;
            description.role = role;
            description.name = name;
            description.version = value.asString();
            if (!exact(owned, {"files", "links"}) ||
                !payload(role, owned["files"], owned["links"], source.kernelRelease,
                         &sourceNames, &sourceBytes, &description))
                return fail("An installed support ownership record is invalid.");
            packages.push_back(std::move(description));
        }
        source.payloads = std::make_shared<const std::vector<SupportPackage>>(std::move(packages));
        if (!appendSource(std::move(source))) return fail("A supported version is repeated.");
    }
    if (!root["packages"].isArray() || root["packages"].size() != 3)
        return fail("A complete kernel, graphics and platform support set is required.");
    std::set<std::string> roles, ownedNames;
    uint64_t total = 0, installedBytes = 0;
    for (const auto& entry : root["packages"]) {
        if (!exact(entry, {"role", "name", "version", "filename", "bytes", "sha256", "files", "links"}) ||
            !entry["role"].isString() || !entry["name"].isString() || !entry["version"].isString() ||
            !entry["filename"].isString() || !digest(entry["sha256"]))
            return fail("A support package description is invalid.");
        SupportPackage package;
        package.role = entry["role"].asString();
        package.name = entry["name"].asString();
        package.version = entry["version"].asString();
        package.filename = entry["filename"].asString();
        package.sha256 = entry["sha256"].asString();
        const auto selected = kPackages.find(package.role);
        if (selected == kPackages.end() || selected->second != package.name ||
            !roles.insert(package.role).second || !slug(package.version, 96) ||
            package.filename != package.name + "-" + package.version + "-aarch64.pkg.tar.zst" ||
            !number(entry["bytes"], &package.bytes) || !package.bytes || package.bytes > 512 * kMiB ||
            total > 512 * kMiB - package.bytes)
            return fail("The support package identity or download size is invalid.");
        total += package.bytes;
        if (!payload(package.role, entry["files"], entry["links"], candidate.kernelRelease,
                     &ownedNames, &installedBytes, &package))
            return fail("The target support ownership record is invalid.");
        candidate.packages.push_back(std::move(package));
    }
    *result = std::move(candidate);
    if (error) error->clear();
    return true;
}
}  // namespace archboot
