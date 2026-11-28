#include "image_filesystem.h"
#include "support_manifest.h"

#include <cassert>
#include <fcntl.h>
#include <iostream>
#include <string>
#include <sys/stat.h>
#include <unistd.h>

int main(int argc, char** argv) {
    assert(argc >= 3);
    const std::string mode = argv[1];
    const int image = open(argv[2], (mode == "inspect" || mode == "details" || mode == "boot-details" || mode == "readonly" || mode.rfind("support", 0) == 0 ? O_RDONLY : O_RDWR) |
                                  O_CLOEXEC | O_NOFOLLOW);
    assert(image >= 0);
    struct stat metadata{};
    assert(fstat(image, &metadata) == 0);
    std::string uuid = "55096d50-3186-4710-93e2-cbf86146526f";
    if (mode == "wrong-uuid") uuid = "65096d50-3186-4710-93e2-cbf86146526f";
    archboot::ImageResult result;
    int source = -1;
    if (mode == "support" || mode == "support-kernel" || mode == "support-kernel-deep") {
        assert(argc == 5 || argc == 6);
        archboot::SupportPackage package;
        package.role = "platform";
        package.name = "purepixel-tb132fu-platform";
        package.version = "0.1-fixture";
        const auto path = mode == "support-kernel-deep" ?
            "usr/lib/modules/6.12.119-tb132fu-K1/kernel/drivers/example/sample" : mode == "support-kernel" ?
            "usr/lib/modules/6.12.119-tb132fu-K1/extra/sample" : "usr/lib/tb132fu/sample";
        package.files[path] = {std::stoull(argv[3]), 0755, argv[4]};
        package.links["usr/share/purepixel/short-link"] = "/usr/lib/tb132fu/sample";
        package.links["usr/share/purepixel/long-link"] = "/usr/lib/tb132fu/" + std::string(80, 'a');
        result = archboot::verifyImageSupportFiles(image, static_cast<uint64_t>(metadata.st_size),
                                                  uuid, {package}, false, argc == 6 ? argv[5] : "");
    } else if (mode == "grow") {
        assert(argc == 6);
        archboot::FilesystemPrograms programs{argv[4], argv[5]};
        const auto growth = archboot::growImageFilesystem(image, static_cast<uint64_t>(metadata.st_size),
                                                          std::stoull(argv[3]), uuid, programs);
        result = growth.result;
        if (growth.resizeAttempted) std::cerr << "resize exit=" << growth.resize.code << '\n' << growth.resize.output;
        if (growth.checkAttempted) std::cerr << "check exit=" << growth.check.code << '\n' << growth.check.output;
    } else if (mode == "details" || mode == "boot-details") {
        archboot::ImageDetails details;
        result = mode == "boot-details" ?
            archboot::inspectBootImageDetails(image, static_cast<uint64_t>(metadata.st_size), uuid, &details) :
            archboot::inspectImageDetails(image, static_cast<uint64_t>(metadata.st_size), uuid, &details);
        if (result.ok()) std::cout << "used=" << details.usedBytes << '\n'
                                    << details.releaseDocument << '\n' << details.installationDocument;
    } else if (mode == "stamp") {
        assert(argc == 4);
        result = archboot::stampImageInstallation(image, static_cast<uint64_t>(metadata.st_size), uuid, argv[3]);
    } else if (mode == "inspect") {
        result = archboot::inspectImageFilesystem(image, static_cast<uint64_t>(metadata.st_size), uuid);
    } else {
        assert(argc == 5);
        source = open(argv[3], O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
        assert(source >= 0);
        struct stat firmware{};
        assert(fstat(source, &firmware) == 0);
        archboot::FirmwareInput file{"TB132FU_TEST.bin", source, static_cast<uint64_t>(firmware.st_size), argv[4]};
        if (mode == "bad-digest") file.sha256 = std::string(64, '0');
        if (mode == "bad-name") file.basename = "../TB132FU_TEST.bin";
        std::vector<archboot::FirmwareInput> inputs{file};
        if (mode == "duplicate") inputs.push_back(file);
        result = archboot::populateImageFirmware(image, static_cast<uint64_t>(metadata.st_size), uuid, inputs);
    }
    for (size_t i = 0; i < result.count; ++i) {
        const auto& error = result.failures[i];
        std::cout << error.operation << ' ' << error.code << ' ' << error.fileIndex << '\n';
    }
    assert(!result.additionalFailures);
    if (source >= 0) assert(close(source) == 0);
    assert(close(image) == 0);
    return result.ok() ? 0 : 2;
}
