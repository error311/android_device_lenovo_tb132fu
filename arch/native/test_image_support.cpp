#include "image_support.h"

#include <json/json.h>
#include <cassert>
#include <fstream>
#include <iostream>
#include <iterator>
#include <sstream>

namespace {
std::string encode(const Json::Value& value) {
    Json::StreamWriterBuilder builder;
    return Json::writeString(builder, value);
}
}  // namespace

int main(int argc, char** argv) {
    assert(argc == 5);
    auto read = [](const char* path) {
        std::ifstream input(path, std::ios::binary);
        assert(input.good());
        return std::string(std::istreambuf_iterator<char>(input), {});
    };
    archboot::ImageDetails actual;
    actual.releaseDocument = read(argv[1]); actual.kernelContractDocument = read(argv[2]);
    const std::string image = argv[3], build = argv[4];
    assert(archboot::imageSupportMatches(actual, image, build));
    Json::Value release, contract;
    Json::CharReaderBuilder builder;
    std::string error;
    std::istringstream r(actual.releaseDocument), c(actual.kernelContractDocument);
    assert(Json::parseFromStream(builder, r, &release, &error));
    assert(Json::parseFromStream(builder, c, &contract, &error));
    unsigned refused = 0;
    auto reject = [&](const std::string& rd, const std::string& cd,
                      const std::string& ki, const std::string& kb) {
        archboot::ImageDetails details; details.releaseDocument = rd; details.kernelContractDocument = cd;
        assert(!archboot::imageSupportMatches(details, ki, kb)); ++refused;
    };
    auto oldRelease = release, oldContract = contract;
    oldRelease["kernel_Image_sha256"] = "1961c013a71c2f9a60f527bb13120e4257c25576305ed7124c64f7716aeb5aa5";
    oldContract["kernel_Image_sha256"] = oldRelease["kernel_Image_sha256"];
    oldContract["ELF_build_id"] = "413b57c0e3899c3584f453c55d8c904db144db6e";
    reject(encode(oldRelease), encode(oldContract), image, build);
    reject(encode(oldRelease), actual.kernelContractDocument, image, build);
    reject(actual.releaseDocument, encode(oldContract), image, build);
    for (const char* field : {"version", "kernel_Image_sha256", "ELF_build_id"}) {
        auto changed = contract; changed.removeMember(field);
        reject(actual.releaseDocument, encode(changed), image, build);
    }
    for (const char* field : {"version", "kernel_Image_sha256", "image_profile"}) {
        auto changed = release; changed[field] = 123;
        reject(encode(changed), actual.kernelContractDocument, image, build);
    }
    reject("", actual.kernelContractDocument, image, build);
    reject(actual.releaseDocument, "", image, build);
    reject(actual.releaseDocument, "{broken}", image, build);
    reject(actual.releaseDocument, actual.kernelContractDocument + " trailing", image, build);
    reject(actual.releaseDocument, "{\"version\":1,\"version\":1}", image, build);
    reject(actual.releaseDocument, std::string(65537, ' '), image, build);
    reject(actual.releaseDocument, actual.kernelContractDocument + std::string(1, '\0'), image, build);
    reject(actual.releaseDocument, actual.kernelContractDocument, std::string(64, 'Z'), build);
    reject(actual.releaseDocument, actual.kernelContractDocument, image, std::string(39, 'a'));
    std::cout << "Actual clean image accepted; " << refused
              << " old/mixed/malformed support admissions refused\n";
}
