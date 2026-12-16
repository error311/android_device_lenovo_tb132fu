#pragma once

#include "installation_store.h"
#include "support_manifest.h"
#include "support_delta.h"

namespace archboot {
struct SupportUpdateJournal {
    std::string volume;
    std::string card;
    std::string operation;
    std::string parentId;
    std::string imageBuild;
    uint64_t bytes = 0;
    std::string supportId;
    std::string manifestSha256;
    std::string targetImage;
    std::string originalSha256;
    uint32_t sourceIndex = 0;
    std::string phase;
    bool snapshot = false;
    std::string sourceAnchor = {};
    std::string stageSha256 = {};
    std::string undoSha256 = {};
    bool hasRecovery() const { return snapshot && !undoSha256.empty(); }
};

// A copied image initially retains its parent's installation marker. Keep its
// lifecycle separate from the existing install/reinstall namespace journal.
class SupportUpdateStore {
    int images_, private_;
    std::string volume_, card_, uuid_;
public:
    SupportUpdateStore(int images, int privateState, std::string volume,
                       std::string card, std::string rootUuid);
    ImageResult read(SupportUpdateJournal* journal, bool* exists) const;
    static bool snapshotFits(int directory, uint64_t bytes);
    ImageResult releasePayloads(const SupportUpdateJournal& journal, const SupportManifest& manifest,
                                int update, int packages, int downloads, const snapshot::Proof* changes) const;
    using SnapshotProgress = void (*)(const char*, uint64_t, uint64_t, void*) noexcept;
    ImageResult finishSnapshot(SupportUpdateJournal* journal, const SupportManifest* manifest,
                               int update, const snapshot::Proof* proof, bool cancel,
                               SnapshotProgress progress = nullptr, void* context = nullptr) const;
    void setCheckpoint(InstallationStore::Checkpoint callback, void* context) {
        checkpoint_ = callback;
        context_ = context;
    }
    ImageResult begin(const SupportManifest& manifest, const std::string& manifestSha256,
                       uint32_t sourceIndex, const std::string& operation,
                       const std::string& expectedInstalledId,
                       SupportUpdateJournal* journal, bool snapshot = false) const;
    ImageResult copy(SupportUpdateJournal* journal, const SupportManifest& manifest,
                      InstallationStore::CloneProgress progress = nullptr,
                      void* context = nullptr,
                      InstallationStore::CloneReadback readback =
                          InstallationStore::CloneReadback::VerifyNow) const;
    ImageResult requested(SupportUpdateJournal* journal) const;
    ImageResult publish(SupportUpdateJournal* journal, const SupportManifest& manifest,
                        HashProgress progress = nullptr, void* progressContext = nullptr) const;
    ImageResult cancel(SupportUpdateJournal* journal) const;
    static bool active(const SupportUpdateJournal& journal);
    static std::string stagingName(const SupportUpdateJournal& journal);
private:
    InstallationStore::Checkpoint checkpoint_ = nullptr;
    void* context_ = nullptr;
    bool admitted(const SupportUpdateJournal& journal) const;
    bool save(const SupportUpdateJournal& journal, ImageResult* errors) const;
};
}  // namespace archboot
