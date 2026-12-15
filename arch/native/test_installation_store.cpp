#include "installation_store.h"
#include "support_manifest.h"
#include "support_store.h"

#include <cassert>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fcntl.h>
#include <fstream>
#include <string>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

namespace fs = std::filesystem;
namespace {
constexpr char kUuid[] = "55096d50-3186-4710-93e2-cbf86146526f";
constexpr char kVolume[] = "A1B2-C3D4";
constexpr char kCard[] = "0123456789abcdef0123456789abcdef";
constexpr char kOld[] = "11111111111111111111111111111111";
constexpr char kNew[] = "22222222222222222222222222222222";
constexpr char kRemove[] = "33333333333333333333333333333333";
constexpr char kBuild[] = "preview-store-test";
constexpr uint64_t kBytes = 32ULL * 1024 * 1024;
std::string templateImage;

void good(const archboot::ImageResult& result) {
    for (size_t i = 0; i < result.count; ++i)
        std::fprintf(stderr, "%s: %lld\n", result.failures[i].operation,
                      static_cast<long long>(result.failures[i].code));
    assert(result.ok());
}

struct Fixture {
    fs::path path;
    int images, state;
    explicit Fixture(const fs::path& base, const std::string& name) : path(base / name) {
        assert(!fs::exists(path));
        fs::create_directories(path / "images"); fs::create_directory(path / "state");
        images = open((path / "images").c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        state = open((path / "state").c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        assert(images >= 0 && state >= 0);
        std::ofstream(path / "shared-files-keep.txt") << "keep shared files\n";
    }
    ~Fixture() {
        std::ifstream canary(path / "shared-files-keep.txt");
        std::string line; std::getline(canary, line); assert(line == "keep shared files");
        assert(close(images) == 0 && close(state) == 0);
        fs::remove_all(path);  // Only this fresh, test-owned fixture directory.
    }
    archboot::InstallationStore store() { return {images, state, kVolume, kCard, kUuid}; }
    void fill(archboot::InstallationStore& store, archboot::InstallationJournal& journal) {
        int fd = -1;
        good(store.createStage(journal, &fd)); assert(fd >= 0);
        const int source = open(templateImage.c_str(), O_RDONLY | O_CLOEXEC);
        assert(source >= 0);
        char buffer[262144]; off_t offset = 0;
        while (offset < static_cast<off_t>(kBytes)) {
            const ssize_t n = pread(source, buffer, sizeof(buffer), offset); assert(n > 0);
            assert(pwrite(fd, buffer, static_cast<size_t>(n), offset) == n); offset += n;
        }
        assert(close(source) == 0);
        const std::string marker = std::string("{\"version\":1,\"id\":\"") + journal.operation +
            "\",\"build_id\":\"" + kBuild + "\"}\n";
        good(archboot::stampImageInstallation(fd, kBytes, kUuid, marker));
        assert(close(fd) == 0);
        good(store.ready(&journal));
    }
    void old() {
        auto s = store(); archboot::InstallationJournal j;
        good(s.begin("install", kOld, "", kBuild, kBytes, &j)); fill(s, j); good(s.commit(&j));
        assert(j.phase == "complete");
    }
    archboot::InstallationJournal read() {
        auto s = store(); archboot::InstallationJournal j; bool exists = false;
        good(s.read(&j, &exists)); assert(exists); return j;
    }
    std::string marker() {
        const int fd = openat(images, "rootfs.ext4", O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
        if (fd < 0) { assert(errno == ENOENT); return {}; }
        archboot::ImageDetails details; good(archboot::inspectImageDetails(fd, kBytes, kUuid, &details));
        assert(close(fd) == 0); return details.installationDocument;
    }
};

struct Stop {
    std::string at;
    bool hit = false;
    static bool callback(const char* phase, void* context) {
        auto* self = static_cast<Stop*>(context);
        if (self->at != phase) return true;
        self->hit = true; return false;
    }
};

std::vector<archboot::SupportPackage> supportPackages() {
    std::vector<archboot::SupportPackage> packages;
    for (const std::string role : {"kernel", "mesa", "platform"}) {
        archboot::SupportPackage p;
        p.role = role;
        p.name = "purepixel-tb132fu-" + (role == "kernel" ? std::string("kernel-support") :
            role == "mesa" ? std::string("mesa-runtime") : std::string("platform"));
        p.version = "0.1-fixture";
        p.files["usr/lib/tb132fu/clone-" + role] =
            {22, 0755, "ed5c0db174b961d5c2166a78a82ac7f05ebdb29bc2938bb5362876b56a2450a3"};
        packages.push_back(std::move(p));
    }
    return packages;
}

std::string hashImage(int images, const char* name = "rootfs.ext4") {
    const int fd = openat(images, name, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    assert(fd >= 0);
    struct stat s{};
    assert(fstat(fd, &s) == 0);
    std::string hash;
    archboot::ImageResult result;
    assert(archboot::hashRegularFile(fd, static_cast<uint64_t>(s.st_size), &hash, &result, "test-hash"));
    good(result);
    assert(close(fd) == 0);
    return hash;
}

archboot::SupportManifest supportFixtureManifest() {
    archboot::SupportManifest manifest;
    manifest.id = "support-test"; manifest.rootUuid = kUuid;
    manifest.kernelImage = std::string(64, 'a'); manifest.kernelElf = std::string(40, 'b');
    manifest.kernelBtf = std::string(64, 'c'); manifest.kernelRelease = "6.12.119-tb132fu-K1";
    manifest.packages = supportPackages();
    archboot::SupportSource source;
    source.imageBuild = kBuild; source.releaseKernelImage = std::string(64, 'a');
    source.moduleKernelImage = std::string(64, 'a'); source.kernelElf = std::string(40, 'b');
    source.kernelBtf = std::string(64, 'c'); source.kernelRelease = manifest.kernelRelease;
    source.payloads = std::make_shared<const std::vector<archboot::SupportPackage>>(supportPackages());
    manifest.sources.push_back(source);
    return manifest;
}
}

int main(int argc, char** argv) {
    assert(argc == 3 || ((argc == 4 || argc == 5) && std::string(argv[3]) == "--support"));
    const fs::path base = argv[1]; templateImage = argv[2];
    unsigned passed = 0;
    {
        // Include a non-aligned final read, then change the very last byte.
        Fixture f(base, "whole-image-hash");
        constexpr uint64_t bytes = 8 * 1024 * 1024 + 4097;
        const int fd = openat(f.images, "sample", O_CREAT | O_EXCL | O_RDWR | O_CLOEXEC, 0600);
        assert(fd >= 0 && pwrite(fd, "K", 1, bytes - 1) == 1);
        const auto expected = hashImage(f.images, "sample");
        assert(expected == "e2ca646edb840a85522912fa1a0aa6a8645bc1c03749a60ca5f1716a621b7445");
        auto check = [&] {
            std::vector<uint64_t> progress;
            progress.reserve(3);
            archboot::ImageResult result;
            std::string digest;
            assert(archboot::hashRegularFile(fd, bytes, &digest, &result, "image-test", -1,
                [](uint64_t done, uint64_t total, void* value) noexcept {
                    assert(total == bytes);
                    static_cast<std::vector<uint64_t>*>(value)->push_back(done);
                }, &progress, archboot::HashRead::WholeImage));
            good(result);
            assert(progress == std::vector<uint64_t>({0, 8 * 1024 * 1024, bytes}));
            assert(lseek(fd, 0, SEEK_CUR) == 0);
            return digest;
        };
        assert(check() == expected);
        assert(pwrite(fd, "L", 1, bytes - 1) == 1);
        const auto changed = check();
        assert(changed != expected && changed == hashImage(f.images, "sample"));
        assert(close(fd) == 0);
        ++passed;
    }
    {
        Fixture f(base, "normal"); f.old(); auto s = f.store(); archboot::InstallationJournal j;
        good(s.begin("reinstall", kNew, kOld, kBuild, kBytes, &j)); f.fill(s, j); good(s.commit(&j));
        assert(f.marker().find(kNew) != std::string::npos);
        good(s.begin("remove", kRemove, kNew, "", 0, &j)); good(s.commit(&j));
        assert(f.marker().empty()); ++passed;
    }
    for (const char* phase : {"old-renamed", "old-synced", "old-recorded", "new-renamed", "new-synced",
                              "new-recorded", "cleanup-recorded", "namespace-complete"}) {
        Fixture f(base, phase); f.old(); auto s = f.store(); archboot::InstallationJournal j;
        good(s.begin("reinstall", kNew, kOld, kBuild, kBytes, &j)); f.fill(s, j);
        Stop stop{phase}; s.setCheckpoint(Stop::callback, &stop);
        assert(!s.commit(&j).ok() && stop.hit);
        auto recovered = f.store(); j = f.read(); good(recovered.recover(&j));
        assert(!archboot::InstallationStore::active(j));
        const bool published = std::string(phase).rfind("new-", 0) == 0 ||
                               std::string(phase) == "cleanup-recorded" || std::string(phase) == "namespace-complete";
        assert(f.marker().find(published ? kNew : kOld) != std::string::npos);
        assert(archboot::InstallationStore::installedId(j) == (published ? kNew : kOld)); ++passed;
    }
    for (const char* phase : {"remove-renamed", "remove-synced", "remove-deleting", "namespace-complete"}) {
        Fixture f(base, phase); f.old(); auto s = f.store(); archboot::InstallationJournal j;
        good(s.begin("remove", kRemove, kOld, "", 0, &j));
        Stop stop{phase}; s.setCheckpoint(Stop::callback, &stop);
        assert(!s.commit(&j).ok() && stop.hit);
        auto recovered = f.store(); j = f.read(); good(recovered.recover(&j));
        assert(!archboot::InstallationStore::active(j));
        assert(std::string(phase) == "namespace-complete" ? f.marker().empty() : f.marker().find(kOld) != std::string::npos);
        ++passed;
    }
    {
        Fixture f(base, "partial-cancel"); f.old(); auto s = f.store(); archboot::InstallationJournal j;
        good(s.begin("reinstall", kNew, kOld, kBuild, kBytes, &j)); int fd = -1;
        good(s.createStage(j, &fd)); assert(write(fd, "partial", 7) == 7); assert(close(fd) == 0);
        good(s.recover(&j)); assert(j.phase == "cancelled" && f.marker().find(kOld) != std::string::npos); ++passed;
    }
    {
        Fixture f(base, "active-reader"); f.old(); auto s = f.store(); archboot::InstallationJournal j;
        good(s.begin("reinstall", kNew, kOld, kBuild, kBytes, &j)); f.fill(s, j);
        const int held = openat(f.images, "rootfs.ext4", O_RDONLY | O_CLOEXEC); assert(held >= 0);
        const auto result = s.commit(&j); assert(!result.ok());
        assert(f.marker().find(kOld) != std::string::npos); assert(close(held) == 0);
        good(s.recover(&j)); ++passed;
    }
    {
        Fixture f(base, "changed-inode"); f.old(); auto s = f.store(); archboot::InstallationJournal j;
        good(s.begin("reinstall", kNew, kOld, kBuild, kBytes, &j)); f.fill(s, j);
        Stop stop{"old-renamed"}; s.setCheckpoint(Stop::callback, &stop); assert(!s.commit(&j).ok());
        const auto backup = f.path / "images" / ("b" + std::string(kNew).substr(0, 14));
        const auto temporary = f.path / "reconstructed-after-remount.ext4";
        fs::copy_file(backup, temporary); fs::remove(backup); fs::rename(temporary, backup);
        auto recovered = f.store(); j = f.read(); good(recovered.recover(&j));
        assert(f.marker().find(kOld) != std::string::npos); ++passed;
    }
    {
        Fixture f(base, "wrong-volume-record"); f.old();
        archboot::InstallationStore other(f.images, f.state, kVolume, "ffffffffffffffffffffffffffffffff", kUuid);
        archboot::InstallationJournal j; bool exists = false;
        assert(!other.read(&j, &exists).ok()); assert(f.marker().find(kOld) != std::string::npos); ++passed;
    }
    {
        Fixture f(base, "unmanaged-root"); fs::copy_file(templateImage, f.path / "images/rootfs.ext4");
        auto s = f.store(); archboot::InstallationJournal j;
        assert(!s.begin("install", kNew, "", kBuild, kBytes, &j).ok());
        assert(fs::file_size(f.path / "images/rootfs.ext4") == kBytes); ++passed;
    }
    {
        Fixture f(base, "foreign-backup"); f.old(); auto s = f.store(); archboot::InstallationJournal j;
        good(s.begin("reinstall", kNew, kOld, kBuild, kBytes, &j)); f.fill(s, j);
        const auto backup = f.path / "images" / ("b" + std::string(kNew).substr(0, 14));
        std::ofstream(backup) << "unrelated file";
        assert(!s.commit(&j).ok()); assert(f.marker().find(kOld) != std::string::npos);
        assert(fs::file_size(backup) == 14); ++passed;
    }
    {
        Fixture f(base, "concurrent-open"); f.old(); auto s = f.store(); archboot::InstallationJournal j;
        good(s.begin("reinstall", kNew, kOld, kBuild, kBytes, &j)); f.fill(s, j);
        struct OpenRace {
            int directory;
            bool hit = false;
            static bool callback(const char* phase, void* value) {
                auto* self = static_cast<OpenRace*>(value);
                if (std::string(phase) != "old-renamed") return true;
                self->hit = true;
                const pid_t child = fork(); assert(child >= 0);
                if (!child) {
                    const std::string backup = "b" + std::string(kNew).substr(0, 14);
                    const int fd = openat(self->directory, backup.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
                    _exit(fd < 0 && (errno == EAGAIN || errno == EWOULDBLOCK) ? 0 : 2);
                }
                int status = 0;
                pid_t joined;
                do { joined = waitpid(child, &status, 0); } while (joined < 0 && errno == EINTR);
                assert(joined == child && WIFEXITED(status) && WEXITSTATUS(status) == 0);
                return true;
            }
        } race{f.images};
        s.setCheckpoint(OpenRace::callback, &race);
        assert(!s.commit(&j).ok() && race.hit);
        auto recovered = f.store(); j = f.read(); good(recovered.recover(&j));
        assert(f.marker().find(kOld) != std::string::npos); ++passed;
    }
    {
        Fixture f(base, "symlink-root");
        fs::create_symlink(templateImage, f.path / "images/rootfs.ext4");
        auto s = f.store(); archboot::InstallationJournal j;
        assert(!s.begin("install", kNew, "", kBuild, kBytes, &j).ok());
        assert(fs::is_symlink(f.path / "images/rootfs.ext4")); ++passed;
    }
    {
        Fixture f(base, "stale-confirmation"); f.old(); auto s = f.store(); archboot::InstallationJournal j;
        assert(!s.begin("reinstall", kNew, kNew, kBuild, kBytes, &j).ok());
        assert(f.read().phase == "complete" && f.marker().find(kOld) != std::string::npos); ++passed;
    }
    if (argc >= 4) {
        {
            Fixture f(base, "clone-byte-identity"); f.old(); auto s = f.store();
            const auto original = hashImage(f.images);
            const int target = openat(f.images, "support-clone", O_CREAT | O_EXCL | O_RDWR | O_CLOEXEC, 0600);
            assert(target >= 0);
            std::string source;
            good(s.cloneCurrent(target, kOld, supportPackages(), &source));
            assert(source == original && hashImage(f.images, "support-clone") == original);
            assert(close(target) == 0);
            // The clone still belongs to the original installation. Only the
            // verified guest package transaction may advance its owner marker.
            assert(f.marker().find(kOld) != std::string::npos);
            ++passed;
        }
        {
            Fixture f(base, "clone-deferred-readback"); f.old(); auto s = f.store();
            const auto original = hashImage(f.images);
            const int target = openat(f.images, "support-clone", O_CREAT | O_EXCL | O_RDWR | O_CLOEXEC, 0600);
            assert(target >= 0);
            const auto copyOnly = [](uint64_t, uint64_t, bool verifying, void*) noexcept {
                return !verifying;
            };
            std::string source;
            good(s.cloneCurrent(target, kOld, supportPackages(), &source, copyOnly, nullptr,
                                nullptr, archboot::InstallationStore::CloneReadback::VerifyBeforeMaintenanceWrites));
            assert(source == original && hashImage(f.images, "support-clone") == original);
            assert(close(target) == 0 && hashImage(f.images) == original);
            assert(f.read().phase == "complete" && f.marker().find(kOld) != std::string::npos);
            ++passed;
        }
        {
            Fixture f(base, "source-hash-commit-accepted"); f.old(); auto s = f.store();
            const auto source = hashImage(f.images);
            archboot::InstallationJournal j;
            good(s.begin("reinstall", kNew, kOld, kBuild, kBytes, &j));
            f.fill(s, j);
            good(s.commit(&j, source));
            assert(f.marker().find(kNew) != std::string::npos);
            ++passed;
        }
        for (const bool verify : {false, true}) {
            Fixture f(base, verify ? "clone-cancel-verify" : "clone-cancel-copy"); f.old();
            auto s = f.store(); const auto before = hashImage(f.images);
            const int target = openat(f.images, "support-clone", O_CREAT | O_EXCL | O_RDWR | O_CLOEXEC, 0600);
            assert(target >= 0);
            struct Cancel {
                bool verify;
                static bool progress(uint64_t done, uint64_t, bool verifying, void* value) noexcept {
                    return !(verifying == static_cast<Cancel*>(value)->verify && done >= 262144);
                }
            } cancel{verify};
            std::string hash = "unchanged";
            const auto result = s.cloneCurrent(target, kOld, supportPackages(), &hash, Cancel::progress, &cancel);
            assert(!result.ok() && hash == "unchanged" && hashImage(f.images) == before);
            assert(close(target) == 0);
            assert(f.read().phase == "complete" && f.marker().find(kOld) != std::string::npos);
            ++passed;
        }
        {
            Fixture f(base, "clone-wrong-source-payload"); f.old(); auto s = f.store();
            const auto before = hashImage(f.images);
            const int target = openat(f.images, "support-clone", O_CREAT | O_EXCL | O_RDWR | O_CLOEXEC, 0600);
            assert(target >= 0);
            auto packages = supportPackages(); packages[0].files.begin()->second.sha256 = std::string(64, '0');
            std::string hash = "unchanged";
            assert(!s.cloneCurrent(target, kOld, packages, &hash).ok());
            struct stat st{}; assert(fstat(target, &st) == 0 && st.st_size == 0);
            assert(hash == "unchanged" && hashImage(f.images) == before && close(target) == 0);
            ++passed;
        }
        {
            Fixture f(base, "clone-active-reader"); f.old(); auto s = f.store();
            const auto before = hashImage(f.images);
            const int target = openat(f.images, "support-clone", O_CREAT | O_EXCL | O_RDWR | O_CLOEXEC, 0600);
            const int held = openat(f.images, "rootfs.ext4", O_RDONLY | O_CLOEXEC);
            assert(target >= 0 && held >= 0);
            std::string hash;
            assert(!s.cloneCurrent(target, kOld, supportPackages(), &hash).ok());
            assert(close(held) == 0 && close(target) == 0 && hashImage(f.images) == before);
            ++passed;
        }
        {
            Fixture f(base, "intervening-root-change"); f.old(); auto s = f.store();
            archboot::InstallationJournal j;
            good(s.begin("reinstall", kNew, kOld, kBuild, kBytes, &j)); f.fill(s, j);
            const auto before = hashImage(f.images);
            const int root = openat(f.images, "rootfs.ext4", O_RDWR | O_NOFOLLOW | O_CLOEXEC);
            assert(root >= 0);
            unsigned char byte = 0;
            assert(pread(root, &byte, 1, static_cast<off_t>(kBytes - 1)) == 1);
            byte ^= 0x5a;
            assert(pwrite(root, &byte, 1, static_cast<off_t>(kBytes - 1)) == 1);
            assert(fsync(root) == 0 && close(root) == 0);
            const auto after = hashImage(f.images);
            assert(before != after && !s.commit(&j, before).ok());
            assert(hashImage(f.images) == after && f.marker().find(kOld) != std::string::npos);
            auto recovered = f.store(); j = f.read(); good(recovered.recover(&j));
            assert(f.marker().find(kOld) != std::string::npos && hashImage(f.images) == after);
            ++passed;
        }
        {
            Fixture f(base, "durable-support-clone"); f.old();
            assert(chmod((f.path / "state").c_str(), 0700) == 0);
            const auto original = hashImage(f.images);
            archboot::SupportManifest manifest;
            manifest.id = "support-test"; manifest.rootUuid = kUuid;
            manifest.kernelImage = std::string(64, 'd');
            manifest.packages = supportPackages();
            archboot::SupportSource source;
            source.imageBuild = kBuild; source.releaseKernelImage = std::string(64, 'a');
            source.moduleKernelImage = std::string(64, 'a'); source.kernelElf = std::string(40, 'b');
            source.kernelBtf = std::string(64, 'c'); source.kernelRelease = "6.12.119-tb132fu-K1";
            source.payloads = std::make_shared<const std::vector<archboot::SupportPackage>>(supportPackages());
            // The field failure used a migrated R8 installation in source row 21.
            constexpr uint32_t r8MigratedSource = 21;
            static_assert(r8MigratedSource < archboot::kMaxSupportSources);
            manifest.sources.resize(archboot::kMaxSupportSources);
            manifest.sources[r8MigratedSource] = source;
            archboot::SupportUpdateStore update(f.images, f.state, kVolume, kCard, kUuid);
            archboot::SupportUpdateJournal journal, observed;
            bool exists = true;
            good(update.read(&observed, &exists)); assert(!exists);
            auto oversized = manifest;
            oversized.sources.push_back(source);
            assert(!update.begin(oversized, std::string(64, 'e'), archboot::kMaxSupportSources,
                                 kNew, kOld, &journal).ok());
            good(update.read(&observed, &exists)); assert(!exists);
            good(update.begin(manifest, std::string(64, 'e'), r8MigratedSource, kNew, kOld, &journal));
            assert(journal.phase == "copying" && archboot::SupportUpdateStore::active(journal));
            good(update.copy(&journal, manifest));
            assert(journal.phase == "prepared" && journal.originalSha256 == original);
            assert(hashImage(f.images, archboot::SupportUpdateStore::stagingName(journal).c_str()) == original);
            good(update.requested(&journal));
            good(update.read(&observed, &exists));
            assert(exists && observed.phase == "requested" && observed.parentId == kOld);
            assert(observed.sourceIndex == r8MigratedSource);
            assert(observed.originalSha256 == original && hashImage(f.images) == original);
            archboot::SupportUpdateJournal duplicate;
            assert(!update.begin(manifest, std::string(64, 'e'), 0, kRemove, kOld, &duplicate).ok());
            auto altered = journal; altered.operation = kRemove;
            assert(!update.copy(&altered, manifest).ok() && hashImage(f.images) == original);
            archboot::SupportUpdateStore wrongCard(f.images, f.state, kVolume, std::string(32, '0'), kUuid);
            assert(!wrongCard.read(&observed, &exists).ok());
            good(update.cancel(&journal));
            assert(journal.phase == "cancelled" && !archboot::SupportUpdateStore::active(journal));
            assert(!fs::exists(f.path / "images" / archboot::SupportUpdateStore::stagingName(journal)));
            assert(hashImage(f.images) == original && f.marker().find(kOld) != std::string::npos);
            ++passed;
        }
        if (argc == 5) {
            for (const int scenario : {0, 1, 2}) {
                const bool wrongTarget = scenario == 1, changedOriginal = scenario == 2;
                Fixture f(base, wrongTarget ? "support-refuses-wrong-target" :
                    changedOriginal ? "support-refuses-changed-original" : "support-publish"); f.old();
                const auto original = hashImage(f.images);
                auto manifest = supportFixtureManifest();
                const auto sourceProfile = manifest.sources.front();
                const uint32_t sourceIndex = scenario == 0 ? archboot::kMaxSupportSources - 1 : 0;
                manifest.sources.resize(sourceIndex + 1);
                manifest.sources[sourceIndex] = sourceProfile;
                archboot::SupportUpdateStore update(f.images, f.state, kVolume, kCard, kUuid);
                archboot::SupportUpdateJournal journal;
                good(update.begin(manifest, std::string(64, 'e'), sourceIndex, kNew, kOld, &journal));
                good(update.copy(&journal, manifest)); good(update.requested(&journal));
                archboot::SupportUpdateJournal reread;
                bool journalExists = false;
                good(update.read(&reread, &journalExists));
                assert(journalExists && reread.sourceIndex == sourceIndex);
                // Materialize the separately tested guest-result fixture. The
                // actual ARM pacman/data-preservation transaction has its own
                // COW test; this exercises publication of its completed result.
                const int source = open(argv[4], O_RDONLY | O_CLOEXEC);
                const auto stageName = archboot::SupportUpdateStore::stagingName(journal);
                const int target = openat(f.images, stageName.c_str(), O_RDWR | O_NOFOLLOW | O_CLOEXEC);
                assert(source >= 0 && target >= 0);
                char buffer[262144]; off_t offset = 0;
                while (offset < static_cast<off_t>(kBytes)) {
                    const auto n = pread(source, buffer, sizeof(buffer), offset); assert(n > 0);
                    assert(pwrite(target, buffer, static_cast<size_t>(n), offset) == n); offset += n;
                }
                assert(fsync(target) == 0 && close(target) == 0 && close(source) == 0);
                struct Observed {
                    uint64_t done = 0;
                    unsigned calls = 0;
                    static void progress(uint64_t done, uint64_t total, void* pointer) noexcept {
                        auto& value = *static_cast<Observed*>(pointer);
                        assert(total == kBytes && done <= total && done >= value.done);
                        if (!value.calls) assert(done == 0);
                        value.done = done;
                        ++value.calls;
                    }
                } observed;
                if (wrongTarget) {
                    manifest.packages[0].files.begin()->second.sha256 = std::string(64, '0');
                    assert(!update.publish(&journal, manifest, Observed::progress, &observed).ok());
                    assert(observed.calls == 0);
                    assert(hashImage(f.images) == original && f.marker().find(kOld) != std::string::npos);
                    good(update.cancel(&journal));
                    assert(journal.phase == "cancelled" && hashImage(f.images) == original);
                } else if (changedOriginal) {
                    const int fd = openat(f.images, "rootfs.ext4", O_RDWR | O_CLOEXEC);
                    assert(fd >= 0);
                    unsigned char byte = 0;
                    assert(pread(fd, &byte, 1, kBytes - 1) == 1);
                    byte ^= 0x5a;
                    assert(pwrite(fd, &byte, 1, kBytes - 1) == 1);
                    assert(fsync(fd) == 0 && close(fd) == 0);
                    const auto changed = hashImage(f.images);
                    assert(changed != original);
                    const auto result = update.publish(&journal, manifest, Observed::progress, &observed);
                    assert(!result.ok() && result.count &&
                        std::string(result.failures[0].operation) == "support-original-modified");
                    assert(observed.calls >= 2 && observed.done == kBytes);
                    assert(journal.phase == "conflict" && hashImage(f.images) == changed);
                    assert(f.marker().find(kOld) != std::string::npos);
                } else {
                    good(update.publish(&journal, manifest, Observed::progress, &observed));
                    assert(observed.calls >= 2 && observed.done == kBytes);
                    assert(journal.phase == "complete" && !archboot::SupportUpdateStore::active(journal));
                    assert(f.marker().find(kNew) != std::string::npos);
                    const int fd = openat(f.images, "rootfs.ext4", O_RDONLY | O_CLOEXEC); assert(fd >= 0);
                    good(archboot::verifyImageSupportFiles(fd, kBytes, kUuid, manifest.packages));
                    assert(close(fd) == 0);
                }
                ++passed;
            }
        }
    }
    std::printf("Actual owned-image operations and interruption/clone/preservation cases: %u passed\n", passed);
}
