#include "process.h"

#include <array>
#include <cassert>
#include <cerrno>
#include <csignal>
#include <fcntl.h>
#include <iostream>
#include <string>
#include <sys/mman.h>
#include <unistd.h>

int main(int argc, char** argv) {
    if (argc > 1) {
        const std::string mode = argv[1];
        if (mode == "--overflow" || mode == "--overflow-failure") {
            std::array<char, 512> data{};
            data.fill('x');
            for (int i = 0; i < 32; ++i) assert(write(1, data.data(), data.size()) == 512);
            return mode == "--overflow-failure" ? 7 : 0;
        }
        if (mode == "--signal") { raise(SIGTERM); return 99; }
        if (mode == "--descriptors") {
            assert(argc == 4);
            const int inherited = std::stoi(argv[2]), excluded = std::stoi(argv[3]);
            assert(fcntl(inherited, F_GETFD) == 0);
            assert(fcntl(excluded, F_GETFD) == -1 && errno == EBADF);
            char value = 0;
            assert(pread(inherited, &value, 1, 0) == 1 && value == 'v');
            return 0;
        }
        return 98;
    }
    const std::string program = argv[0];
    auto result = archboot::runChild(program, {"--overflow-failure"});
    assert(result.exited && result.code == 7 && result.captureError == EOVERFLOW);
    assert(result.output.size() == 4096 && !result.succeeded());
    result = archboot::runChild(program, {"--overflow"});
    assert(result.succeeded() && result.captureError == EOVERFLOW);
    result = archboot::runChild(program, {"--signal"});
    assert(!result.exited && result.signal == SIGTERM && !result.waitError);
    result = archboot::runChild("/nonexistent/tb132fu-owned-test", {});
    assert(result.spawnError == ENOENT && !result.exited);
    result = archboot::runChild(program, {std::string("x\0y", 3)});
    assert(result.spawnError == EINVAL && !result.exited);
    const int inherited = memfd_create("arch-process-inherited", MFD_CLOEXEC);
    const int excluded = memfd_create("arch-process-excluded", MFD_CLOEXEC);
    assert(inherited >= 3 && excluded >= 3);
    assert(write(inherited, "v", 1) == 1);
    result = archboot::runChild(program,
        {"--descriptors", std::to_string(inherited), std::to_string(excluded)}, {inherited});
    assert(result.succeeded() && !result.captureError);
    assert(close(inherited) == 0 && close(excluded) == 0);
    std::cout << "Actual child exit, capture overflow, signal, spawn failure and descriptor ownership passed\n";
    return 0;
}
