// Host-only tests for eligibility after maintenance. Uses the actual request serializer.
#include "support_finish.h"

#include <cassert>
#include <iostream>
#include <string>

int main() {
    using namespace archboot;
    const std::string image(64, 'a'), generation = "a99";
    const SupportUpdateJournal job{"ABCD-0123", std::string(32, '3'), std::string(32, '2'),
        std::string(32, '1'), "preview-20261127.1", 16ULL << 30, "support-20261214.1",
        std::string(64, 'c'), image, std::string(64, 'd'), 47, "requested"};
    Json::Value receipt(Json::objectValue);
    receipt["version"] = 1;
    receipt["status"] = "READY_FOR_ANDROID_VERIFICATION";
    receipt["operation"] = job.operation;
    receipt["image_bytes"] = Json::UInt64(job.bytes);
    receipt["manifest_sha256"] = job.manifestSha256;
    receipt["original_sha256"] = job.originalSha256;
    receipt["stage_sha256"] = std::string(64, 'e');
    receipt["all_guest_owners_retired"] = true;
    receipt["maintenance_display"] = Json::Value(Json::objectValue);
    unsigned accepted = 0, refused = 0;
    for (unsigned version : {1U, kSupportRequestVerifyBeforeMaintenanceWrites}) {
        SupportRequest request{image, job.manifestSha256, job.originalSha256, job.volume,
                               job.card, job.parentId, job.operation, generation, version};
        const std::string retired = supportRequestDocument(request);
        assert(!retired.empty());
        assert(supportFinishReady(job, image, generation, false, retired, receipt));
        ++accepted;
        auto reject = [&](const SupportUpdateJournal& j, const std::string& consumed,
                          const Json::Value& report, bool pending = false) {
            assert(!supportFinishReady(j, image, generation, pending, consumed, report));
            ++refused;
        };
        reject(job, retired, receipt, true);
        for (const auto& phase : {"copying", "prepared", "handoff", "complete", "cancelled", "conflict"}) {
            auto j = job;
            j.phase = phase;
            reject(j, retired, receipt);
        }
        for (const auto& field : {&SupportUpdateJournal::volume, &SupportUpdateJournal::card,
                 &SupportUpdateJournal::operation, &SupportUpdateJournal::parentId,
                 &SupportUpdateJournal::originalSha256, &SupportUpdateJournal::manifestSha256,
                 &SupportUpdateJournal::targetImage}) {
            auto other = job;
            (other.*field)[0] = '0';
            reject(other, retired, receipt);
        }
        request.generation = "changed";
        reject(job, supportRequestDocument(request), receipt);
        reject(job, "", receipt);
        reject(job, retired + "extra", receipt);
        reject(job, retired, Json::Value(Json::arrayValue));
        for (const auto& field : receipt.getMemberNames()) {
            if (field == "maintenance_display") continue;
            auto missing = receipt;
            missing.removeMember(field);
            reject(job, retired, missing);
            auto wrongType = receipt;
            wrongType[field] = Json::Value(Json::arrayValue);
            reject(job, retired, wrongType);
        }
        auto replace = [&](const char* field, const Json::Value& value) {
            auto other = receipt;
            other[field] = value;
            reject(job, retired, other);
        };
        replace("version", 2);
        replace("version", 1.0);
        replace("image_bytes", double(job.bytes));
        replace("image_bytes", Json::UInt64(job.bytes - 1));
        replace("all_guest_owners_retired", false);
        replace("all_guest_owners_retired", 1);
        replace("status", "FAILED_ORIGINAL_RETAINED");
        replace("status", "IN_PROGRESS");
        replace("stage_sha256", std::string(63, 'e'));
        replace("stage_sha256", std::string(64, 'g'));
        replace("operation", std::string(32, 'b'));
        replace("original_sha256", job.manifestSha256);
        replace("manifest_sha256", job.originalSha256);
    }
    std::cout << "Ready receipts accepted " << accepted << ", stale or incomplete cases rejected " << refused << '\n';
}
