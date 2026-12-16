#include "support_request.h"

#include <json/json.h>

#include <cassert>
#include <fcntl.h>
#include <fstream>
#include <iostream>
#include <iterator>
#include <limits>
#include <sstream>
#include <sys/stat.h>
#include <unistd.h>

int main(int argc, char** argv) {
    assert(argc == 2);
    const std::string path = argv[1];
    assert(mkdir(path.c_str(), 0700) == 0);
    const int directory = open(path.c_str(), O_DIRECTORY | O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    assert(directory >= 0);
    auto read = [&](const std::string& name) {
        std::ifstream input(path + '/' + name, std::ios::binary);
        assert(input.good());
        return std::string((std::istreambuf_iterator<char>(input)), {});
    };
    auto write = [&](const std::string& name, const std::string& body) {
        const int fd = openat(directory, name.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0600);
        assert(fd >= 0);
        assert(::write(fd, body.data(), body.size()) == static_cast<ssize_t>(body.size()));
        assert(fsync(fd) == 0 && close(fd) == 0);
    };
    auto encode = [](const Json::Value& v) {
        Json::StreamWriterBuilder b;
        b["indentation"] = "";
        return Json::writeString(b, v);
    };
    archboot::SupportRequest selected{std::string(64, 'a'), std::string(64, 'b'), std::string(64, 'c'),
        "ABCD-EFBC", std::string(32, 'd'), std::string(32, 'e'), std::string(32, '1'), "a56"};
    archboot::SupportRequest result;
    result.operation = "retained";
    bool exists = true;
    assert(archboot::readSupportRequest(directory, selected.kernelImage, &result, &exists).ok());
    assert(!exists && result.operation == "retained");
    unsigned rejected = 0;
    auto bad = selected;
    bad.generation = "../selection";
    assert(!archboot::armSupportRequest(directory, bad).ok());
    ++rejected;
    write("request", "original Arch V1 request is retained\n");
    assert(!archboot::armSupportRequest(directory, selected).ok());
    assert(read("request") == "original Arch V1 request is retained\n");
    ++rejected;
    assert(unlinkat(directory, "request", 0) == 0);
    assert(archboot::armSupportRequest(directory, selected).ok());
    const auto original = read("support-request.json");
    assert(!archboot::armSupportRequest(directory, selected).ok());
    assert(read("support-request.json") == original);
    ++rejected;
    assert(archboot::readSupportRequest(directory, selected.kernelImage, &result, &exists).ok());
    assert(exists && result.operation == selected.operation && result.manifestSha256 == selected.manifestSha256);
    assert(!archboot::readSupportRequest(directory, std::string(64, '0'), &result, &exists).ok());
    assert(read("support-request.json") == original);
    ++rejected;
    Json::CharReaderBuilder b;
    Json::Value root;
    std::string error;
    std::istringstream input(original);
    assert(Json::parseFromStream(b, input, &root, &error));
    auto reject = [&](const std::string& body) {
        write("support-request.json", body);
        result.operation = "retained";
        assert(!archboot::readSupportRequest(directory, selected.kernelImage, &result, &exists).ok());
        assert(result.operation == "retained" && read("support-request.json") == body);
        ++rejected;
    };
    auto v = root;
    v["schema_version"] = true;
    reject(encode(v));
    v = root;
    v["schema_version"] = 3;
    reject(encode(v));
    v = root;
    v["schema_version"] = Json::UInt64(std::numeric_limits<uint64_t>::max());
    reject(encode(v));
    v = root;
    v["kind"] = "arch";
    reject(encode(v));
    v = root;
    v["operation"] = "../selection";
    reject(encode(v));
    v = root;
    v["manifest_sha256"] = "missing";
    reject(encode(v));
    v = root;
    v["volume_uuid"] = "abcd-efbc";
    reject(encode(v));
    v = root;
    v["unexpected"] = 1;
    reject(encode(v));
    v = root;
    v.removeMember("installed_id");
    reject(encode(v));
    const auto encoded = encode(root);
    reject("{\"schema_version\":1," + encoded.substr(1));
    reject(encoded + "{}");
    reject(std::string(4097, 'x'));
    write("support-request.json", original);
    assert(linkat(directory, "support-request.json", directory, "test-extra-link", 0) == 0);
    assert(!archboot::readSupportRequest(directory, selected.kernelImage, &result, &exists).ok());
    ++rejected;
    assert(unlinkat(directory, "test-extra-link", 0) == 0);
    assert(!archboot::retireSupportRequest(directory, selected.kernelImage, std::string(32, '2'), true, &result).ok());
    assert(read("support-request.json") == original);
    ++rejected;
    assert(archboot::retireSupportRequest(directory, selected.kernelImage, selected.operation, false, &result).ok());
    assert(read("support-cancelled-" + selected.operation) == original);
    assert(!archboot::armSupportRequest(directory, selected).ok());
    ++rejected;
    selected.operation = std::string(32, '3');
    selected.schemaVersion = archboot::kSupportRequestVerifyBeforeMaintenanceWrites;
    assert(archboot::armSupportRequest(directory, selected).ok());
    const auto next = read("support-request.json");
    assert(archboot::readSupportRequest(directory, selected.kernelImage, &result, &exists).ok());
    assert(exists && result.schemaVersion == selected.schemaVersion);
    assert(archboot::retireSupportRequest(directory, selected.kernelImage, selected.operation, true, &result).ok());
    assert(read("support-consumed-" + selected.operation) == next);
    assert(!archboot::armSupportRequest(directory, selected).ok());
    ++rejected;
    assert(archboot::readSupportRequest(directory, selected.kernelImage, &result, &exists).ok() && !exists);
    selected.operation = std::string(32, '4');
    selected.schemaVersion = archboot::kSupportRequestPrepareSnapshot;
    assert(archboot::armSupportRequest(directory, selected).ok());
    const auto proposed = read("support-request.json");
    assert(proposed.find("source_anchor_sha256") != std::string::npos &&
           proposed.find("original_sha256") == std::string::npos);
    assert(archboot::readSupportRequest(directory, selected.kernelImage, &result, &exists).ok());
    assert(exists && result.schemaVersion == selected.schemaVersion &&
           result.originalSha256 == selected.originalSha256);
    assert(archboot::retireSupportRequest(directory, selected.kernelImage, selected.operation, true, &result).ok());
    assert(read("support-consumed-" + selected.operation) == proposed);
    assert(!archboot::armSupportRequest(directory, selected).ok());
    ++rejected;
    assert(close(directory) == 0);
    std::cout << "Typed support request arm, cancel, consume and durable readback passed; "
              << rejected << " invalid/replayed requests rejected without changing their files\n";
}
