#pragma once

#include <audiostretch/media.hpp>
#include <audiostretch/model.hpp>

#include <stop_token>

namespace audiostretch {

// The beat of a source, found from its onsets. Beats are source frames, fractional.
struct TempoAnalysis {
    std::uint32_t sample_rate = 0;
    std::uint64_t frame_count = 0;
    std::vector<double> beats;
    double bpm = 0;  // the average tempo between the first and last beat
    double slowest_bpm = 0;  // the local tempo, smoothed over two bars, at its slowest and fastest
    double fastest_bpm = 0;
    double drift = 0;  // seconds: the largest distance of a smoothed beat from an even grid
    double alignment = 0;  // share of the strongest onsets on the beats or halfway between them
    bool reliable = false;  // enough regular beats to build a steady-tempo map
    std::string summary;
};

// Decodes the source and finds its tempo and beats. Cancellation returns cancelled_message.
[[nodiscard]] Result<TempoAnalysis> analyze_tempo(const std::filesystem::path& path, std::stop_token stop = {},
    const ProgressFunction& progress = {});

// The beats, smoothed over two bars, so that drift is separated from deliberate timing.
[[nodiscard]] std::vector<double> smoothed_beats(const std::vector<double>& beats);

// A time map that moves the smoothed beats onto an even grid at the average tempo, scaled by
// `time_ratio`. The first and last beats keep their stretched positions, so the intro, the ending
// and the total duration are the same as without the map, and timing within each bar is kept.
[[nodiscard]] Result<std::vector<TimeAnchor>> steady_tempo_map(const TempoAnalysis& analysis, double time_ratio);

// Replaces the request's time map with the steady-tempo map for its plan's time ratio, sets
// transform.steady_tempo and selects the offline engine, which time maps need. Fails when the
// analysis is not reliable or the request has a pitch map.
[[nodiscard]] Result<void> apply_steady_tempo(RenderRequest& request, const AudioInfo& source, const TempoAnalysis& analysis);

}
