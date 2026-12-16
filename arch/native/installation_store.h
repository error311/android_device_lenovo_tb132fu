#pragma once

#include "image_filesystem.h"

#include <cstdint>
#include <string>

namespace archboot {
struct SupportSource;
struct InstallationJournal {
    std::string volume;
    std::string card;
    std::string operation;
    std::string kind;  // install, reinstall, remove
    std::string phase;
    std::string oldId;
    std::string oldBuild;
    uint64_t oldBytes = 0;
    std::string newBuild;
    uint64_t newBytes = 0;
};

// Directory descriptors are admitted, writable directory handles held by the
// service: one exact removable-SD image directory and one root-private per-card
// journal directory. No path supplied by the app is interpreted here.
class InstallationStore {
    int images_;
    int private_;
    std::string volume_, card_, uuid_;
public:
    InstallationStore(int images, int privateState, std::string volume,
                      std::string card, std::string rootUuid);
    ImageResult read(InstallationJournal* journal, bool* exists) const;
    ImageResult begin(const std::string& kind, const std::string& operation,
                      const std::string& expectedInstalledId, const std::string& build,
                      uint64_t bytes, InstallationJournal* journal) const;
    // New file ownership transfers to the caller. On error no descriptor is returned.
    ImageResult createStage(const InstallationJournal& journal, int* descriptor) const;
    ImageResult ready(InstallationJournal* journal) const;
    ImageResult commit(InstallationJournal* journal,
                       const std::string& expectedOriginalSha256 = {},
                       const std::vector<SupportPackage>* expectedSupport = nullptr,
                       HashProgress progress = nullptr, void* progressContext = nullptr) const;
    ImageResult recover(InstallationJournal* journal) const;
    // Copy only the admitted current managed installation into a caller-owned
    // empty sibling. The canonical root is held under an exclusive lease.
    enum class CloneReadback { VerifyNow, VerifyBeforeMaintenanceWrites };
    using CloneProgress = bool (*)(uint64_t done, uint64_t total, bool verifying, void* context) noexcept;
    ImageResult cloneCurrent(int targetDescriptor, const std::string& installedId,
                             const std::vector<SupportPackage>& sourcePackages,
                             std::string* originalSha256,
                             CloneProgress progress = nullptr, void* context = nullptr,
                             const SupportSource* qualifiedSource = nullptr,
                             CloneReadback readback = CloneReadback::VerifyNow) const;
    // Tests inject an interruption after a successful operation, never fake IO success.
    using Checkpoint = bool (*)(const char* operation, void* context);
    void setCheckpoint(Checkpoint callback, void* context) { checkpoint_ = callback; context_ = context; }
    static std::string stagingName(const InstallationJournal& journal);
    static bool active(const InstallationJournal& journal);
    static std::string installedId(const InstallationJournal& journal);
private:
    friend class SupportUpdateStore;
    Checkpoint checkpoint_ = nullptr;
    void* context_ = nullptr;
    bool admitted(const InstallationJournal& journal) const;
    bool checkpoint(const char* operation, ImageResult* result) const;
    bool save(const InstallationJournal& journal, ImageResult* result) const;
};
}  // namespace archboot
