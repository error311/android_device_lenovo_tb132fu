#include "catalog.h"

#include <json/json.h>
#include <openssl/evp.h>
#include <openssl/rsa.h>
#include <openssl/x509.h>

#include <cassert>
#include <iostream>
#include <fstream>
#include <memory>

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

std::vector<uint8_t> sign(EVP_PKEY* key, const std::string& document, bool domain = true) {
    std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> context(EVP_MD_CTX_new(), EVP_MD_CTX_free);
    assert(context && EVP_DigestSignInit(context.get(), nullptr, EVP_sha256(), nullptr, key) == 1);
    constexpr char prefix[] = "PurePixelArchCatalogV1";
    if (domain) assert(EVP_DigestSignUpdate(context.get(), prefix, sizeof(prefix)) == 1);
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
    if (argc == 7 && std::string(argv[1]) == "--verify") {
        auto read = [](const char* path, size_t limit) {
            std::ifstream file(path, std::ios::binary | std::ios::ate);
            assert(file.good());
            const auto size = file.tellg();
            assert(size > 0 && static_cast<uint64_t>(size) <= limit);
            std::vector<uint8_t> bytes(static_cast<size_t>(size));
            file.seekg(0);
            file.read(reinterpret_cast<char*>(bytes.data()), size);
            assert(file.good());
            return bytes;
        };
        const auto document = read(argv[2], 128 * 1024);
        const auto signature = read(argv[3], 16384);
        const auto publicKey = read(argv[4], 16384);
        archboot::ReleaseCatalog result;
        std::string error;
        const bool valid = archboot::verifyCatalog(std::string(document.begin(), document.end()),
            signature, publicKey, argv[5], argv[6], 2, &result, &error);
        if (!valid) { std::cerr << error << '\n'; return 1; }
        std::cout << "Verified catalog for " << result.latest << '\n';
        return 0;
    }
    assert(argc == 1);
    auto key = makeKey();
    const int length = i2d_PUBKEY(key.get(), nullptr);
    assert(length > 0);
    std::vector<uint8_t> publicKey(static_cast<size_t>(length));
    unsigned char* destination = publicKey.data();
    assert(i2d_PUBKEY(key.get(), &destination) == length);
    const std::string kernel(64, 'a');
    const std::string uuid = "55096d50-3186-4710-93e2-cbf86146526f";
    Json::Value root;
    root["schema_version"] = 1;
    root["model"] = "TB132FU";
    root["kernel_image_sha256"] = kernel;
    root["root_uuid"] = uuid;
    root["latest"] = "preview-test1";
    Json::Value image;
    image["build_id"] = "preview-test1";
    image["filename"] = "ArchLinuxARM-TB132FU-preview-test1.ext4.zst";
    image["compressed_bytes"] = Json::UInt64(2ULL * 1024 * 1024 * 1024);
    image["compressed_sha256"] = std::string(64, 'b');
    image["image_bytes"] = Json::UInt64(16ULL * 1024 * 1024 * 1024);
    image["image_sha256"] = std::string(64, 'c');
    image["image_profile"] = "clean-first-user-gnome";
    image["minimum_app_version"] = 2;
    root["images"].append(image);
    archboot::ReleaseCatalog result;
    std::string error;
    const std::string document = encode(root);
    const auto signature = sign(key.get(), document);
    assert(archboot::verifyCatalog(document, signature, publicKey, kernel, uuid, 2, &result, &error));
    assert(error.empty() && result.images.size() == 1 && result.latest == "preview-test1");
    assert(result.images[0].imageBytes == 17179869184ULL);
    assert(result.images[0].downloadUrl ==
        "https://sourceforge.net/projects/purepixel17-tb132fu/files/arch/preview/"
        "ArchLinuxARM-TB132FU-preview-test1.ext4.zst/download");

    auto next = root;
    next["latest"] = "release-20261216.1";
    auto release = image;
    release["build_id"] = next["latest"];
    release["filename"] = "ArchLinuxARM-TB132FU-release-20261216.1.ext4.zst";
    release["minimum_app_version"] = 5;
    next["images"].append(release);
    const auto stable = encode(next);
    const auto stableSig = sign(key.get(), stable);
    assert(!archboot::verifyCatalog(stable, stableSig, publicKey, kernel, uuid, 3, &result, &error));
    assert(archboot::verifyCatalog(stable, stableSig, publicKey, kernel, uuid, 5, &result, &error));
    assert(result.latest == "release-20261216.1" && result.images.size() == 2);
    assert(result.images.front().downloadUrl.find("/arch/preview/") != std::string::npos);
    assert(result.images.back().downloadUrl ==
        "https://sourceforge.net/projects/purepixel17-tb132fu/files/arch/releases/"
        "ArchLinuxARM-TB132FU-release-20261216.1.ext4.zst/download");
    unsigned rejected = 0;
    auto reject = [&](const std::string& text, const std::vector<uint8_t>& proof) {
        result.latest = "retained-before-rejection";
        assert(!archboot::verifyCatalog(text, proof, publicKey, kernel, uuid, 2, &result, &error));
        assert(!error.empty() && result.latest == "retained-before-rejection");
        ++rejected;
    };
    reject(document + " ", signature);
    auto damaged = signature;
    damaged[0] ^= 1;
    reject(document, damaged);
    reject(document, sign(key.get(), document, false));
    auto wrongKey = makeKey();
    reject(document, sign(wrongKey.get(), document));
    auto malformed = [&](Json::Value value) {
        auto text = encode(value);
        reject(text, sign(key.get(), text));
    };
    auto value = root;
    value["kernel_image_sha256"] = std::string(64, 'd');
    malformed(value);
    value = root;
    value["images"][0]["filename"] = "../rootfs.ext4.zst";
    malformed(value);
    value = root;
    value["images"][0]["image_bytes"] = 17179869184.0;
    malformed(value);
    value = root;
    value["images"][0]["compressed_bytes"] = Json::Int64(-1);
    malformed(value);
    value = root;
    value["images"][0]["image_bytes"] = Json::UInt64(1024ULL * 1024 * 1024 * 1024);
    malformed(value);
    value = root;
    value["images"][0]["minimum_app_version"] = 3;
    malformed(value);
    value = root;
    value["images"].append(image);
    malformed(value);
    value = root;
    value["latest"] = "preview-missing";
    malformed(value);
    value = root;
    value["images"][0]["image_profile"] = "personal-development";
    malformed(value);
    const auto duplicate = "{\"schema_version\":1," + document.substr(1);
    reject(duplicate, sign(key.get(), duplicate));
    const auto trailing = document + "{}";
    reject(trailing, sign(key.get(), trailing));
    std::cout << "Authenticated catalog accepted; " << rejected
              << " signature, schema, compatibility and bounded-image rejection cases passed\n";
}
