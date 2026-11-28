// SPDX-License-Identifier: Apache-2.0
// Runs only against ordinary temporary files. No ADB, device entrypoint,
// block device, reboot, or actual EXPDB write exists in this test.
#include "archive.h"

#include <array>
#include <cassert>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fcntl.h>
#include <functional>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

using namespace tb132fu::crashlog;
namespace {
const std::string kBoot = "11111111-2222-3333-4444-555555555555";
std::vector<unsigned char> fixture;
int injected_fd = -1;
int injected_calls = 0;
int passed = 0;
int fail_sync(int) { errno = EIO; return -1; }
int fail_selected_sync(int fd) { return fd == injected_fd ? fail_sync(fd) : fsync(fd); }
ssize_t fail_write(int, const void*, size_t, off_t) { errno = ENOSPC; return -1; }
ssize_t fail_selected_write(int fd, const void* b, size_t n, off_t at) {
    return fd == injected_fd ? fail_write(fd, b, n, at) : pwrite(fd, b, n, at);
}
ssize_t partial_selected_write(int fd, const void* b, size_t n, off_t at) {
    if (fd != injected_fd) return pwrite(fd, b, n, at);
    if (injected_calls++ == 0) return pwrite(fd, b, 1, at);
    errno = EIO; return -1;
}
void put32(int fd, off_t offset, uint32_t value) {
    unsigned char b[4] = {static_cast<unsigned char>(value), static_cast<unsigned char>(value >> 8),
        static_cast<unsigned char>(value >> 16), static_cast<unsigned char>(value >> 24)};
    assert(pwrite(fd, b, sizeof(b), offset) == sizeof(b));
}
uint32_t magic(int fd) { uint32_t n; assert(pread(fd, &n, 4, 0) == 4); return n; }
struct Case {
    std::string path;
    int source, directory;
    Header header;
    Prepared prepared;
    Case() {
        char name[] = "/tmp/tb132fu-crashlog-XXXXXX";
        char* made = mkdtemp(name); assert(made); path = made;
        assert(mkdir((path + "/out").c_str(), 0700) == 0);
        directory = open((path + "/out").c_str(), O_RDONLY | O_DIRECTORY); assert(directory >= 0);
        source = open((path + "/source").c_str(), O_RDWR | O_CREAT | O_EXCL, 0600); assert(source >= 0);
        assert(write(source, fixture.data(), fixture.size()) == static_cast<ssize_t>(fixture.size()));
        assert(ftruncate(source, kPartitionBytes) == 0);
        assert(read_header(source, kPartitionBytes, &header)); assert(header.present);
    }
    ~Case() { close(source); close(directory); std::filesystem::remove_all(path); }
    void prepare_ok() { assert(prepare(source, directory, header, kBoot, &prepared)); assert(prepared.ready); }
};
void check(const char* name, const std::function<void()>& work) {
    work(); ++passed; printf("PASS %s\n", name);
}
void no_consume(Case& c) {
    assert(magic(c.source) == kMagic);
    assert(!c.prepared.consumed);
}
}

int main(int argc, char** argv) {
    assert(argc == 2);
    int input = open(argv[1], O_RDONLY | O_NOFOLLOW); assert(input >= 0);
    struct stat st{}; assert(!fstat(input, &st)); assert(S_ISREG(st.st_mode));
    assert(st.st_size > 0 && st.st_size < 8 * 1024 * 1024);
    fixture.resize(static_cast<size_t>(st.st_size));
    assert(read(input, fixture.data(), fixture.size()) == st.st_size); close(input);
    check("actual captured archive CRCs and fitted native geometry", [] {
        Case c; assert(c.header.entries.size() == 27); assert(c.header.extent == 0x3e14e9);
        assert(validate_payload(c.source, c.header));
    });
    check("preserve leaves every source byte unchanged", [] {
        Case c; std::string before, after; assert(digest(c.source, 0, kPartitionBytes, &before));
        c.prepare_ok(); assert(digest(c.source, 0, kPartitionBytes, &after)); assert(before == after);
        assert(!c.prepared.sha256.empty()); no_consume(c);
    });
    check("consume changes exactly four header bytes; payload, unused space and logstore retained", [] {
        Case c; std::string before, after; assert(digest(c.source, 4, kPartitionBytes - 4, &before));
        c.prepare_ok(); assert(consume(c.source, c.directory, &c.prepared)); assert(c.prepared.consumed);
        assert(magic(c.source) == 0); assert(digest(c.source, 4, kPartitionBytes - 4, &after)); assert(before == after);
        Header h; assert(read_header(c.source, kPartitionBytes, &h)); assert(!h.present);
        assert(!consume(c.source, c.directory, &c.prepared));
    });
    const std::vector<std::pair<const char*, std::function<void(int)>>> bad = {
        {"unsupported version", [](int f){ put32(f, 4, 18); }},
        {"wrong header size", [](int f){ put32(f, 8, 0x1000); }},
        {"incorrect block size", [](int f){ put32(f, 20, 512); }},
        {"declared archive overlaps native logstore", [](int f){ put32(f, 24, 0x8000000); }},
        {"unknown valid flag", [](int f){ put32(f, 0x34, 2); }},
        {"out-of-bounds capacity", [](int f){ put32(f, 0x80, 0xffffffff); }},
        {"integer wrapping offset", [](int f){ put32(f, 0x78, 0xfffffe00); }},
        {"overlapping records", [](int f){ put32(f, 0x78, 0x2000); }},
        {"missing native CRC record", [](int f){ put32(f, 0xb4, 0); }},
        {"unterminated record name", [](int f){ char n[32]; memset(n, 'X', 32); assert(pwrite(f, n, 32, 0x50) == 32); }},
    };
    for (const auto& test : bad) check(test.first, [&] {
        Case c; test.second(c.source); Header h; assert(!read_header(c.source, kPartitionBytes, &h)); no_consume(c);
    });
    check("truncated header", [] { Case c; assert(!ftruncate(c.source, 100)); Header h; assert(!read_header(c.source, kPartitionBytes, &h)); no_consume(c); });
    check("truncated payload", [] { Case c; assert(!ftruncate(c.source, 0x2900)); assert(!validate_payload(c.source, c.header)); no_consume(c); });
    check("RAM console CRC mismatch", [] { Case c; put32(c.source, 0x2010, 0x12345678); assert(!validate_payload(c.source, c.header)); no_consume(c); });
    check("pstore CRC mismatch", [] { Case c; put32(c.source, 0x2900, 0x12345678); assert(!validate_payload(c.source, c.header)); no_consume(c); });
    check("failed archive write never admits consume", [] {
        Case c; Operations io{fsync, fail_write}; assert(!prepare(c.source, c.directory, c.header, kBoot, &c.prepared, io));
        assert(!consume(c.source, c.directory, &c.prepared)); no_consume(c);
    });
    check("failed archive fsync never admits consume", [] {
        Case c; Operations io{fail_sync, pwrite}; assert(!prepare(c.source, c.directory, c.header, kBoot, &c.prepared, io));
        assert(!consume(c.source, c.directory, &c.prepared)); no_consume(c);
    });
    check("failed directory fsync never admits consume", [] {
        Case c; injected_fd = c.directory; Operations io{fail_selected_sync, pwrite};
        assert(!prepare(c.source, c.directory, c.header, kBoot, &c.prepared, io));
        assert(!consume(c.source, c.directory, &c.prepared)); no_consume(c);
    });
    check("changed source between preserve and consume is refused", [] {
        Case c; c.prepare_ok(); put32(c.source, 0x2900, 0x12345678);
        assert(!consume(c.source, c.directory, &c.prepared)); no_consume(c);
    });
    check("missing durable manifest is refused", [] {
        Case c; c.prepare_ok(); assert(!unlinkat(c.directory, c.prepared.manifest_name.c_str(), 0));
        assert(!consume(c.source, c.directory, &c.prepared)); no_consume(c);
    });
    check("source write error preserves first failure and archive", [] {
        Case c; c.prepare_ok(); injected_fd = c.source; Operations io{fsync, fail_selected_write};
        assert(!consume(c.source, c.directory, &c.prepared, io)); no_consume(c);
    });
    check("source sync failure is not reported as successful retirement", [] {
        Case c; c.prepare_ok(); injected_fd = c.source; Operations io{fail_selected_sync, pwrite};
        assert(!consume(c.source, c.directory, &c.prepared, io)); assert(!c.prepared.consumed); assert(c.prepared.ready);
    });
    check("partial header write stays a failure without touching other bytes", [] {
        Case c; c.prepare_ok(); std::string before, after; assert(digest(c.source, 4, kPartitionBytes - 4, &before));
        injected_fd = c.source; injected_calls = 0; Operations io{fsync, partial_selected_write};
        assert(!consume(c.source, c.directory, &c.prepared, io)); assert(!c.prepared.consumed);
        assert(digest(c.source, 4, kPartitionBytes - 4, &after)); assert(before == after);
    });
    check("published archive symlink is refused", [] {
        Case c; std::string hash; assert(digest(c.source, 0, c.header.extent, &hash));
        assert(!symlinkat("../source", c.directory, ("expdb-" + hash + ".raw").c_str()));
        assert(!prepare(c.source, c.directory, c.header, kBoot, &c.prepared)); no_consume(c);
    });
    check("existing identical durable archive reused across boots", [] {
        Case c; c.prepare_ok(); Prepared second;
        assert(prepare(c.source, c.directory, c.header, "aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee", &second));
        assert(second.ready); assert(second.sha256 == c.prepared.sha256); no_consume(c);
    });
    check("broad directory permissions refused", [] {
        Case c; assert(!fchmod(c.directory, 0755));
        assert(!prepare(c.source, c.directory, c.header, kBoot, &c.prepared)); no_consume(c);
    });
    check("archive storage bound preserves prior evidence and leaves source untouched", [] {
        Case c; int f = openat(c.directory, "prior.raw", O_RDWR | O_CREAT | O_EXCL, 0600); assert(f >= 0);
        assert(!ftruncate(f, 512LL * 1024 * 1024)); close(f);
        assert(!prepare(c.source, c.directory, c.header, kBoot, &c.prepared)); no_consume(c);
        struct stat st{}; assert(!fstatat(c.directory, "prior.raw", &st, 0)); assert(st.st_size == 512LL * 1024 * 1024);
    });
    printf("PASS %d actual-source transaction and failure cases\n", passed);
    return 0;
}
