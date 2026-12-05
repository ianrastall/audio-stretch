#pragma once

#include <audiostretch/model.hpp>

#include <nlohmann/json.hpp>

namespace audiostretch::json_io {

using Json = nlohmann::ordered_json;

[[nodiscard]] std::string utf8(const std::filesystem::path& path);
[[nodiscard]] std::filesystem::path path_from_utf8(const std::string& text);

[[nodiscard]] Json to_json(const AudioInfo& info);
[[nodiscard]] Json to_json(const Transform& transform);
[[nodiscard]] Json to_json(const Maps& maps);
[[nodiscard]] Json to_json(const RenderRequest& request);  // the job form: overwrite false
[[nodiscard]] Json to_json(const RenderPlan& plan);

[[nodiscard]] Result<AudioInfo> info_from_json(const Json& json);
[[nodiscard]] Result<RenderRequest> request_from_json(const Json& json);

}
