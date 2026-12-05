#include <audiostretch/tempo.hpp>

#include <audiostretch/transform.hpp>

extern "C" {
#include <libavutil/mem.h>
#include <libavutil/tx.h>
}

#include <algorithm>
#include <cmath>
#include <format>
#include <numbers>
#include <numeric>

// Beat tracking after D. P. W. Ellis, "Beat Tracking by Dynamic Programming" (2007): an onset
// envelope from log band-energy flux, a tempo from its weighted autocorrelation, and the beat
// sequence that best balances onset strength against a steady period.

namespace audiostretch {

namespace {

constexpr double lowest_bpm = 50;
constexpr double highest_bpm = 220;
constexpr double preferred_bpm = 120;
constexpr double tightness = 100;
constexpr int band_count = 40;
constexpr std::ptrdiff_t smoothing_reach = 4;  // beats either side: two bars of 4/4
constexpr std::size_t minimum_beats = 16;
constexpr double minimum_periodicity = 0.12;
constexpr double maximum_tempo_span = 1.35;  // fastest / slowest local tempo
constexpr double minimum_alignment = 0.55;  // chance is about 0.4

std::unexpected<std::string> fail(std::string message)
{
    return std::unexpected(std::move(message));
}

struct Transformer {
    AVTXContext* context = nullptr;
    av_tx_fn function = nullptr;
    Transformer() = default;
    Transformer(const Transformer&) = delete;
    Transformer& operator=(const Transformer&) = delete;
    ~Transformer() { av_tx_uninit(&context); }
};

struct Envelope {
    std::vector<double> onset;  // one value per hop, zero mean and unit deviation
    std::size_t hop = 0;
    std::size_t window = 0;
    std::uint32_t sample_rate = 0;
    std::uint64_t frames = 0;
    // The source frame at the centre of hop `index`.
    [[nodiscard]] double frame_of(double index) const { return index * static_cast<double>(hop) + static_cast<double>(window) / 2; }
};

Result<Envelope> onset_envelope(const std::filesystem::path& path, std::stop_token stop, const ProgressFunction& progress)
{
    auto reader = AudioReader::open(path);
    if (!reader) {
        return fail(reader.error());
    }
    Envelope result;
    result.sample_rate = reader->sample_rate();
    const std::uint32_t channels = reader->channels();
    std::size_t window = 512;
    while (static_cast<double>(window) < result.sample_rate * 0.040) {
        window *= 2;
    }
    const std::size_t hop = window / 8;
    result.window = window;
    result.hop = hop;

    Transformer fft;
    float scale = 1.0f;
    if (av_tx_init(&fft.context, &fft.function, AV_TX_FLOAT_RDFT, 0, static_cast<int>(window), &scale, AV_TX_UNALIGNED) < 0) {
        return fail("Cannot prepare the tempo analysis.");
    }
    std::vector<float> hann(window);
    for (std::size_t i = 0; i < window; ++i) {
        hann[i] = static_cast<float>(0.5 - 0.5 * std::cos(2 * std::numbers::pi * static_cast<double>(i) / static_cast<double>(window)));
    }
    // Normalized so a full-scale sine has magnitude 1 in its bin.
    const double magnitude_scale = 4.0 / static_cast<double>(window);

    // Log-spaced bands from 30 Hz to 11 kHz, each at least one bin wide.
    const double nyquist = result.sample_rate / 2.0;
    const double top = std::min(11000.0, nyquist * 0.95);
    const auto bin_of = [&](double hz) {
        return static_cast<std::size_t>(std::lround(hz / nyquist * static_cast<double>(window / 2)));
    };
    std::vector<std::size_t> edges;
    for (int band = 0; band <= band_count; ++band) {
        const double hz = 30.0 * std::pow(top / 30.0, static_cast<double>(band) / band_count);
        const std::size_t bin = std::clamp<std::size_t>(bin_of(hz), 1, window / 2);
        if (edges.empty() || bin > edges.back()) {
            edges.push_back(bin);
        }
    }

    std::vector<float> mono(window, 0.0f);
    std::vector<float> frame(window);
    std::vector<float> spectrum(window + 2);
    std::vector<float> block(hop * channels);
    // Each band's level is compared with the loudest of it and its neighbours two hops earlier
    // (SuperFlux, Böck and Widmer 2013), so vibrato and slides do not read as onsets.
    constexpr std::size_t lag = 2;
    const std::size_t bands = edges.size() - 1;
    std::vector<std::vector<double>> history(lag, std::vector<double>(bands, -90.0));  // oldest first
    std::vector<double> levels(bands);
    std::vector<double> flux;
    const double estimated = std::max(1.0, reader->estimated_duration() * result.sample_rate);
    std::size_t filled = 0;
    std::uint64_t read_total = 0;
    int last_percent = -1;
    while (true) {
        if (stop.stop_requested()) {
            return fail(std::string(cancelled_message));
        }
        const auto count = reader->read(block.data(), hop);
        if (!count) {
            return fail(count.error());
        }
        if (*count == 0) {
            break;
        }
        read_total += *count;
        // Shift the analysis window by one hop and append the new frames as mono.
        std::move(mono.begin() + static_cast<std::ptrdiff_t>(hop), mono.end(), mono.begin());
        for (std::size_t i = 0; i < hop; ++i) {
            float sum = 0;
            if (i < *count) {
                for (std::uint32_t c = 0; c < channels; ++c) {
                    sum += block[i * channels + c];
                }
            }
            mono[window - hop + i] = sum / static_cast<float>(channels);
        }
        filled += hop;
        if (filled < window) {
            continue;
        }
        for (std::size_t i = 0; i < window; ++i) {
            frame[i] = mono[i] * hann[i];
        }
        fft.function(fft.context, spectrum.data(), frame.data(), sizeof(float));
        for (std::size_t band = 0; band < bands; ++band) {
            double energy = 0;
            for (std::size_t bin = edges[band]; bin < edges[band + 1]; ++bin) {
                const double re = spectrum[2 * bin] * magnitude_scale;
                const double im = spectrum[2 * bin + 1] * magnitude_scale;
                energy += re * re + im * im;
            }
            levels[band] = std::max(-90.0, 10 * std::log10(energy + 1e-12));
        }
        const std::vector<double>& earlier = history.front();
        double sum = 0;
        for (std::size_t band = 0; band < bands; ++band) {
            double reference = earlier[band];
            if (band > 0) {
                reference = std::max(reference, earlier[band - 1]);
            }
            if (band + 1 < bands) {
                reference = std::max(reference, earlier[band + 1]);
            }
            sum += std::max(0.0, levels[band] - reference);
        }
        std::rotate(history.begin(), history.begin() + 1, history.end());
        history.back() = levels;
        flux.push_back(sum / static_cast<double>(bands));
        if (progress) {
            const int percent = static_cast<int>(std::min(1.0, static_cast<double>(read_total) / estimated) * 100);
            if (percent != last_percent) {
                last_percent = percent;
                progress(percent / 100.0);
            }
        }
    }
    result.frames = read_total;
    if (flux.size() < 8) {
        result.onset = std::move(flux);
        return result;
    }
    std::fill_n(flux.begin(), lag, 0.0);  // the first frames compare against silence

    // Remove the slowly varying level (a one-second moving average), then normalize.
    const auto reach = static_cast<std::ptrdiff_t>(std::lround(result.sample_rate / static_cast<double>(hop) / 2));
    std::vector<double> prefix(flux.size() + 1, 0.0);
    std::partial_sum(flux.begin(), flux.end(), prefix.begin() + 1);
    result.onset.resize(flux.size());
    const auto size = static_cast<std::ptrdiff_t>(flux.size());
    for (std::ptrdiff_t i = 0; i < size; ++i) {
        const std::ptrdiff_t from = std::max<std::ptrdiff_t>(0, i - reach);
        const std::ptrdiff_t to = std::min(size, i + reach + 1);
        const double mean = (prefix[static_cast<std::size_t>(to)] - prefix[static_cast<std::size_t>(from)]) / static_cast<double>(to - from);
        result.onset[static_cast<std::size_t>(i)] = flux[static_cast<std::size_t>(i)] - mean;
    }
    double variance = 0;
    for (const double value : result.onset) {
        variance += value * value;
    }
    const double deviation = std::sqrt(variance / static_cast<double>(result.onset.size()));
    if (deviation > 1e-9) {
        for (double& value : result.onset) {
            value /= deviation;
        }
    }
    return result;
}

// Normalized autocorrelation of `values[from, to)` at `lag`.
double correlation(const std::vector<double>& values, std::size_t from, std::size_t to, std::size_t lag)
{
    double product = 0;
    double energy = 0;
    for (std::size_t i = from; i < to; ++i) {
        energy += values[i] * values[i];
        if (i + lag < to) {
            product += values[i] * values[i + lag];
        }
    }
    return energy > 0 ? product / energy : 0;
}

// The beat period in hops: the autocorrelation peak weighted toward 120 BPM (log-Gaussian, one octave).
double estimate_period(const Envelope& envelope)
{
    const double hops_per_second = envelope.sample_rate / static_cast<double>(envelope.hop);
    const auto shortest = static_cast<std::size_t>(std::floor(60 * hops_per_second / highest_bpm));
    const auto longest = static_cast<std::size_t>(std::ceil(60 * hops_per_second / lowest_bpm));
    const double preferred = 60 * hops_per_second / preferred_bpm;
    const std::vector<double>& onset = envelope.onset;
    if (onset.size() <= longest + 2) {
        return 0;
    }
    std::vector<double> weighted(longest + 2, 0.0);
    for (std::size_t lag = std::max<std::size_t>(shortest, 1) - 1; lag <= longest + 1; ++lag) {
        const double octaves = std::log2(static_cast<double>(lag) / preferred);
        weighted[lag] = correlation(onset, 0, onset.size(), lag) * std::exp(-0.5 * octaves * octaves);
    }
    std::size_t best = shortest;
    for (std::size_t lag = shortest; lag <= longest; ++lag) {
        if (weighted[lag] > weighted[best]) {
            best = lag;
        }
    }
    // Parabolic interpolation for a period between whole hops.
    const double a = weighted[best - 1];
    const double b = weighted[best];
    const double c = weighted[best + 1];
    const double denominator = a - 2 * b + c;
    const double shift = std::abs(denominator) > 1e-12 ? std::clamp(0.5 * (a - c) / denominator, -0.5, 0.5) : 0.0;
    return static_cast<double>(best) + shift;
}

// Ellis's dynamic programme over the onset envelope smoothed at the period's scale.
std::vector<double> track_beats(const std::vector<double>& onset, double period, std::stop_token stop)
{
    const auto size = static_cast<std::ptrdiff_t>(onset.size());
    // Local score: the envelope smoothed by a Gaussian of a thirty-second of the period.
    const double sigma = std::max(0.5, period / 32);
    const auto radius = static_cast<std::ptrdiff_t>(std::ceil(3 * sigma));
    std::vector<double> kernel(static_cast<std::size_t>(2 * radius + 1));
    for (std::ptrdiff_t k = -radius; k <= radius; ++k) {
        kernel[static_cast<std::size_t>(k + radius)] = std::exp(-0.5 * (static_cast<double>(k) / sigma) * (static_cast<double>(k) / sigma));
    }
    std::vector<double> local(onset.size(), 0.0);
    for (std::ptrdiff_t i = 0; i < size; ++i) {
        double sum = 0;
        for (std::ptrdiff_t k = -radius; k <= radius; ++k) {
            const std::ptrdiff_t j = i + k;
            if (j >= 0 && j < size) {
                sum += onset[static_cast<std::size_t>(j)] * kernel[static_cast<std::size_t>(k + radius)];
            }
        }
        local[static_cast<std::size_t>(i)] = sum;
    }

    const double strongest = *std::ranges::max_element(local);
    std::vector<double> score(onset.size(), 0.0);
    std::vector<std::ptrdiff_t> previous(onset.size(), -1);
    const auto nearest = static_cast<std::ptrdiff_t>(std::lround(period / 2));
    const auto farthest = static_cast<std::ptrdiff_t>(std::lround(period * 2));
    bool first = true;
    for (std::ptrdiff_t i = 0; i < size; ++i) {
        if ((i & 4095) == 0 && stop.stop_requested()) {
            return {};
        }
        double best = -std::numeric_limits<double>::infinity();
        std::ptrdiff_t from = -1;
        for (std::ptrdiff_t j = std::max<std::ptrdiff_t>(0, i - farthest); j <= i - nearest; ++j) {
            const double interval = std::log(static_cast<double>(i - j) / period);
            const double candidate = score[static_cast<std::size_t>(j)] - tightness * interval * interval;
            if (candidate > best) {
                best = candidate;
                from = j;
            }
        }
        const auto index = static_cast<std::size_t>(i);
        if (from < 0 || (first && local[index] < 0.01 * strongest)) {
            score[index] = local[index];
        } else {
            score[index] = local[index] + best;
            previous[index] = from;
            first = false;
        }
    }

    // The last beat: the last local maximum of the score above half the median of all maxima.
    std::vector<std::ptrdiff_t> maxima;
    for (std::ptrdiff_t i = 1; i + 1 < size; ++i) {
        const auto index = static_cast<std::size_t>(i);
        if (score[index] > score[index - 1] && score[index] >= score[index + 1]) {
            maxima.push_back(i);
        }
    }
    if (maxima.empty()) {
        return {};
    }
    std::vector<double> peaks;
    for (const std::ptrdiff_t i : maxima) {
        peaks.push_back(score[static_cast<std::size_t>(i)]);
    }
    std::ranges::nth_element(peaks, peaks.begin() + static_cast<std::ptrdiff_t>(peaks.size() / 2));
    const double threshold = 0.5 * peaks[peaks.size() / 2];
    std::ptrdiff_t last = maxima.back();
    for (auto it = maxima.rbegin(); it != maxima.rend(); ++it) {
        if (score[static_cast<std::size_t>(*it)] >= threshold) {
            last = *it;
            break;
        }
    }
    std::vector<std::ptrdiff_t> chain;
    for (std::ptrdiff_t i = last; i >= 0; i = previous[static_cast<std::size_t>(i)]) {
        chain.push_back(i);
    }
    std::ranges::reverse(chain);

    // Trim weak beats from both ends (silence or a fade before the first and after the last beat).
    std::vector<double> strength;
    for (std::size_t k = 0; k < chain.size(); ++k) {
        double sum = 0;
        double weight = 0;
        for (std::ptrdiff_t d = -2; d <= 2; ++d) {
            const auto j = static_cast<std::ptrdiff_t>(k) + d;
            if (j >= 0 && j < static_cast<std::ptrdiff_t>(chain.size())) {
                const double w = 1.0 - std::abs(static_cast<double>(d)) / 3.0;
                sum += w * local[static_cast<std::size_t>(chain[static_cast<std::size_t>(j)])];
                weight += w;
            }
        }
        strength.push_back(sum / weight);
    }
    double square = 0;
    for (const double value : strength) {
        square += value * value;
    }
    const double floor = 0.5 * std::sqrt(square / std::max<std::size_t>(1, strength.size()));
    std::size_t begin = 0;
    std::size_t end = chain.size();
    while (begin < end && strength[begin] <= floor) {
        ++begin;
    }
    while (end > begin && strength[end - 1] <= floor) {
        --end;
    }

    // Sub-hop positions where a beat sits on a peak of the local score.
    std::vector<double> beats;
    for (std::size_t k = begin; k < end; ++k) {
        const std::ptrdiff_t i = chain[k];
        double position = static_cast<double>(i);
        if (i > 0 && i + 1 < size) {
            const double a = local[static_cast<std::size_t>(i - 1)];
            const double b = local[static_cast<std::size_t>(i)];
            const double c = local[static_cast<std::size_t>(i + 1)];
            const double denominator = a - 2 * b + c;
            if (b >= a && b >= c && denominator < -1e-12) {
                position += std::clamp(0.5 * (a - c) / denominator, -0.5, 0.5);
            }
        }
        beats.push_back(position);
    }
    return beats;
}

// The mean normalized autocorrelation at the local beat period over eight-second windows.
double periodicity(const Envelope& envelope, const std::vector<double>& beat_hops)
{
    const auto span = static_cast<std::size_t>(std::lround(8.0 * envelope.sample_rate / static_cast<double>(envelope.hop)));
    double total = 0;
    int windows = 0;
    for (std::size_t from = static_cast<std::size_t>(beat_hops.front()); from + span <= static_cast<std::size_t>(beat_hops.back()) + 1;
         from += span / 2) {
        const std::size_t to = from + span;
        // The local period from the beats inside the window.
        std::vector<double> inside;
        for (const double beat : beat_hops) {
            if (beat >= static_cast<double>(from) && beat < static_cast<double>(to)) {
                inside.push_back(beat);
            }
        }
        if (inside.size() < 3) {
            continue;
        }
        const double period = (inside.back() - inside.front()) / static_cast<double>(inside.size() - 1);
        double best = 0;
        const auto shortest = static_cast<std::size_t>(std::floor(period * 0.9));
        const auto longest = static_cast<std::size_t>(std::ceil(period * 1.1));
        for (std::size_t lag = std::max<std::size_t>(1, shortest); lag <= longest; ++lag) {
            best = std::max(best, correlation(envelope.onset, from, to, lag));
        }
        total += best;
        ++windows;
    }
    return windows > 0 ? total / windows : 0;
}

// How much of the strongest onset energy falls on the beats or halfway between them: the weighted
// share of the onset peaks in the top tenth that lie within a tenth of a beat of that grid. About
// 0.4 by chance; a real beat puts its strongest onsets on the grid.
double alignment(const Envelope& envelope, const std::vector<double>& beat_hops)
{
    const std::vector<double>& onset = envelope.onset;
    const auto from = static_cast<std::size_t>(std::ceil(beat_hops.front()));
    const auto to = std::min(onset.size(), static_cast<std::size_t>(std::floor(beat_hops.back())));
    if (to <= from + 4) {
        return 0;
    }
    std::vector<double> values(onset.begin() + static_cast<std::ptrdiff_t>(from), onset.begin() + static_cast<std::ptrdiff_t>(to));
    const auto tenth = values.begin() + static_cast<std::ptrdiff_t>(values.size() * 9 / 10);
    std::ranges::nth_element(values, tenth);
    const double threshold = *tenth;
    double total = 0;
    double aligned = 0;
    std::size_t beat = 0;
    for (std::size_t i = std::max<std::size_t>(from, 2); i + 2 < to; ++i) {
        const double value = onset[i];
        if (value < threshold || value < onset[i - 1] || value < onset[i - 2] || value <= onset[i + 1] || value <= onset[i + 2]) {
            continue;
        }
        const auto at = static_cast<double>(i);
        while (beat + 2 < beat_hops.size() && beat_hops[beat + 1] <= at) {
            ++beat;
        }
        const double period = beat_hops[beat + 1] - beat_hops[beat];
        if (period <= 0) {
            continue;
        }
        const double phase = (at - beat_hops[beat]) / period;
        const double distance = std::min({ std::abs(phase), std::abs(phase - 0.5), std::abs(phase - 1) });
        total += value;
        if (distance <= 0.1) {
            aligned += value;
        }
    }
    return total > 0 ? aligned / total : 0;
}

}

std::vector<double> smoothed_beats(const std::vector<double>& beats)
{
    const auto count = static_cast<std::ptrdiff_t>(beats.size());
    std::vector<double> smoothed(beats.size());
    for (std::ptrdiff_t i = 0; i < count; ++i) {
        const std::ptrdiff_t from = std::max<std::ptrdiff_t>(0, i - smoothing_reach);
        const std::ptrdiff_t to = std::min(count - 1, i + smoothing_reach);
        // Least-squares line through (index, beat) over the window, evaluated at i.
        double n = 0;
        double sx = 0;
        double sy = 0;
        double sxx = 0;
        double sxy = 0;
        for (std::ptrdiff_t j = from; j <= to; ++j) {
            const auto x = static_cast<double>(j - i);
            const double y = beats[static_cast<std::size_t>(j)];
            n += 1;
            sx += x;
            sy += y;
            sxx += x * x;
            sxy += x * y;
        }
        const double denominator = n * sxx - sx * sx;
        const double slope = std::abs(denominator) > 1e-12 ? (n * sxy - sx * sy) / denominator : 0.0;
        smoothed[static_cast<std::size_t>(i)] = (sy - slope * sx) / n;
    }
    return smoothed;
}

Result<TempoAnalysis> analyze_tempo(const std::filesystem::path& path, std::stop_token stop, const ProgressFunction& progress)
{
    auto envelope = onset_envelope(path, stop, progress);
    if (!envelope) {
        return fail(envelope.error());
    }
    TempoAnalysis result;
    result.sample_rate = envelope->sample_rate;
    result.frame_count = envelope->frames;
    result.summary = "No steady beat found";
    const double period = estimate_period(*envelope);
    if (period <= 0) {
        return result;
    }
    std::vector<double> hops = track_beats(envelope->onset, period, stop);
    if (stop.stop_requested()) {
        return fail(std::string(cancelled_message));
    }
    if (hops.size() < minimum_beats) {
        return result;
    }
    for (const double hop : hops) {
        result.beats.push_back(envelope->frame_of(hop));
    }

    const std::vector<double> smooth = smoothed_beats(result.beats);
    const double rate = result.sample_rate;
    const auto last = smooth.size() - 1;
    const double mean_period = (smooth[last] - smooth[0]) / static_cast<double>(last);
    result.bpm = 60 * rate / mean_period;
    result.slowest_bpm = std::numeric_limits<double>::infinity();
    result.fastest_bpm = 0;
    bool increasing = true;
    for (std::size_t i = 1; i < last; ++i) {
        const double local = (smooth[i + 1] - smooth[i - 1]) / 2;
        increasing = increasing && smooth[i + 1] > smooth[i];
        result.slowest_bpm = std::min(result.slowest_bpm, 60 * rate / local);
        result.fastest_bpm = std::max(result.fastest_bpm, 60 * rate / local);
    }
    for (std::size_t i = 0; i <= last; ++i) {
        const double grid = smooth[0] + static_cast<double>(i) * mean_period;
        result.drift = std::max(result.drift, std::abs(smooth[i] - grid) / rate);
    }

    // Regular: most beat intervals within 15% of the smoothed local period.
    std::size_t regular = 0;
    for (std::size_t i = 1; i <= last; ++i) {
        const double interval = result.beats[i] - result.beats[i - 1];
        const double local = smooth[i] - smooth[i - 1];
        if (local > 0 && std::abs(interval / local - 1) < 0.15) {
            ++regular;
        }
    }
    const double regularity = static_cast<double>(regular) / static_cast<double>(last);
    const double strength = periodicity(*envelope, hops);
    result.alignment = alignment(*envelope, hops);
    result.reliable = increasing && regularity >= 0.85 && strength >= minimum_periodicity && result.alignment >= minimum_alignment
        && result.fastest_bpm / result.slowest_bpm <= maximum_tempo_span;
    if (!result.reliable) {
        result.summary = "No steady beat found";
    } else if (result.drift < 0.03) {
        result.summary = std::format("{:.1f} BPM, steady", result.bpm);
    } else {
        result.summary = std::format("{:.1f} BPM on average, drifting between {:.1f} and {:.1f} BPM", result.bpm, result.slowest_bpm,
            result.fastest_bpm);
    }
    return result;
}

Result<std::vector<TimeAnchor>> steady_tempo_map(const TempoAnalysis& analysis, double time_ratio)
{
    if (!analysis.reliable || analysis.beats.size() < minimum_beats) {
        return fail("No steady beat was found in the source, so its tempo cannot be evened out.");
    }
    const std::vector<double> smooth = smoothed_beats(analysis.beats);
    const auto last = smooth.size() - 1;
    const double period = (smooth[last] - smooth[0]) / static_cast<double>(last);
    const double frames = static_cast<double>(analysis.frame_count);
    const double output = std::floor(frames * time_ratio);
    std::vector<TimeAnchor> anchors;
    for (std::size_t i = 0; i <= last; ++i) {
        const double source = std::round(smooth[i]);
        const double target = std::round(time_ratio * (smooth[0] + static_cast<double>(i) * period));
        if (source < 1 || source >= frames || target < 1 || target >= output - 1) {
            continue;
        }
        const TimeAnchor anchor { static_cast<std::uint64_t>(source), static_cast<std::uint64_t>(target) };
        if (!anchors.empty()) {
            const TimeAnchor& before = anchors.back();
            if (anchor.source_frame <= before.source_frame || anchor.target_frame <= before.target_frame) {
                return fail("The detected beats are not in order, so the tempo cannot be evened out.");
            }
            const double local = static_cast<double>(anchor.target_frame - before.target_frame)
                / static_cast<double>(anchor.source_frame - before.source_frame);
            if (local < time_ratio / 2 || local > time_ratio * 2) {
                return fail("The detected beats are too uneven to even out the tempo.");
            }
        }
        anchors.push_back(anchor);
    }
    if (anchors.size() < 2) {
        return fail("Too few beats remain to even out the tempo.");
    }
    return anchors;
}

Result<void> apply_steady_tempo(RenderRequest& request, const AudioInfo& source, const TempoAnalysis& analysis)
{
    if (analysis.sample_rate != source.sample_rate || analysis.frame_count != source.frame_count) {
        return fail("The tempo analysis belongs to a different source.");
    }
    if (!request.maps.pitch_points.empty()) {
        return fail("A pitch or frequency map needs the real-time engine, which cannot follow the steady-tempo map.");
    }
    // Time maps need the offline engine, which also gives the better result here.
    request.transform.realtime = false;
    RenderRequest constant = request;
    constant.maps.time_points.clear();
    constant.transform.steady_tempo = false;
    const auto resolved = plan(constant, source);
    if (!resolved) {
        return fail(resolved.error());
    }
    auto anchors = steady_tempo_map(analysis, resolved->time_ratio);
    if (!anchors) {
        return fail(anchors.error());
    }
    Maps maps = request.maps;
    if (maps.sample_rate == 0) {
        Maps bound = bind_maps(source);
        bound.pitch_points = std::move(maps.pitch_points);
        bound.pitch_kind = maps.pitch_kind;
        maps = std::move(bound);
    }
    maps.time_points = std::move(*anchors);
    request.maps = std::move(maps);
    request.transform.steady_tempo = true;
    return {};
}

}
