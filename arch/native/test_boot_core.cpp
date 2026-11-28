#include "boot_core.h"
#include <array>
#include <cassert>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

static void put32(uint8_t* p, uint32_t n) {
    for (int i = 0; i < 4; ++i) p[i] = static_cast<uint8_t>(n >> (8 * i));
}

int main() {
    using namespace archboot;
    assert(validUuid("AB12-CD34"));
    for (const std::string value : {"", "../data", "AB12-CD34/x", "FAFF-FFFF ", "FGFF-1234"}) assert(!validUuid(value));
    assert(validNonce(std::string(32, 'a')));
    assert(!validNonce(std::string(32, 'A')) && !validNonce(std::string(31, 'a')));
    const std::string line = "31 8 179:1 / /mnt/media_rw/AB12-CD34 rw - exfat /dev/block/vold/public:179,1 rw\n";
    auto m = portableMounts(line);
    assert(m.size() == 1 && m[0].uuid == "AB12-CD34" && m[0].deviceMinor == 1);
    assert(portableMounts(line + line).empty());
    assert(portableMounts("31 8 8:1 / /mnt/media_rw/AB12-CD34 rw - exfat /dev/sda1 rw\n").empty());
    assert(portableMounts("31 8 179:1 / /mnt/media_rw/AB12-CD34 rw - ext4 /dev/mmcblk0p1 rw\n").empty());
    assert(portableMounts("31 8 179:1 /subdir /mnt/media_rw/AB12-CD34 rw - exfat /dev/mmcblk0p1 rw\n").empty());
    assert(portableMounts("31 8 179:1 / /mnt/media_rw/AB12-CD34/../ rw - exfat /dev/mmcblk0p1 rw\n").empty());
    assert(portableMounts(std::string(1024 * 1024 + 1, 'x')).empty());

    std::vector<uint8_t> note(36);
    put32(note.data(), 4); put32(note.data() + 4, 20); put32(note.data() + 8, 3);
    note[12] = 'G'; note[13] = 'N'; note[14] = 'U';
    for (size_t i = 16; i < note.size(); ++i) note[i] = 0xaa;
    assert(kernelBuildId(note) == std::string(40, 'a'));
    for (size_t n = 0; n < note.size(); ++n) assert(kernelBuildId({note.begin(), note.begin() + n}).empty());
    auto bad = note; put32(bad.data() + 4, 0xffffffff); assert(kernelBuildId(bad).empty());
    bad = note; bad.insert(bad.end(), note.begin(), note.end()); assert(kernelBuildId(bad).empty());
    bad = note; bad[12] = 'X'; assert(kernelBuildId(bad).empty());

    std::array<uint8_t, 1024> sb{};
    sb[56] = 0x53; sb[57] = 0xef; put32(sb.data() + 24, 2); put32(sb.data() + 4, 2097152);
    const uint8_t uuid[16] = {0x55,0x09,0x6d,0x50,0x31,0x86,0x47,0x10,0x93,0xe2,0xcb,0xf8,0x61,0x46,0x52,0x6f};
    for (int i = 0; i < 16; ++i) sb[104 + i] = uuid[i];
    const std::string expected = "55096d50-3186-4710-93e2-cbf86146526f";
    assert(compatibleExt4(sb.data(), sb.size(), 8589934592ULL, expected));
    assert(!compatibleExt4(sb.data(), 1023, 8589934592ULL, expected));
    assert(!compatibleExt4(sb.data(), sb.size(), 8589934591ULL, expected));
    assert(!compatibleExt4(sb.data(), sb.size(), 4096, expected));
    assert(!compatibleExt4(sb.data(), sb.size(), 8589934592ULL, "wrong"));
    auto image = sb; image[56] = 0; assert(!compatibleExt4(image.data(), image.size(), 8589934592ULL, expected));
    image = sb; put32(image.data() + 24, 4); assert(!compatibleExt4(image.data(), image.size(), 8589934592ULL, expected));
    image = sb; put32(image.data() + 96, 0x80); put32(image.data() + 336, 0xffffffff);
    assert(!compatibleExt4(image.data(), image.size(), 8589934592ULL, expected));
    image = sb; put32(image.data() + 4, 0); assert(!compatibleExt4(image.data(), image.size(), 8589934592ULL, expected));
    // Offline growth keeps the UUID while the ext4 block count and backing grow.
    image = sb; put32(image.data() + 4, 8388608);
    assert(compatibleExt4(image.data(), image.size(), 34359738368ULL, expected));
    assert(!compatibleExt4(image.data(), image.size(), 8589934592ULL, expected));
    assert(!compatibleExt4(image.data(), image.size(), 34359738367ULL, expected));
    std::cout << "Actual mount/note/ext4 parsers: valid inputs, truncation, wrong device, overlap, identity and overflow cases PASS\n";
}
