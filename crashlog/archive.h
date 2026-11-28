// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <sys/types.h>
#include <vector>

namespace tb132fu::crashlog {
constexpr uint32_t kMagic = 0xaee0dead;
constexpr size_t kHeaderBytes = 0x1030;
constexpr uint64_t kLogstoreBytes = 0x300000;
constexpr uint64_t kPartitionBytes = 0x8000000;

struct Status {
    int error = 0;
    const char* stage = "ready";
    explicit operator bool() const { return error == 0; }
};
struct Entry {
    std::string name;
    uint64_t offset;
    uint64_t bytes;
    uint64_t capacity;
};
struct Header {
    std::array<unsigned char, kHeaderBytes> raw{};
    std::vector<Entry> entries;
    uint64_t extent = 0;
    bool present = false;
};
struct Prepared {
    Header header;
    std::string archive_name;
    std::string manifest_name;
    std::string sha256;
    std::string footer_sha256;
    std::string boot_id;
    std::string manifest_content;
    int archive_fd = -1;
    bool ready = false;
    bool consumed = false;
    Prepared() = default;
    Prepared(const Prepared&) = delete;
    Prepared& operator=(const Prepared&) = delete;
    ~Prepared();
};

// Only ordinary POSIX file operations. Fault injection substitutes actual
// failing filesystem operations in the host tests, never a live transport.
struct Operations {
    int (*sync)(int);
    ssize_t (*write_at)(int, const void*, size_t, off_t);
};
extern const Operations kPosix;

Status read_header(int source, uint64_t device_bytes, Header* header);
Status validate_payload(int source, const Header& header);
Status prepare(int source, int directory, const Header& header,
               const std::string& boot_id, Prepared* result,
               const Operations& io = kPosix);
// The caller retains the same source/directory descriptors and confirms its
// boot identity before this call. The durable files are revalidated here.
Status consume(int source, int directory, Prepared* prepared,
               const Operations& io = kPosix);
Status digest(int fd, uint64_t offset, uint64_t bytes, std::string* result);
}  // namespace tb132fu::crashlog
