#pragma once

#include <audiostretch/model.hpp>

namespace audiostretch {

// Validates a request against the probed source and resolves every option into a plan.
// No I/O: the same rules apply to the CLI, the app and saved jobs.
[[nodiscard]] Result<RenderPlan> plan(const RenderRequest& request, const AudioInfo& source);

// The transform re-expressed in another time or pitch mode with the same effective ratio.
[[nodiscard]] Result<Transform> convert_time(const RenderRequest& request, const AudioInfo& source, TimeMode mode);
[[nodiscard]] Result<Transform> convert_pitch(const RenderRequest& request, const AudioInfo& source, PitchMode mode);

// Map positions: seconds round to the nearest frame, half away from zero.
[[nodiscard]] Result<std::uint64_t> parse_coordinate(std::string_view text, bool seconds, std::uint32_t sample_rate);
[[nodiscard]] Maps bind_maps(const AudioInfo& source);
[[nodiscard]] Result<void> validate_maps(const Maps& maps, const AudioInfo& source);
// Replaces the time points, or the pitch points and kind, with rows of native two-column text.
[[nodiscard]] Result<Maps> import_map(std::string_view text, MapKind kind, bool seconds, const Maps& current, const AudioInfo& source);
[[nodiscard]] std::string export_map(const Maps& maps, MapKind kind, bool seconds);
[[nodiscard]] std::string export_time_map(const std::vector<TimeAnchor>& points);
[[nodiscard]] std::string export_pitch_map(const std::vector<PitchAnchor>& points);

}
