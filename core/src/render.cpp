#include <audiostretch/render.hpp>

#include <audiostretch/loudness.hpp>
#include <audiostretch/media.hpp>
#include <audiostretch/transform.hpp>
#include <audiostretch/version.hpp>

#include "json_io.hpp"
#include "platform.hpp"

#include <rubberband/RubberBandStretcher.h>

extern "C" {
#include <libavutil/channel_layout.h>
#include <libavutil/opt.h>
#include <libswresample/swresample.h>
}

#include <algorithm>
#include <chrono>
#include <cmath>
#include <format>
#include <map>
#include <mutex>
#include <random>
#include <thread>

namespace audiostretch {

namespace {

using RubberBand::RubberBandStretcher;

// Rubber Band's command-line utility processes 1024-frame blocks; the same size keeps results comparable.
constexpr std::size_t block_frames = 1024;
// The utility's lowest recovery gain; below it, clipped samples are clamped instead.
constexpr float minimum_gain = 0.75f;
constexpr std::size_t log_limit = 65536;

std::unexpected<std::string> fail(std::string message)
{
    return std::unexpected(std::move(message));
}

class Log {
public:
    explicit Log(const RenderCallbacks& callbacks)
        : callbacks_(callbacks)
    {
    }

    void add(std::string_view line)
    {
        const std::scoped_lock lock(mutex_);
        text_.append(line);
        text_ += '\n';
        if (text_.size() > log_limit) {
            std::size_t start = text_.size() - log_limit;
            while (start < text_.size() && (static_cast<unsigned char>(text_[start]) & 0xC0) == 0x80) {
                ++start;
            }
            text_.erase(0, start);
        }
        if (callbacks_.log) {
            callbacks_.log(line);
        }
    }

    [[nodiscard]] std::string text() const
    {
        const std::scoped_lock lock(mutex_);
        return text_;
    }

private:
    const RenderCallbacks& callbacks_;
    mutable std::mutex mutex_;
    std::string text_;
};

class StretcherLog final : public RubberBandStretcher::Logger {
public:
    explicit StretcherLog(Log& log)
        : log_(log)
    {
    }
    void log(const char* message) override { log_.add(std::format("Rubber Band: {}", message)); }
    void log(const char* message, double a) override { log_.add(std::format("Rubber Band: {}: {}", message, a)); }
    void log(const char* message, double a, double b) override { log_.add(std::format("Rubber Band: {}: {}, {}", message, a, b)); }

private:
    Log& log_;
};

// A uniquely named folder beside the output for working audio, removed when the render ends.
class WorkFolder {
public:
    static Result<WorkFolder> create(const std::filesystem::path& parent)
    {
        std::random_device random;
        for (int attempt = 0; attempt < 16; ++attempt) {
            const auto name = std::format(".audiostretch-{:08x}", random());
            std::error_code error;
            if (std::filesystem::create_directory(parent / name, error)) {
                return WorkFolder(parent / name);
            }
            if (error) {
                return fail(std::format("Cannot create working audio in the output folder: {}", error.message()));
            }
        }
        return fail("Cannot create working audio in the output folder.");
    }
    WorkFolder(WorkFolder&& other) noexcept
        : path_(std::exchange(other.path_, {}))
    {
    }
    WorkFolder(const WorkFolder&) = delete;
    WorkFolder& operator=(const WorkFolder&) = delete;
    WorkFolder& operator=(WorkFolder&&) = delete;
    ~WorkFolder()
    {
        if (!path_.empty()) {
            std::error_code ignored;
            std::filesystem::remove_all(path_, ignored);
        }
    }
    [[nodiscard]] const std::filesystem::path& path() const noexcept { return path_; }

private:
    explicit WorkFolder(std::filesystem::path path)
        : path_(std::move(path))
    {
    }
    std::filesystem::path path_;
};

struct Stretched {
    std::uint64_t frames_in = 0;
    std::uint64_t frames_out = 0;
    float gain = 1;
    std::vector<std::string> clipping;
};

class Channels {
public:
    Channels(std::uint32_t channels)
        : channels_(channels)
        , planar_(channels, std::vector<float>(block_frames))
        , pointers_(channels)
        , interleaved_(block_frames * channels)
    {
        for (std::uint32_t c = 0; c < channels; ++c) {
            pointers_[c] = planar_[c].data();
        }
    }
    float* const* planar() noexcept { return pointers_.data(); }
    float* interleaved() noexcept { return interleaved_.data(); }
    void deinterleave(std::size_t frames) noexcept
    {
        for (std::uint32_t c = 0; c < channels_; ++c) {
            for (std::size_t i = 0; i < frames; ++i) {
                planar_[c][i] = interleaved_[i * channels_ + c];
            }
        }
    }
    void silence() noexcept
    {
        for (auto& channel : planar_) {
            std::ranges::fill(channel, 0.0f);
        }
    }
    // Applies gain into the interleaved buffer. Returns the gain that would keep this block below
    // full scale when a sample clips and clipping is not being clamped.
    std::optional<float> interleave(std::size_t frames, float gain, bool clamp) noexcept
    {
        std::optional<float> reduced;
        for (std::uint32_t c = 0; c < channels_; ++c) {
            for (std::size_t i = 0; i < frames; ++i) {
                const float raw = planar_[c][i];
                float value = gain * raw;
                if (clamp) {
                    value = std::clamp(value, -1.0f, 1.0f);
                } else if (value >= 1.0f || value < -1.0f) {
                    const float candidate = 0.999f / std::fabs(raw);
                    reduced = reduced ? std::min(*reduced, candidate) : candidate;
                }
                interleaved_[i * channels_ + c] = value;
            }
        }
        return reduced;
    }

private:
    std::uint32_t channels_;
    std::vector<std::vector<float>> planar_;
    std::vector<float*> pointers_;
    std::vector<float> interleaved_;
};

struct SwrFreer {
    void operator()(SwrContext* context) const noexcept { swr_free(&context); }
};
using Resampler = std::unique_ptr<SwrContext, SwrFreer>;

Result<Resampler> make_resampler(std::uint32_t channels, std::uint32_t from, std::uint32_t to)
{
    AVChannelLayout layout {};
    av_channel_layout_default(&layout, static_cast<int>(channels));
    SwrContext* context = nullptr;
    const int status = swr_alloc_set_opts2(&context, &layout, AV_SAMPLE_FMT_FLT, static_cast<int>(to), &layout, AV_SAMPLE_FMT_FLT,
        static_cast<int>(from), 0, nullptr);
    av_channel_layout_uninit(&layout);
    Resampler resampler(context);
    if (status < 0 || !context) {
        return fail("Cannot prepare the sample rate converter.");
    }
    // A longer, finer filter than the default, for mastering-grade conversion.
    av_opt_set_int(context, "filter_size", 64, 0);
    av_opt_set_int(context, "phase_shift", 12, 0);
    av_opt_set_int(context, "linear_interp", 0, 0);
    if (swr_init(context) < 0) {
        return fail("Cannot prepare the sample rate converter.");
    }
    return resampler;
}

// The source as the stretcher takes it: with the normalization gain applied, and converted to a
// lower output rate first, so the stretch runs at the rate that is kept. read() fills the request
// except at the end, and ended() says whether anything is left, so the last block is marked final.
class Input {
public:
    static Result<Input> open(const std::filesystem::path& path, std::uint32_t channels, std::uint32_t source_rate, std::uint32_t rate,
        float gain)
    {
        auto reader = AudioReader::open(path);
        if (!reader) {
            return fail(reader.error());
        }
        Input input(std::move(*reader), channels, gain);
        if (rate != source_rate) {
            auto resampler = make_resampler(channels, source_rate, rate);
            if (!resampler) {
                return fail(resampler.error());
            }
            input.converter_ = std::move(*resampler);
        }
        if (auto filled = input.refill(); !filled) {
            return fail(filled.error());
        }
        return input;
    }

    [[nodiscard]] bool ended() const noexcept { return done_ && offset_ * channels_ == buffer_.size(); }

    Result<std::size_t> read(float* interleaved, std::size_t frames)
    {
        std::size_t done = 0;
        while (done < frames) {
            const std::size_t ready = buffer_.size() / channels_ - offset_;
            if (ready == 0) {
                if (done_) {
                    break;
                }
                if (auto filled = refill(); !filled) {
                    return std::unexpected(filled.error());
                }
                continue;
            }
            const std::size_t take = std::min(ready, frames - done);
            std::copy_n(buffer_.data() + offset_ * channels_, take * channels_, interleaved + done * channels_);
            offset_ += take;
            done += take;
        }
        if (buffer_.size() / channels_ == offset_ && !done_) {
            if (auto filled = refill(); !filled) {
                return std::unexpected(filled.error());
            }
        }
        return done;
    }

private:
    Input(AudioReader reader, std::uint32_t channels, float gain)
        : reader_(std::move(reader))
        , channels_(channels)
        , gain_(gain)
        , raw_(block_frames * channels)
    {
    }

    // Replaces the buffer with the next converted frames, or marks the end.
    Result<void> refill()
    {
        buffer_.clear();
        offset_ = 0;
        while (buffer_.empty() && !done_) {
            std::size_t count = 0;
            if (!source_done_) {
                const auto read = reader_.read(raw_.data(), block_frames);
                if (!read) {
                    return std::unexpected(read.error());
                }
                count = *read;
                source_done_ = count == 0;
                if (gain_ != 1.0f) {
                    for (std::size_t i = 0; i < count * channels_; ++i) {
                        raw_[i] *= gain_;
                    }
                }
            }
            if (!converter_) {
                buffer_.assign(raw_.begin(), raw_.begin() + static_cast<std::ptrdiff_t>(count * channels_));
                done_ = source_done_;
                continue;
            }
            const int capacity = swr_get_out_samples(converter_.get(), static_cast<int>(count));
            if (capacity < 0) {
                return fail("Cannot convert the sample rate.");
            }
            buffer_.resize(static_cast<std::size_t>(capacity) * channels_);
            auto* out = reinterpret_cast<std::uint8_t*>(buffer_.data());
            const auto* in = reinterpret_cast<const std::uint8_t*>(raw_.data());
            const int converted = count > 0 ? swr_convert(converter_.get(), &out, capacity, &in, static_cast<int>(count))
                                            : swr_convert(converter_.get(), &out, capacity, nullptr, 0);
            if (converted < 0) {
                return fail("Cannot convert the sample rate.");
            }
            buffer_.resize(static_cast<std::size_t>(converted) * channels_);
            done_ = source_done_ && converted == 0;
        }
        return {};
    }

    AudioReader reader_;
    std::uint32_t channels_;
    float gain_;
    Resampler converter_;
    std::vector<float> raw_;
    std::vector<float> buffer_;
    std::size_t offset_ = 0;  // in frames
    bool source_done_ = false;
    bool done_ = false;
};

// The working output file, converted to a higher output rate after stretching.
class Output {
public:
    static Result<Output> create(const std::filesystem::path& path, Container container, Encoding encoding, std::uint32_t channels,
        std::uint32_t rate, std::uint32_t output_rate)
    {
        auto writer = AudioWriter::create(path, container, encoding, output_rate, channels);
        if (!writer) {
            return fail(writer.error());
        }
        Output output(std::move(*writer), channels);
        if (rate != output_rate) {
            auto resampler = make_resampler(channels, rate, output_rate);
            if (!resampler) {
                return fail(resampler.error());
            }
            output.converter_ = std::move(*resampler);
        }
        return output;
    }

    Result<void> write(const float* interleaved, std::size_t frames)
    {
        if (!converter_) {
            return writer_.write(interleaved, frames);
        }
        return convert(interleaved, frames);
    }

    Result<void> finish()
    {
        if (converter_) {
            while (true) {
                const std::size_t before = written_;
                if (auto drained = convert(nullptr, 0); !drained) {
                    return drained;
                }
                if (written_ == before) {
                    break;
                }
            }
        }
        return writer_.finish();
    }

private:
    Output(AudioWriter writer, std::uint32_t channels)
        : writer_(std::move(writer))
        , channels_(channels)
    {
    }

    Result<void> convert(const float* interleaved, std::size_t frames)
    {
        const int capacity = swr_get_out_samples(converter_.get(), static_cast<int>(frames));
        if (capacity < 0) {
            return fail("Cannot convert the sample rate.");
        }
        buffer_.resize(static_cast<std::size_t>(std::max(capacity, 1)) * channels_);
        auto* out = reinterpret_cast<std::uint8_t*>(buffer_.data());
        const auto* in = reinterpret_cast<const std::uint8_t*>(interleaved);
        const int converted = interleaved ? swr_convert(converter_.get(), &out, capacity, &in, static_cast<int>(frames))
                                          : swr_convert(converter_.get(), &out, capacity, nullptr, 0);
        if (converted < 0) {
            return fail("Cannot convert the sample rate.");
        }
        written_ += static_cast<std::size_t>(converted);
        return writer_.write(buffer_.data(), static_cast<std::size_t>(converted));
    }

    AudioWriter writer_;
    std::uint32_t channels_;
    Resampler converter_;
    std::vector<float> buffer_;
    std::size_t written_ = 0;
};

// The rubberband-r3 command-line utility's file loop (Rubber Band 4.0.0 main/main.cpp), reading from
// FFmpeg and writing to FFmpeg instead of libsndfile. A lower output rate is reached before the
// stretch and a higher one after it, so the stretcher never works at a rate above the source's.
Result<Stretched> stretch(const RenderRequest& request, const AudioInfo& source, const RenderPlan& plan,
    const std::filesystem::path& pending, Container container, std::stop_token stop, Log& log, const RenderCallbacks& callbacks)
{
    const Transform& t = request.transform;
    const std::uint32_t channels = source.channels;
    const std::uint32_t output_rate = plan.output_rate != 0 ? plan.output_rate : source.sample_rate;
    const std::uint32_t rate = std::min(source.sample_rate, output_rate);  // the stretcher's rate
    const double scale = static_cast<double>(rate) / source.sample_rate;
    const auto at_rate = [&](std::uint64_t frame) { return static_cast<std::uint64_t>(std::llround(static_cast<double>(frame) * scale)); };
    const std::uint64_t frames = at_rate(source.frame_count);

    RubberBandStretcher::Options options = RubberBandStretcher::OptionEngineFiner;
    options |= plan.realtime ? RubberBandStretcher::OptionProcessRealTime : RubberBandStretcher::OptionProcessOffline;
    if (t.preserve_formants) {
        options |= RubberBandStretcher::OptionFormantPreserved;
    }
    if (request.centre_focus && channels == 2) {
        options |= RubberBandStretcher::OptionChannelsTogether;
    }
    if (t.short_window) {
        options |= RubberBandStretcher::OptionWindowShort;
    }
    if (!plan.pitch_map.empty()) {
        options |= RubberBandStretcher::OptionPitchHighConsistency;
    } else if (t.pitch_hq) {
        options |= RubberBandStretcher::OptionPitchHighQuality;
    }

    std::map<std::size_t, std::size_t> time_map;
    for (const TimeAnchor& point : plan.time_map) {
        time_map[static_cast<std::size_t>(at_rate(point.source_frame))] = static_cast<std::size_t>(at_rate(point.target_frame));
    }
    std::vector<std::pair<std::uint64_t, double>> frequency_map;
    for (const PitchAnchor& point : plan.pitch_map) {
        frequency_map.emplace_back(at_rate(point.source_frame), plan.pitch_kind == MapKind::pitch ? std::exp2(point.value / 12.0) : point.value);
    }

    const auto report = [&](std::string_view phase, double fraction) {
        if (callbacks.progress) {
            callbacks.progress(phase, std::clamp(fraction, 0.0, 1.0));
        }
    };
    const auto cancelled = [&] { return fail(std::string(cancelled_message)); };

    if (plan.input_gain != 1) {
        log.add(std::format("Source gain {:+.2f} dB to reach {:.0f} LUFS (measured {:.2f} LUFS).", plan.input_gain_db, loudness_target,
            source.loudness));
    }
    if (rate != source.sample_rate) {
        log.add(std::format("Converting {} Hz to {} Hz before stretching.", source.sample_rate, rate));
    }
    if (output_rate != rate) {
        log.add(std::format("Converting {} Hz to {} Hz after stretching.", rate, output_rate));
    }

    auto logger = std::make_shared<StretcherLog>(log);
    Channels buffers(channels);
    Stretched result;
    bool clamp = t.clamp;
    const auto input_gain = static_cast<float>(plan.input_gain);
    RubberBandStretcher::setDefaultDebugLevel(static_cast<int>(t.debug));

    while (true) {
        auto writer = Output::create(pending, container, request.encoding, channels, rate, output_rate);
        if (!writer) {
            return fail(writer.error());
        }
        auto reader = Input::open(request.input, channels, source.sample_rate, rate, input_gain);
        if (!reader) {
            return fail(reader.error());
        }
        RubberBandStretcher stretcher(rate, channels, logger, options, plan.time_ratio, plan.frequency_ratio);
        stretcher.setExpectedInputDuration(static_cast<std::size_t>(frames));
        stretcher.setMaxProcessSize(block_frames);

        if (!plan.realtime) {
            report("Studying", 0);
            std::uint64_t frame = 0;
            bool final = false;
            while (!final) {
                if (stop.stop_requested()) {
                    return cancelled();
                }
                const auto count = reader->read(buffers.interleaved(), block_frames);
                if (!count) {
                    return fail(count.error());
                }
                buffers.deinterleave(*count);
                final = reader->ended();
                stretcher.study(buffers.planar(), *count, final);
                frame += *count;
                report("Studying", static_cast<double>(frame) / static_cast<double>(frames));
            }
            reader = Input::open(request.input, channels, source.sample_rate, rate, input_gain);
            if (!reader) {
                return fail(reader.error());
            }
        }

        if (!time_map.empty()) {
            stretcher.setKeyFrameMap(time_map);
        }
        auto next_frequency = frequency_map.begin();
        std::uint64_t count_in = 0;
        std::uint64_t count_out = 0;
        std::optional<float> reduced;

        // The stretcher pads the start only in offline mode, so real-time file rendering pads
        // manually and drops the start delay from the output.
        std::size_t to_drop = stretcher.getStartDelay();
        if (plan.realtime) {
            std::size_t to_pad = stretcher.getPreferredStartPad();
            buffers.silence();
            while (to_pad > 0) {
                const std::size_t pad = std::min(to_pad, block_frames);
                stretcher.process(buffers.planar(), pad, false);
                to_pad -= pad;
            }
        }

        report("Processing", 0);
        bool final = false;
        while (!final) {
            if (stop.stop_requested()) {
                return cancelled();
            }
            std::size_t this_block = block_frames;
            while (next_frequency != frequency_map.end()) {
                if (next_frequency->first <= count_in) {
                    stretcher.setPitchScale(plan.frequency_ratio * next_frequency->second);
                    ++next_frequency;
                } else {
                    if (next_frequency->first < count_in + this_block) {
                        this_block = static_cast<std::size_t>(next_frequency->first - count_in);
                    }
                    break;
                }
            }
            const auto count = reader->read(buffers.interleaved(), this_block);
            if (!count) {
                return fail(count.error());
            }
            count_in += *count;
            buffers.deinterleave(*count);
            final = reader->ended();
            stretcher.process(buffers.planar(), *count, final);

            int available = 0;
            while ((available = stretcher.available()) > 0) {
                std::size_t take = std::min(static_cast<std::size_t>(available), block_frames);
                if (to_drop > 0) {
                    const std::size_t drop = std::min(to_drop, take);
                    stretcher.retrieve(buffers.planar(), drop);
                    to_drop -= drop;
                    continue;
                }
                stretcher.retrieve(buffers.planar(), take);
                if (plan.realtime && final) {
                    const auto ideal = static_cast<std::uint64_t>(static_cast<double>(count_in) * plan.time_ratio);
                    take = count_out >= ideal ? 0 : static_cast<std::size_t>(std::min<std::uint64_t>(take, ideal - count_out));
                }
                count_out += take;
                if (const auto block_gain = buffers.interleave(take, result.gain, clamp)) {
                    reduced = reduced ? std::min(*reduced, *block_gain) : *block_gain;
                }
                if (auto written = writer->write(buffers.interleaved(), take); !written) {
                    return fail(written.error());
                }
            }

            if (reduced) {
                std::string note;
                if (*reduced < minimum_gain) {
                    note = std::format("Clipping detected at output sample {}; gain stays at the minimum {} and clipped samples are clamped.",
                        count_out, minimum_gain);
                    result.gain = minimum_gain;
                    clamp = true;
                } else {
                    note = std::format("Clipping detected at output sample {}; restarting with reduced gain of {}.", count_out, *reduced);
                    result.gain = *reduced;
                }
                log.add(note);
                result.clipping.push_back(std::move(note));
                break;
            }
            report("Processing", static_cast<double>(count_in) / static_cast<double>(frames));
        }
        if (reduced) {
            continue;
        }

        int available = 0;
        while ((available = stretcher.available()) >= 0) {
            if (stop.stop_requested()) {
                return cancelled();
            }
            if (available == 0) {
                if (plan.realtime) {
                    break;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
                continue;
            }
            const std::size_t take = std::min(static_cast<std::size_t>(available), block_frames);
            stretcher.retrieve(buffers.planar(), take);
            count_out += take;
            buffers.interleave(take, result.gain, true);
            if (auto written = writer->write(buffers.interleaved(), take); !written) {
                return fail(written.error());
            }
        }
        if (auto finished = writer->finish(); !finished) {
            return fail(finished.error());
        }
        result.frames_in = count_in;
        result.frames_out = count_out;
        log.add(std::format("In: {} frames, out: {} frames, ideal output: {} frames, at {} Hz.", count_in, count_out,
            std::llround(static_cast<double>(count_in) * plan.time_ratio), rate));
        return result;
    }
}

Result<std::optional<platform::Fingerprint>> validate_paths(const RenderRequest& request)
{
    std::error_code error;
    if (!std::filesystem::is_regular_file(request.input, error)) {
        return fail("The source audio file does not exist.");
    }
    if (!request.output.is_absolute()) {
        return fail("Choose an absolute output path.");
    }
    const auto same = platform::same_file(request.input, request.output);
    if (!same) {
        return fail(same.error());
    }
    if (*same) {
        return fail("The output is the source audio file or an alias of it. Choose a different file.");
    }
    if (!std::filesystem::is_directory(request.output.parent_path(), error)) {
        return fail("The output folder does not exist.");
    }
    auto before = platform::Fingerprint::of(request.output);
    if (!before) {
        return fail(before.error());
    }
    if (before->has_value() && !request.overwrite) {
        return fail("The output already exists. Choose another name or approve replacing it.");
    }
    return std::move(*before);
}

Result<void> validate_source_identity(const std::optional<AudioInfo>& recorded, const AudioInfo& actual)
{
    if (recorded && !recorded->sha256.empty()
        && (recorded->sha256 != actual.sha256 || recorded->sample_rate != actual.sample_rate
            || recorded->frame_count != actual.frame_count || recorded->channels != actual.channels)) {
        return fail("The source differs from the loaded audio or saved render job. Open the source again and make a new job deliberately.");
    }
    return {};
}

}

std::string_view rubberband_version() noexcept
{
    return RUBBERBAND_VERSION;
}

Result<RenderOutcome> render(const RenderRequest& request, std::stop_token stop, const RenderCallbacks& callbacks)
{
    Log log(callbacks);
    const auto report = [&](std::string_view phase, double fraction) {
        if (callbacks.progress) {
            callbacks.progress(phase, fraction);
        }
    };
    const auto container = container_for(request.output);
    if (!container || !supports(*container, request.encoding)) {
        return fail("Choose WAV (32-bit float, 24-bit or 16-bit) or FLAC (24-bit or 16-bit).");
    }
    auto before = validate_paths(request);
    if (!before) {
        return fail(before.error());
    }

    log.add("Checking the source");
    report("Checking the source", 0);
    auto source = probe(request.input, stop, [&](double fraction) { report("Checking the source", fraction); });
    if (!source) {
        return fail(source.error());
    }
    if (auto identity = validate_source_identity(request.source_info, *source); !identity) {
        return fail(identity.error());
    }
    auto resolved = plan(request, *source);
    if (!resolved) {
        return fail(resolved.error());
    }
    log.add(std::format("{} Hz · {} channels · {} · {:.3f} s", source->sample_rate, source->channels, source->codec, source->duration));
    log.add(resolved->summary);
    for (const std::string& warning : resolved->warnings) {
        log.add(warning);
    }

    auto work = WorkFolder::create(request.output.parent_path());
    if (!work) {
        return fail(work.error());
    }
    const auto pending = work->path() / (*container == Container::wav ? L"result.wav" : L"result.flac");
    log.add(std::format("Stretching with Rubber Band {} R3 (Finer), {}", RUBBERBAND_VERSION, resolved->realtime ? "real-time file render" : "offline"));
    auto stretched = stretch(request, *source, *resolved, pending, *container, stop, log, callbacks);
    if (!stretched) {
        return fail(stretched.error());
    }

    log.add("Validating the output");
    report("Validating the output", 0);
    auto output = probe(pending, stop, [&](double fraction) { report("Validating the output", fraction); });
    if (!output) {
        return fail(is_cancelled(output.error()) ? output.error() : "The output could not be read back: " + output.error());
    }
    const double expected = resolved->expected_duration;
    const double tolerance = resolved->realtime ? 0.5 + expected * 0.02 : std::max(0.1, expected * 0.0001);
    if (output->sample_rate != resolved->output_rate || output->channels != source->channels || std::fabs(output->duration - expected) > tolerance) {
        return fail(std::format("Output validation failed: the result is {:.6f} s at {} Hz with {} channels; the plan expected {:.6f} s. The destination was preserved.",
            output->duration, output->sample_rate, output->channels, expected));
    }

    log.add("Checking that the source is unchanged");
    report("Checking that the source is unchanged", 0);
    const auto source_hash = file_sha256(request.input, stop);
    if (!source_hash) {
        return fail(source_hash.error());
    }
    if (*source_hash != source->sha256) {
        return fail("The source changed during rendering. The destination was preserved.");
    }

    RenderRequest replay = request;
    replay.source_info = *source;
    json_io::Json tools = json_io::Json::array();
    tools.push_back({ { "name", "Rubber Band library" }, { "version", RUBBERBAND_VERSION } });
    for (const std::string& version : ffmpeg_versions()) {
        tools.push_back({ { "name", "FFmpeg" }, { "version", version } });
    }
    json_io::Json receipt {
        { "schema_version", 2 },
        { "application_version", std::string(version()) },
        { "request", json_io::to_json(replay) },
        { "plan", json_io::to_json(*resolved) },
        { "source", json_io::to_json(*source) },
        { "output", json_io::to_json(*output) },
        { "actual_duration", output->duration },
        { "duration_error", output->duration - expected },
        { "duration_validation_tolerance_seconds", tolerance },
        { "gain", stretched->gain },
        { "tools", std::move(tools) },
        { "rubberband_options", resolved->options },
        { "clipping_messages", stretched->clipping },
        { "map_units", "sample frames" },
        { "map_rounding", "seconds converted to nearest frame, half away from zero" },
        { "replay_note", "Open this receipt as a render job, or run audio-stretch-cli --job; overwrite is disabled by default." },
    };
    receipt["rubberband_log"] = log.text();

    if (stop.stop_requested()) {
        return fail(std::string(cancelled_message));
    }
    report("Publishing", 0);
    auto after = platform::Fingerprint::of(request.output);
    if (!after) {
        return fail(after.error());
    }
    const bool unchanged = before->has_value() == after->has_value() && (!before->has_value() || (*before)->same_state(**after));
    if (!unchanged) {
        return fail("The destination changed during rendering. It was preserved; choose another output name and run again.");
    }
    const bool replace = before->has_value();
    // Windows replaces a file only after the handles that recorded its identity are closed.
    if (*before) {
        (*before)->release();
    }
    if (*after) {
        (*after)->release();
    }
    if (auto published = platform::publish(pending, request.output, replace); !published) {
        return fail(published.error());
    }
    log.add(std::format("Completed: {} ({:.3f} s)", json_io::utf8(request.output), output->duration));

    RenderOutcome outcome;
    outcome.source = std::move(*source);
    outcome.output = std::move(*output);
    outcome.plan = std::move(*resolved);
    outcome.actual_duration = outcome.output.duration;
    outcome.duration_error = outcome.output.duration - expected;
    outcome.gain = stretched->gain;
    outcome.clipping_messages = std::move(stretched->clipping);
    outcome.receipt_json = receipt.dump(2) + "\n";
    return outcome;
}

}
