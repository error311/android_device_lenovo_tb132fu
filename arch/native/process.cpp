#include "process.h"

#include <android-base/unique_fd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <fcntl.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

extern char** environ;

namespace archboot {
ChildResult runChild(const std::string& program, const std::vector<std::string>& arguments,
                     const std::vector<int>& inheritedDescriptors) {
    ChildResult result;
    if (program.empty() || program.front() != '/' || program.find('\0') != std::string::npos ||
        std::any_of(arguments.begin(), arguments.end(), [](const auto& value) {
            return value.find('\0') != std::string::npos;
        })) {
        result.spawnError = EINVAL; return result;
    }
    for (int fd : inheritedDescriptors) {
        if (fd < 3) { result.spawnError = EINVAL; return result; }
        if (fcntl(fd, F_GETFD) < 0) { result.spawnError = errno; return result; }
    }
    result.output.reserve(4096);
    std::vector<char*> argv;
    argv.reserve(arguments.size() + 2);
    argv.push_back(const_cast<char*>(program.c_str()));
    for (const auto& value : arguments) argv.push_back(const_cast<char*>(value.c_str()));
    argv.push_back(nullptr);
    int descriptors[2];
    if (pipe2(descriptors, O_CLOEXEC)) { result.spawnError = errno; return result; }
    android::base::unique_fd input(descriptors[0]), output(descriptors[1]);
    posix_spawn_file_actions_t actions;
    int error = posix_spawn_file_actions_init(&actions);
    if (error) { result.spawnError = error; return result; }
    posix_spawnattr_t attributes;
    error = posix_spawnattr_init(&attributes);
    if (error) {
        posix_spawn_file_actions_destroy(&actions);
        result.spawnError = error; return result;
    }
#ifdef POSIX_SPAWN_CLOEXEC_DEFAULT
    error = posix_spawnattr_setflags(&attributes, POSIX_SPAWN_CLOEXEC_DEFAULT);
#endif
    if (!error) error = posix_spawn_file_actions_adddup2(&actions, output.get(), STDOUT_FILENO);
    if (!error) error = posix_spawn_file_actions_adddup2(&actions, output.get(), STDERR_FILENO);
    if (!error) error = posix_spawn_file_actions_addclose(&actions, input.get());
    if (!error) error = posix_spawn_file_actions_addopen(&actions, STDIN_FILENO, "/dev/null", O_RDONLY, 0);
    for (int fd : inheritedDescriptors) {
        if (!error) error = posix_spawn_file_actions_adddup2(&actions, fd, fd);
    }
    pid_t child = -1;
    if (!error) error = posix_spawn(&child, program.c_str(), &actions, &attributes, argv.data(), environ);
    posix_spawnattr_destroy(&attributes);
    posix_spawn_file_actions_destroy(&actions);
    if (error) { result.spawnError = error; return result; }
    output.reset();
    std::array<char, 512> buffer{};
    for (;;) {
        const auto count = read(input.get(), buffer.data(), buffer.size());
        if (count < 0 && errno == EINTR) continue;
        if (count < 0) {
            if (!result.captureError) result.captureError = errno;
            input.reset(); break;
        }
        if (!count) break;
        const size_t available = 4096 - result.output.size();
        const size_t keep = std::min(available, static_cast<size_t>(count));
        result.output.append(buffer.data(), keep);
        if (keep != static_cast<size_t>(count) && !result.captureError) result.captureError = EOVERFLOW;
    }
    int status = 0;
    pid_t waited;
    do { waited = waitpid(child, &status, 0); } while (waited < 0 && errno == EINTR);
    if (waited != child) { result.waitError = waited < 0 ? errno : ECHILD; return result; }
    if (WIFEXITED(status)) { result.exited = true; result.code = WEXITSTATUS(status); }
    if (WIFSIGNALED(status)) result.signal = WTERMSIG(status);
    return result;
}
}  // namespace archboot
