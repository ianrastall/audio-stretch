#include <audiostretch/loudness.hpp>

#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>

namespace audiostretch {

LoudnessMeter::LoudnessMeter(std::uint32_t sample_rate, std::uint32_t channels)
    : channels_(std::max<std::uint32_t>(1, channels))
    , segment_frames_(std::max<std::size_t>(1, static_cast<std::size_t>(std::lround(sample_rate / 10.0))))
    , shelf_state_(channels_)
    , highpass_state_(channels_)
    , weights_(channels_, 1.0)
    , segment_sum_(channels_, 0.0)
{
    // The K-weighting filters of BS.1770, designed for this rate as libebur128 does.
    const double rate = std::max<double>(1, sample_rate);
    {
        const double f0 = 1681.974450955533;
        const double gain = 3.999843853973347;
        const double q = 0.7071752369554196;
        const double k = std::tan(std::numbers::pi * f0 / rate);
        const double vh = std::pow(10.0, gain / 20.0);
        const double vb = std::pow(vh, 0.4996667741545416);
        const double a0 = 1.0 + k / q + k * k;
        shelf_.b0 = (vh + vb * k / q + k * k) / a0;
        shelf_.b1 = 2.0 * (k * k - vh) / a0;
        shelf_.b2 = (vh - vb * k / q + k * k) / a0;
        shelf_.a1 = 2.0 * (k * k - 1.0) / a0;
        shelf_.a2 = (1.0 - k / q + k * k) / a0;
    }
    {
        const double f0 = 38.13547087602444;
        const double q = 0.5003270373238773;
        const double k = std::tan(std::numbers::pi * f0 / rate);
        const double a0 = 1.0 + k / q + k * k;
        highpass_.b0 = 1.0;
        highpass_.b1 = -2.0;
        highpass_.b2 = 1.0;
        highpass_.a1 = 2.0 * (k * k - 1.0) / a0;
        highpass_.a2 = (1.0 - k / q + k * k) / a0;
    }
    if (channels_ == 6) {
        weights_[3] = 0.0;
        weights_[4] = 1.41;
        weights_[5] = 1.41;
    }
}

void LoudnessMeter::add(const float* interleaved, std::size_t frames)
{
    const auto run = [](const Biquad& f, State& s, double x) {
        const double y = f.b0 * x + f.b1 * s.x1 + f.b2 * s.x2 - f.a1 * s.y1 - f.a2 * s.y2;
        s.x2 = s.x1;
        s.x1 = x;
        s.y2 = s.y1;
        s.y1 = y;
        return y;
    };
    for (std::size_t i = 0; i < frames; ++i) {
        for (std::uint32_t c = 0; c < channels_; ++c) {
            const double x = interleaved[i * channels_ + c];
            peak_ = std::max(peak_, std::abs(x));
            const double y = run(highpass_, highpass_state_[c], run(shelf_, shelf_state_[c], x));
            segment_sum_[c] += y * y;
        }
        if (++segment_fill_ == segment_frames_) {
            double weighted = 0;
            for (std::uint32_t c = 0; c < channels_; ++c) {
                weighted += weights_[c] * segment_sum_[c] / static_cast<double>(segment_frames_);
                segment_sum_[c] = 0;
            }
            segments_.push_back(weighted);
            segment_fill_ = 0;
        }
    }
}

double LoudnessMeter::integrated() const
{
    // 400 ms blocks overlapping by 75 %: four consecutive 100 ms segments.
    std::vector<double> blocks;
    for (std::size_t i = 3; i < segments_.size(); ++i) {
        blocks.push_back((segments_[i - 3] + segments_[i - 2] + segments_[i - 1] + segments_[i]) / 4.0);
    }
    const auto lufs = [](double power) { return -0.691 + 10.0 * std::log10(power); };
    const auto gated_mean = [&](double threshold) {
        double sum = 0;
        std::size_t count = 0;
        for (const double block : blocks) {
            if (block > 0 && lufs(block) > threshold) {
                sum += block;
                ++count;
            }
        }
        return count > 0 ? sum / static_cast<double>(count) : 0.0;
    };
    const double absolute = gated_mean(-70.0);
    if (absolute <= 0) {
        return std::numeric_limits<double>::quiet_NaN();
    }
    const double relative = gated_mean(lufs(absolute) - 10.0);
    return relative > 0 ? lufs(relative) : std::numeric_limits<double>::quiet_NaN();
}

}
