#pragma once

#include <cstdint>
#include <expected>
#include <filesystem>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace audiostretch {

// Every fallible core operation returns a value or a message written for the person using the app.
template <typename T>
using Result = std::expected<T, std::string>;

// Frame positions and counts stay within the 32-bit range used by Rubber Band's command-line
// utility, so jobs and maps remain interchangeable with it.
inline constexpr std::uint64_t max_frame = 2147483647;

// Numeric values match the Jupiter 0.3.0 job and receipt schema.
enum class TimeMode : int { tempo_change = 0, tempo_multiplier = 1, bpm = 2, time_ratio = 3, duration = 4 };
enum class PitchMode : int { unchanged = 0, semitones = 1, cents = 2, frequency = 3 };
enum class MapKind : int { time = 0, pitch = 1, frequency = 2 };
enum class Encoding { float32, pcm24, pcm16 };
enum class Container { wav, flac };

[[nodiscard]] std::string_view to_string(Encoding encoding) noexcept;  // "float", "24", "16"
[[nodiscard]] std::optional<Encoding> parse_encoding(std::string_view text) noexcept;
// The container named by an output path's extension (.wav or .flac, any case).
[[nodiscard]] std::optional<Container> container_for(const std::filesystem::path& output);
[[nodiscard]] bool supports(Container container, Encoding encoding) noexcept;

struct AudioInfo {
    std::uint32_t sample_rate = 0;
    std::uint32_t channels = 0;
    std::uint32_t bit_depth = 0;  // 0 when the format does not record one
    std::string codec;
    std::string title;  // the title tag, UTF-8, or empty
    double duration = 0;  // frame_count / sample_rate
    bool lossy = false;
    std::uint64_t frame_count = 0;  // decoded frames, including any gapless trimming
    std::string sha256;  // lowercase hex of the file bytes
    // Integrated loudness in LUFS (BS.1770), NaN when silent or not measured, and the sample peak
    // (linear), -1 when not measured.
    double loudness = std::numeric_limits<double>::quiet_NaN();
    double peak = -1;
};

struct Transform {
    TimeMode time_mode = TimeMode::tempo_change;
    double time_value = 0;  // percent, multiplier, ratio or seconds, by mode
    double source_bpm = 0;
    double target_bpm = 0;
    PitchMode pitch_mode = PitchMode::unchanged;
    double pitch_value = 0;  // semitones, cents or a frequency ratio, by mode
    bool preserve_formants = false;
    bool realtime = false;
    bool short_window = false;
    bool pitch_hq = false;
    bool clamp = false;  // clamp clipped samples instead of restarting at reduced gain (--ignore-clipping)
    // Bring the source to loudness_target (-16 LUFS) before stretching, so the output rarely clips.
    bool normalize = false;
    std::uint32_t debug = 0;  // Rubber Band debug level 0-3
    bool diagnostic_ticks = false;  // explicit consent for level 3, which adds audible ticks
    // The time map was made by apply_steady_tempo, which moves the detected beats onto an even grid.
    bool steady_tempo = false;
};

struct TimeAnchor {
    std::uint64_t source_frame = 0;
    std::uint64_t target_frame = 0;
    friend bool operator==(const TimeAnchor&, const TimeAnchor&) = default;
};

struct PitchAnchor {
    std::uint64_t source_frame = 0;
    double value = 0;  // semitone offset (pitch map) or frequency multiplier (frequency map)
    friend bool operator==(const PitchAnchor&, const PitchAnchor&) = default;
};

// Dynamic maps, bound to the source they were made for.
struct Maps {
    std::uint32_t sample_rate = 0;
    std::uint64_t source_frames = 0;
    std::string source_sha256;
    std::vector<TimeAnchor> time_points;
    std::vector<PitchAnchor> pitch_points;
    MapKind pitch_kind = MapKind::pitch;

    [[nodiscard]] bool empty() const noexcept { return time_points.empty() && pitch_points.empty(); }
};

struct RenderRequest {
    std::filesystem::path input;
    std::filesystem::path output;
    Encoding encoding = Encoding::float32;
    bool overwrite = false;  // replacing an existing output was approved
    bool centre_focus = false;
    std::uint32_t output_rate = 0;  // sample rate of the output; 0 keeps the source rate
    Transform transform;
    Maps maps;
    std::optional<AudioInfo> source_info;  // identity recorded when the job was made
};

struct RenderPlan {
    double time_ratio = 1;  // output duration / input duration
    double frequency_ratio = 1;
    double expected_duration = 0;
    std::uint64_t output_frames = 0;
    bool realtime = false;
    std::uint32_t output_rate = 0;  // the rate the output is written at
    double input_gain = 1;  // applied to the source before stretching, from normalization
    double input_gain_db = 0;
    // The equivalent rubberband-r3 command-line options, for previews and receipts.
    std::vector<std::string> options;
    std::vector<TimeAnchor> time_map;  // normalized: implicit origin omitted, final anchor added
    std::vector<PitchAnchor> pitch_map;
    MapKind pitch_kind = MapKind::pitch;
    std::vector<std::string> warnings;
    std::string summary;
};

// Locale-independent shortest round-trip text for a double, never in exponent form.
[[nodiscard]] std::string format_number(double value);
// Parses a complete locale-independent decimal number; rejects trailing text.
[[nodiscard]] std::optional<double> parse_number(std::string_view text) noexcept;

}
