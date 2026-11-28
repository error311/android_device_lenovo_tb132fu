#include "image_support.h"

#include <json/json.h>
#include <memory>

namespace archboot {
namespace {
bool hexadecimal(const std::string& value, size_t size) {
    return value.size() == size && value.find_first_not_of("0123456789abcdef") == std::string::npos;
}

bool document(const std::string& bytes, Json::Value* value) {
    if (bytes.empty() || bytes.size() > 65536 || bytes.find('\0') != std::string::npos) return false;
    Json::CharReaderBuilder builder;
    Json::CharReaderBuilder::strictMode(&builder.settings_);
    builder["collectComments"] = false;
    builder["stackLimit"] = 16;
    std::unique_ptr<Json::CharReader> reader(builder.newCharReader());
    std::string error;
    return reader->parse(bytes.data(), bytes.data() + bytes.size(), value, &error) &&
           value->isObject() && (*value)["version"].isInt() && (*value)["version"].asInt() == 1;
}
}  // namespace

bool imageSupportMatches(const ImageDetails& details, const std::string& kernelImage,
                         const std::string& kernelBuildId) {
    if (!hexadecimal(kernelImage, 64) || !hexadecimal(kernelBuildId, 40)) return false;
    Json::Value release, contract;
    if (!document(details.releaseDocument, &release) ||
        !document(details.kernelContractDocument, &contract)) return false;
    return release["kernel_Image_sha256"].isString() &&
           release["kernel_Image_sha256"].asString() == kernelImage &&
           release["image_profile"].isString() &&
           release["image_profile"].asString() == "clean-first-user-gnome" &&
           contract["kernel_Image_sha256"].isString() &&
           contract["kernel_Image_sha256"].asString() == kernelImage &&
           contract["ELF_build_id"].isString() &&
           contract["ELF_build_id"].asString() == kernelBuildId;
}
}  // namespace archboot
