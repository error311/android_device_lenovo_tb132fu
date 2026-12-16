// The removable-media result is a readiness hint. The signed manifest,
// private journal and InstallationStore checks still own publication.
#pragma once

#include "support_request.h"
#include "support_store.h"

#include <json/json.h>
#include <string>

namespace archboot {
enum class ContinueSupport { Resume, FinishOnly, Cancel };

inline bool consumedSupportMatches(const SupportUpdateJournal& journal,
                                   const std::string& generation, const std::string& retired) {
    if (retired.empty()) return false;
    SupportRequest expected{journal.targetImage, journal.manifestSha256, journal.originalSha256,
        journal.volume, journal.card, journal.parentId, journal.operation, generation};
    if (journal.snapshot) {
        expected.schemaVersion = kSupportRequestPrepareSnapshot;
        expected.originalSha256 = journal.sourceAnchor;
        return retired == supportRequestDocument(expected);
    }
    if (retired == supportRequestDocument(expected)) return true;
    expected.schemaVersion = kSupportRequestVerifyBeforeMaintenanceWrites;
    return retired == supportRequestDocument(expected);
}

inline bool snapshotProof(const SupportUpdateJournal& journal, const Json::Value& report,
                          snapshot::Proof* output) {
    if (!journal.snapshot || !report.isObject() || !report["source_anchor_sha256"].isString() ||
        report["source_anchor_sha256"].asString() != journal.sourceAnchor ||
        !report["original_sha256"].isString() || !report["stage_sha256"].isString() ||
        !report["changes_sha256"].isString()) return false;
    for (const auto* name : {"changes_bytes", "changed_blocks"})
        if ((report[name].type() != Json::uintValue && report[name].type() != Json::intValue) ||
            !report[name].isUInt64()) return false;
    const snapshot::Proof proof{report["original_sha256"].asString(), report["stage_sha256"].asString(),
        report["changes_sha256"].asString(), report["changed_blocks"].asUInt64()};
    if (!proof.valid() || proof.bytes() != report["changes_bytes"].asUInt64()) return false;
    if (output) *output = proof;
    return true;
}

inline bool supportFinishReady(const SupportUpdateJournal& journal, const std::string& image,
                               const std::string& generation, bool pending,
                               const std::string& retired, const Json::Value& report) {
    auto unsignedInteger = [](const Json::Value& value) {
        return (value.type() == Json::intValue || value.type() == Json::uintValue) && value.isUInt64();
    };
    if (pending || journal.phase != "requested" || journal.targetImage != image ||
        !consumedSupportMatches(journal, generation, retired) ||
        !report.isObject() || !unsignedInteger(report["version"]) || report["version"].asUInt64() != (journal.snapshot ? 2u : 1u) ||
        report["operation"] != journal.operation || report["status"] != "READY_FOR_ANDROID_VERIFICATION" ||
        report["manifest_sha256"] != journal.manifestSha256 ||
        (journal.snapshot ? !snapshotProof(journal, report, nullptr) :
                            report["original_sha256"] != journal.originalSha256) ||
        !unsignedInteger(report["image_bytes"]) || report["image_bytes"].asUInt64() != journal.bytes ||
        !report["all_guest_owners_retired"].isBool() || !report["all_guest_owners_retired"].asBool() ||
        !report["stage_sha256"].isString()) return false;
    const auto digest = report["stage_sha256"].asString();
    return digest.size() == 64 && digest.find_first_not_of("0123456789abcdef") == std::string::npos;
}
}  // namespace archboot
