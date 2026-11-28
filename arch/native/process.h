#pragma once

#include <string>
#include <vector>

namespace archboot {
struct ChildResult {
    int code = -1;
    int signal = 0;
    int spawnError = 0;
    int waitError = 0;
    int captureError = 0;
    bool exited = false;
    std::string output;
    bool succeeded() const { return exited && code == 0 && !spawnError && !waitError; }
};

ChildResult runChild(const std::string& program, const std::vector<std::string>& arguments,
                     const std::vector<int>& inheritedDescriptors = {});
}  // namespace archboot
