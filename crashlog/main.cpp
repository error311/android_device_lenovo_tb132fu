// SPDX-License-Identifier: Apache-2.0
#include "archive.h"

#include <android-base/properties.h>
#include <android-base/logging.h>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <linux/fs.h>
#include <selinux/selinux.h>
#include <string>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace {
bool read_small(const char* path, std::string* result) {
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) return false;
    char bytes[512];
    ssize_t n;
    do { n = read(fd, bytes, sizeof(bytes)); } while (n < 0 && errno == EINTR);
    close(fd);
    if (n <= 0 || size_t(n) == sizeof(bytes)) return false;
    result->assign(bytes, size_t(n));
    return true;
}
int failed(const tb132fu::crashlog::Status& s) {
    // Diagnostic failure is local to this one-shot process. No reset, panic,
    // property changes, retry loop or system-suspend hold exists here.
    fprintf(stderr, "TB132FU_CRASH_ARCHIVE error=%d stage=%s\n", s.error, s.stage);
    LOG(ERROR) << "TB132FU_CRASH_ARCHIVE error=" << s.error << " stage=" << s.stage;
    return 1;
}
bool native_consumers_stopped() {
    // flock covers this collector, not the proprietary eraser. Its configured
    // post-fs startup must have completed, and init must have reaped both AEE
    // processes under the existing immutable hardening policy.
    return android::base::GetProperty("ro.purepixel.harden.aee", "") == "1" &&
        android::base::GetProperty("sys.boot_completed", "") == "1" &&
        android::base::GetProperty("init.svc.aee_aedv", "") == "stopped" &&
        android::base::GetProperty("init.svc.aee_aedv64", "") == "stopped";
}
}

int main(int argc, char** argv) {
    using namespace tb132fu::crashlog;
    android::base::InitLogging(argv, android::base::LogdLogger(android::base::SYSTEM));
    android::base::SetDefaultTag("tb132fu-crash-archive");
    bool inspect = argc == 2 && !strcmp(argv[1], "--inspect");
    bool retire = argc == 2 && !strcmp(argv[1], "--consume");
    bool preserve = argc == 2 && !strcmp(argv[1], "--preserve");
    if (!inspect && !retire && !preserve) {
        fprintf(stderr, "usage: tb132fu-crash-archive --inspect|--preserve|--consume\n");
        return 2;
    }
    std::string boot;
    // These immutable platform/build properties are already readable by
    // dumpstate. Generic DT sysfs files are deliberately not readable there.
    if (geteuid() || android::base::GetProperty("ro.product.system.device", "") != "tb132fu" ||
        android::base::GetProperty("ro.board.platform", "") != "mt6893" ||
        android::base::GetProperty("ro.hardware", "") != "mt8797" ||
        !read_small("/proc/sys/kernel/random/boot_id", &boot))
        return failed({EPERM, "fitted-device"});
    if (!boot.empty() && boot.back() == '\n') boot.pop_back();
    char* context = nullptr;
    if (getcon(&context)) return failed({errno, "caller-domain"});
    const std::string caller = context;
    freecon(context);
    LOG(INFO) << "TB132FU_CRASH_ARCHIVE uid=" << geteuid() << " domain=" << caller;
    if (retire && caller != "u:r:dumpstate:s0") return failed({EPERM, "caller-domain"});
    if (!native_consumers_stopped()) return failed({EBUSY, "native-consumer-owner"});
    int fd = open("/dev/block/by-name/expdb", (retire ? O_RDWR : O_RDONLY) | O_CLOEXEC);
    if (fd < 0) return failed({errno, "source-open"});
    struct stat st{};
    uint64_t bytes = 0;
    int sector = 0;
    Status identity;
    if (fstat(fd, &st)) identity = {errno, "source-stat"};
    else if (!S_ISBLK(st.st_mode)) identity = {EXDEV, "source-type"};
    else if (ioctl(fd, BLKGETSIZE64, &bytes)) identity = {errno, "source-size"};
    else if (ioctl(fd, BLKSSZGET, &sector)) identity = {errno, "source-sector"};
    else if (sector != 4096) identity = {EXDEV, "source-sector"};
    else if (flock(fd, (retire ? LOCK_EX : LOCK_SH) | LOCK_NB)) identity = {errno, "source-lock"};
    if (!identity) { close(fd); return failed(identity); }
    Header header;
    Status s = read_header(fd, bytes, &header);
    if (s && header.present) s = validate_payload(fd, header);
    if (!s) { close(fd); return failed(s); }
    if (!header.present || inspect) {
        printf("TB132FU_CRASH_ARCHIVE state=%s bytes=%llu\n", header.present ? "INSPECTED" : "NO_ARCHIVE",
               static_cast<unsigned long long>(header.extent));
        LOG(INFO) << "TB132FU_CRASH_ARCHIVE state=" << (header.present ? "INSPECTED" : "NO_ARCHIVE")
                  << " bytes=" << header.extent;
        close(fd);
        return 0;
    }
    // Platform init owns directory creation and labelling. The collector does
    // not create directories or reuse a generic writable diagnostics path.
    int dir = open("/data/misc/tb132fu-crash", O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    if (dir < 0) { Status error{errno, "directory-open"}; close(fd); return failed(error); }
    Prepared p;
    s = prepare(fd, dir, header, boot, &p);
    if (s && retire) {
        std::string now;
        if (!read_small("/proc/sys/kernel/random/boot_id", &now) || now != boot + "\n")
            s = {ESTALE, "boot-identity"};
        else if (!native_consumers_stopped()) s = {EBUSY, "native-consumer-owner"};
        else s = consume(fd, dir, &p);
    }
    close(dir);
    close(fd);
    if (!s) return failed(s);
    printf("TB132FU_CRASH_ARCHIVE state=%s sha256=%s bytes=%llu\n",
           p.consumed ? "CONSUMED" : "PRESERVED", p.sha256.c_str(),
           static_cast<unsigned long long>(header.extent));
    LOG(INFO) << "TB132FU_CRASH_ARCHIVE state=" << (p.consumed ? "CONSUMED" : "PRESERVED")
              << " sha256=" << p.sha256 << " bytes=" << header.extent;
    return 0;
}
