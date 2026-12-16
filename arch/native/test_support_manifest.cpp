#include "support_manifest.h"

#include <json/json.h>
#include <openssl/evp.h>
#include <openssl/rsa.h>
#include <openssl/x509.h>

#include <cassert>
#include <fstream>
#include <iostream>
#include <iterator>
#include <memory>
#include <sstream>

namespace {
using Key = std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)>;

Key makeKey() {
    std::unique_ptr<EVP_PKEY_CTX, decltype(&EVP_PKEY_CTX_free)> context(
        EVP_PKEY_CTX_new_id(EVP_PKEY_RSA, nullptr), EVP_PKEY_CTX_free);
    assert(context && EVP_PKEY_keygen_init(context.get()) == 1);
    assert(EVP_PKEY_CTX_set_rsa_keygen_bits(context.get(), 2048) == 1);
    EVP_PKEY* key = nullptr;
    assert(EVP_PKEY_keygen(context.get(), &key) == 1);
    return Key(key, EVP_PKEY_free);
}

std::vector<uint8_t> sign(EVP_PKEY* key, const std::string& document, bool support = true) {
    std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> context(
        EVP_MD_CTX_new(), EVP_MD_CTX_free);
    assert(context && EVP_DigestSignInit(context.get(), nullptr, EVP_sha256(), nullptr, key) == 1);
    constexpr char a[] = "PurePixelArchSupportV1";
    constexpr char b[] = "PurePixelArchCatalogV1";
    assert(EVP_DigestSignUpdate(context.get(), support ? a : b, support ? sizeof(a) : sizeof(b)) == 1);
    assert(EVP_DigestSignUpdate(context.get(), document.data(), document.size()) == 1);
    size_t size = 0;
    assert(EVP_DigestSignFinal(context.get(), nullptr, &size) == 1);
    std::vector<uint8_t> signature(size);
    assert(EVP_DigestSignFinal(context.get(), signature.data(), &size) == 1);
    signature.resize(size);
    return signature;
}

std::string encode(const Json::Value& value) {
    Json::StreamWriterBuilder writer;
    writer["indentation"] = "";
    return Json::writeString(writer, value);
}
}  // namespace

int main(int argc, char** argv) {
    assert(argc == 2);
    std::ifstream file(argv[1]);
    assert(file.good());
    const std::string bytes((std::istreambuf_iterator<char>(file)), {});
    Json::CharReaderBuilder reader;
    Json::Value root;
    std::string parseError;
    std::istringstream input(bytes);
    assert(Json::parseFromStream(reader, input, &root, &parseError));
    auto key = makeKey();
    const int length = i2d_PUBKEY(key.get(), nullptr);
    assert(length > 0);
    std::vector<uint8_t> publicKey(static_cast<size_t>(length));
    auto* cursor = publicKey.data();
    assert(i2d_PUBKEY(key.get(), &cursor) == length);
    const auto image = root["target"]["kernel_image_sha256"].asString();
    const auto elf = root["target"]["kernel_elf_build_id"].asString();
    const auto btf = root["target"]["kernel_btf_sha256"].asString();
    const auto uuid = root["root_uuid"].asString();
    archboot::SupportManifest result;
    std::string error;
    auto check = [&](const std::string& document, const std::vector<uint8_t>& proof,
                     uint32_t version = archboot::kSupportReaderVersion) {
        return archboot::verifySupportManifest(document, proof, publicKey,
            image, elf, btf, uuid, version, &result, &error);
    };
    assert(check(bytes, sign(key.get(), bytes)));
    assert(result.packages.size() == 3 && !result.sources.empty() && !result.changes.empty());
    assert(result.sources[0].hasPayloads() && result.kernelImage == image);
    size_t files = 0;
    for (const auto& package : result.packages) files += package.files.size();
    assert(files > 150);  // Exercise the complete actual package inventory.
    unsigned rejected = 0;
    auto reject = [&](const std::string& text, const std::vector<uint8_t>& proof) {
        result.id = "unchanged-before-rejection";
        assert(!check(text, proof));
        assert(result.id == "unchanged-before-rejection" && !error.empty());
        ++rejected;
    };
    auto malformed = [&](const Json::Value& value) {
        const auto text = encode(value);
        reject(text, sign(key.get(), text));
    };
    auto oversized = bytes;
    oversized.resize(archboot::kMaxSupportDocumentBytes + 1, ' ');
    reject(oversized, sign(key.get(), oversized));
    if (root["schema_version"].asUInt() == 1) assert(check(bytes, sign(key.get(), bytes), 3));
    if (root["schema_version"].asUInt() == 1 && root["sources"].size() == archboot::kLegacySupportSources) {
        auto excess = root;
        auto extra = root["sources"][0];
        extra["image_build_id"] = "preview-20991231.1";
        excess["sources"].append(extra);
        const auto tooMany = encode(excess);
        assert(tooMany.size() <= archboot::kMaxSupportDocumentBytes);
        reject(tooMany, sign(key.get(), tooMany));
    }
    reject(bytes + " ", sign(key.get(), bytes));
    auto damaged = sign(key.get(), bytes);
    damaged[0] ^= 1;
    reject(bytes, damaged);
    reject(bytes, sign(key.get(), bytes, false));
    auto wrongKey = makeKey();
    reject(bytes, sign(wrongKey.get(), bytes));
    auto value = root;
    value["target"]["kernel_image_sha256"] = std::string(64, '0');
    malformed(value);
    value = root;
    value["target"]["kernel_btf_sha256"] = std::string(64, '0');
    malformed(value);
    value = root;
    value["target"]["kernel_elf_build_id"] = std::string(40, '0');
    malformed(value);
    value = root;
    value["schema_version"] = true;
    malformed(value);
    value = root;
    value["minimum_app_version"] = archboot::kSupportReaderVersion + 1;
    malformed(value);
    value = root;
    value["workflow"] = "overwrite-current-root";
    malformed(value);
    value = root;
    value["packages"].resize(2);
    malformed(value);
    value = root;
    value["packages"][2]["role"] = "kernel";
    malformed(value);
    value = root;
    value["packages"][0]["bytes"] = 12.0;
    malformed(value);
    value = root;
    value["packages"][0]["filename"] = "../unselected.pkg.tar.zst";
    malformed(value);
    value = root;
    value["packages"][0]["name"] = "unselected-package";
    malformed(value);
    const auto first = root["packages"][0]["files"].getMemberNames().front();
    value = root;
    value["packages"][0]["files"][first]["mode"] = 04755;
    malformed(value);
    value = root;
    value["packages"][2]["files"]["home/user/personal-file"] = root["packages"][0]["files"][first];
    malformed(value);
    value = root;
    value["packages"][2]["links"]["usr/share/purepixel/invalid"] = "/home/user/personal-file";
    malformed(value);
    value = root;
    value["sources"][0]["payloads"].removeMember("kernel");
    malformed(value);
    value = root;
    value["sources"][0]["package_versions"].removeMember("mesa");
    malformed(value);
    value = root;
    value["sources"].append(root["sources"][0]);
    malformed(value);
    value = root;
    value["unexpected"] = 1;
    malformed(value);
    auto compact = root;
    compact["workflow"] = "clone-before-update-v1";
    compact["schema_version"] = 2;
    compact["minimum_app_version"] = 4;
    auto& rows = compact["sources"];
    rows.resize(1);
    for (uint32_t i = 1; i < archboot::kMaxSupportSources; ++i) {
        Json::Value alias;
        alias["image_build_id"] = "preview-test-" + std::to_string(i);
        alias["same_profile_as"] = 0;
        rows.append(alias);
    }
    const auto packed = encode(compact);
    assert(!check(packed, sign(key.get(), packed), 3));
    assert(check(packed, sign(key.get(), packed)));
    assert(result.sources.size() == archboot::kMaxSupportSources);
    assert(result.sources.back().imageBuild == rows[rows.size() - 1]["image_build_id"].asString());
    assert(result.sources.back().payloads == result.sources.front().payloads);
    assert(result.sources.back().moduleKernelImage == result.sources.front().moduleKernelImage);
    assert(!result.allowSnapshot);
    auto fast = compact;
    fast["workflow"] = "snapshot-or-clone-v1";
    fast["schema_version"] = 3;
    fast["minimum_app_version"] = 5;
    fast["sources"][95]["image_build_id"] = "release-20261216.1";
    auto current = encode(fast);
    assert(!check(current, sign(key.get(), current), 4));
    assert(check(current, sign(key.get(), current)) && result.allowSnapshot);
    assert(result.sources[95].imageBuild == "release-20261216.1" &&
           result.sources[95].payloads == result.sources[0].payloads);
    auto wrongWorkflow = fast;
    wrongWorkflow["workflow"] = "clone-before-update-v1";
    malformed(wrongWorkflow);
    wrongWorkflow = fast;
    wrongWorkflow["minimum_app_version"] = 4;
    malformed(wrongWorkflow);
    wrongWorkflow = fast;
    wrongWorkflow["schema_version"] = 2;
    malformed(wrongWorkflow);
    auto boundary = packed;
    assert(boundary.size() <= archboot::kMaxSupportDocumentBytes);
    boundary.resize(archboot::kMaxSupportDocumentBytes, ' ');
    assert(check(boundary, sign(key.get(), boundary)));
    assert(result.sources.size() == archboot::kMaxSupportSources);
    boundary += ' ';
    reject(boundary, sign(key.get(), boundary));
    // The index in the signed row matters. Reject bad references even when
    // the target directory and package versions would otherwise be valid.
    auto bad = compact;
    bad["sources"].append(rows[1]);
    bad["sources"][rows.size()]["image_build_id"] = "preview-one-over-limit";
    malformed(bad);
    bad = compact;
    bad["minimum_app_version"] = 3;
    malformed(bad);
    bad = compact;
    bad["schema_version"] = 1;
    bad["minimum_app_version"] = 3;
    bad["sources"].resize(2);
    malformed(bad);
    for (const Json::Value& idx : std::vector<Json::Value>{
             -1, 1, 2, 300, true, 0.0, "0", Json::Value(), Json::UInt64(1) << 33}) {
        bad = compact;
        bad["sources"][1]["same_profile_as"] = idx;
        malformed(bad);
    }
    bad = compact;
    bad["sources"][2]["same_profile_as"] = 1;
    malformed(bad);
    bad = compact;
    bad["sources"][0] = rows[1];
    malformed(bad);
    bad = compact;
    bad["sources"][1]["package_versions"] = rows[0]["package_versions"];
    malformed(bad);
    bad = compact;
    bad["sources"][1]["image_build_id"] = rows[0]["image_build_id"];
    malformed(bad);
    bad = compact;
    bad["sources"][1]["image_build_id"] = "../unrelated";
    malformed(bad);
    bad = compact;
    bad["sources"][2] = rows[1];
    malformed(bad);
    bad = compact;
    bad["sources"][0]["payloads"]["kernel"].removeMember("links");
    malformed(bad);
    bad = compact;
    bad["sources"][0] = 0;
    malformed(bad);
    const auto encoded = encode(root);
    const auto duplicate = "{\"schema_version\":1," + encoded.substr(1);
    reject(duplicate, sign(key.get(), duplicate));
    reject(encoded + "{}", sign(key.get(), encoded + "{}"));
    assert(check(bytes, sign(key.get(), bytes)) && error.empty());
    std::cout << "Accepted package ownership and " << archboot::kMaxSupportSources
              << " profiles at " << archboot::kMaxSupportDocumentBytes << " bytes; " << rejected
              << " signature, identity, preservation and schema rejection cases passed\n";
}
