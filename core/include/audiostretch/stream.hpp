#pragma once

#include <audiostretch/media.hpp>
#include <audiostretch/model.hpp>

#include <memory>

namespace audiostretch {

// From `source_frame` onward, until the next segment: the local time ratio and frequency ratio.
struct StreamSegment {
    std::uint64_t source_frame = 0;
    double time_ratio = 1;
    double frequency_ratio = 1;
    friend bool operator==(const StreamSegment&, const StreamSegment&) = default;
};

struct StreamSettings {
    bool original = false;  // play the source unchanged
    std::vector<StreamSegment> segments { StreamSegment {} };  // sorted; the first starts at frame 0
    bool preserve_formants = false;
    bool pitch_hq = false;
    bool short_window = false;
    bool centre_focus = false;
    friend bool operator==(const StreamSettings&, const StreamSettings&) = default;
};

// The plan's ratios as segments: constant, or following its time and pitch maps.
[[nodiscard]] std::vector<StreamSegment> stream_segments(const RenderPlan& plan);

// Stretches a source as it plays, with the Rubber Band R3 real-time engine, for previews. Ratios and
// formant preservation change without interruption; switching to the original or changing the window
// or channel handling restarts at the current position. Sources above 48 kHz are converted to 44.1 or
// 48 kHz first, so the preview keeps up in real time; positions and segments are always in source
// frames. Not thread-safe; one stream per thread.
class StretchStream {
public:
    [[nodiscard]] static Result<StretchStream> open(const std::filesystem::path& path, StreamSettings settings);

    StretchStream(StretchStream&&) noexcept;
    StretchStream& operator=(StretchStream&&) noexcept;
    ~StretchStream();

    // The rate of the produced audio, which is the source rate up to 48 kHz.
    [[nodiscard]] std::uint32_t sample_rate() const noexcept;
    [[nodiscard]] std::uint32_t channels() const noexcept;
    // The source's own rate, the unit of positions and segments.
    [[nodiscard]] std::uint32_t source_rate() const noexcept;

    // Applies new settings from the next produce(). Returns true when the output restarts, so it does
    // not continue smoothly from what was produced before.
    bool configure(StreamSettings settings);
    // Continues from source frame `frame`, with a short fade-in.
    [[nodiscard]] Result<void> seek(std::uint64_t frame);
    // Fills `interleaved` with up to `frames` frames, fewer only at the end of the source.
    [[nodiscard]] Result<std::size_t> produce(float* interleaved, std::size_t frames);
    // The source frame that the next produced frame corresponds to. Exact for the original; while
    // stretching it follows the output divided by the local time ratio.
    [[nodiscard]] double source_position() const noexcept;
    // Source frames advanced per output frame at the current position.
    [[nodiscard]] double speed() const noexcept;

private:
    struct State;
    explicit StretchStream(std::unique_ptr<State> state);
    std::unique_ptr<State> state_;
};

}
