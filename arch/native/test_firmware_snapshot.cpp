#include "firmware_snapshot.h"

#include <cassert>
#include <cerrno>
#include <fcntl.h>
#include <fstream>
#include <iostream>
#include <iterator>
#include <sys/stat.h>
#include <unistd.h>

int main(int argc, char** argv) {
    assert(argc == 3);
    std::ifstream stream(argv[1]);
    assert(stream.good());
    const std::string document((std::istreambuf_iterator<char>(stream)), std::istreambuf_iterator<char>());
    std::vector<archboot::FirmwareCohort> cohorts;
    std::string error;
    assert(archboot::parseFirmwareRules(document, &cohorts, &error) && error.empty());
    const int directory = open(argv[2], O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    assert(directory >= 0);
    const int pathDirectory = open(argv[2], O_PATH | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    assert(pathDirectory >= 0);
    archboot::FirmwareSnapshot snapshot;
    archboot::ImageResult status;
    assert(archboot::readFirmwareSnapshot(pathDirectory, cohorts, &snapshot, &status, getuid(), getgid()));
    assert(status.ok() && snapshot.files.size() == 21 && snapshot.descriptors.size() == 21);
    auto rejected = [&](uid_t uid, gid_t gid) {
        archboot::FirmwareSnapshot candidate;
        candidate.cohort = "retained";
        archboot::ImageResult result;
        assert(!archboot::readFirmwareSnapshot(directory, cohorts, &candidate, &result, uid, gid));
        assert(!result.ok() && candidate.cohort == "retained" && candidate.descriptors.empty());
    };
    rejected(getuid() == 0 ? 1000 : 0, getgid());
    assert(fchmod(directory, 0755) == 0);
    rejected(getuid(), getgid());
    assert(fchmod(directory, 0700) == 0);
    const auto first = snapshot.files.front();
    const int writable = openat(directory, first.basename.c_str(), O_WRONLY | O_NOFOLLOW | O_CLOEXEC);
    assert(writable >= 0);
    unsigned char original = 0;
    assert(pread(first.descriptor, &original, 1, 0) == 1);
    const unsigned char changed = original ^ 1;
    assert(pwrite(writable, &changed, 1, 0) == 1);
    rejected(getuid(), getgid());
    std::string digest;
    archboot::ImageResult changedStatus;
    assert(archboot::hashRegularFile(first.descriptor, first.bytes, &digest, &changedStatus, "changed-held-file"));
    assert(digest != first.sha256);
    assert(pwrite(writable, &original, 1, 0) == 1 && close(writable) == 0);
    assert(linkat(directory, first.basename.c_str(), directory, "extra-link", 0) == 0);
    rejected(getuid(), getgid());
    assert(unlinkat(directory, "extra-link", 0) == 0);
    assert(renameat(directory, first.basename.c_str(), directory, "retained-file") == 0);
    rejected(getuid(), getgid());
    assert(symlinkat("retained-file", directory, first.basename.c_str()) == 0);
    rejected(getuid(), getgid());
    assert(unlinkat(directory, first.basename.c_str(), 0) == 0);
    assert(renameat(directory, "retained-file", directory, first.basename.c_str()) == 0);
    archboot::FirmwareSnapshot restored;
    archboot::ImageResult restoredStatus;
    assert(archboot::readFirmwareSnapshot(directory, cohorts, &restored, &restoredStatus, getuid(), getgid()));
    assert(restoredStatus.ok());
    assert(close(pathDirectory) == 0);
    assert(close(directory) == 0);
    std::cout << "Complete firmware cohort and held descriptors passed; owner, mode, corruption, hardlink, missing file and symlink rejected\n";
}
