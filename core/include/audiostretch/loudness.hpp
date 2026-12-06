#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace audiostretch {

// The level AudioStretch brings a source to before stretching, when asked to.
inline constexpr double loudness_target = -16.0;  // LUFS
// Raising a quiet source stops where its sample peak would pass this level.
inline constexpr double normalize_peak_ceiling = -1.0;  // dBFS

// Integrated loudness (ITU-R BS.1770-4, EBU R128 gating) and sample peak of interleaved audio.
// Channels 4 and 5 of six-channel audio count as surrounds and channel 3 as LFE; every other
// channel has weight 1.
class LoudnessMeter {
public:
    LoudnessMeter(std::uint32_t sample_rate, std::uint32_t channels);

    void add(const float* interleaved, std::size_t frames);

    // LUFS, or NaN when nothing passed the absolute gate (silence, or under 400 ms of audio).
    [[nodiscard]] double integrated() const;
    // The largest absolute sample value.
    [[nodiscard]] double peak() const noexcept { return peak_; }

private:
    struct Biquad {
        double b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0;
    };
    struct State {
        double x1 = 0, x2 = 0, y1 = 0, y2 = 0;
    };

    std::uint32_t channels_;
    std::size_t segment_frames_;  // 100 ms
    Biquad shelf_;
    Biquad highpass_;
    std::vector<State> shelf_state_;
    std::vector<State> highpass_state_;
    std::vector<double> weights_;
    std::vector<double> segment_sum_;  // per channel, weighted mean square of the current segment
    std::size_t segment_fill_ = 0;
    std::vector<double> segments_;  // weighted mean square of each complete 100 ms segment
    double peak_ = 0;
};

}
