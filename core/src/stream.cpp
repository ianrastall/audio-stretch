#include <audiostretch/stream.hpp>

#include <rubberband/RubberBandStretcher.h>

extern "C" {
#include <libavutil/channel_layout.h>
#include <libswresample/swresample.h>
}

#include <algorithm>
#include <cmath>
#include <optional>

namespace audiostretch {

namespace {

using RubberBand::RubberBandStretcher;

constexpr std::size_t block_frames = 1024;

std::unexpected<std::string> fail(std::string message)
{
    return std::unexpected(std::move(message));
}

// Previews never write Rubber Band diagnostics, whatever the default debug level is.
class SilentLogger final : public RubberBandStretcher::Logger {
public:
    void log(const char*) override { }
    void log(const char*, double) override { }
    void log(const char*, double, double) override { }
};

const StreamSegment& segment_at(const std::vector<StreamSegment>& segments, double frame)
{
    auto it = std::ranges::upper_bound(segments, frame, {}, [](const StreamSegment& s) { return static_cast<double>(s.source_frame); });
    return it == segments.begin() ? segments.front() : *std::prev(it);
}

// Previews of high-rate sources run at 44.1 or 48 kHz: stretching 192 kHz audio in real time leaves
// too little headroom, and output devices rarely run faster.
std::uint32_t preview_rate(std::uint32_t source_rate)
{
    if (source_rate <= 48000) {
        return source_rate;
    }
    return source_rate % 44100 == 0 ? 44100 : 48000;
}

struct SwrFreer {
    void operator()(SwrContext* context) const noexcept { swr_free(&context); }
};

// The source at the preview rate. Frames and positions are at that rate.
class Feed {
public:
    static Result<Feed> open(const std::filesystem::path& path)
    {
        auto reader = AudioReader::open(path);
        if (!reader) {
            return fail(reader.error());
        }
        Feed feed(std::move(*reader));
        if (feed.channels_ == 0 || feed.source_rate_ == 0) {
            return fail("The file has no playable audio.");
        }
        if (feed.rate_ != feed.source_rate_) {
            AVChannelLayout layout {};
            av_channel_layout_default(&layout, static_cast<int>(feed.channels_));
            SwrContext* context = nullptr;
            const int status = swr_alloc_set_opts2(&context, &layout, AV_SAMPLE_FMT_FLT, static_cast<int>(feed.rate_), &layout,
                AV_SAMPLE_FMT_FLT, static_cast<int>(feed.source_rate_), 0, nullptr);
            av_channel_layout_uninit(&layout);
            if (status < 0 || context == nullptr) {
                return fail("Cannot prepare the preview's sample rate converter.");
            }
            feed.converter_.reset(context);
            feed.raw_.resize(block_frames * feed.channels_);
        }
        return feed;
    }

    [[nodiscard]] std::uint32_t rate() const noexcept { return rate_; }
    [[nodiscard]] std::uint32_t source_rate() const noexcept { return source_rate_; }
    [[nodiscard]] std::uint32_t channels() const noexcept { return channels_; }
    [[nodiscard]] std::uint64_t position() const noexcept { return position_; }

    Result<void> seek(std::uint64_t frame)
    {
        const auto source = static_cast<std::uint64_t>(std::llround(static_cast<double>(frame) * source_rate_ / rate_));
        if (auto moved = reader_.seek(source); !moved) {
            return moved;
        }
        position_ = static_cast<std::uint64_t>(std::llround(static_cast<double>(reader_.position()) * rate_ / source_rate_));
        buffer_.clear();
        offset_ = 0;
        source_done_ = false;
        flushed_ = false;
        if (converter_) {
            swr_close(converter_.get());
            if (swr_init(converter_.get()) < 0) {
                return fail("Cannot prepare the preview's sample rate converter.");
            }
        }
        return {};
    }

    // Fills `interleaved` with up to `frames` frames, fewer only at the end.
    Result<std::size_t> read(float* interleaved, std::size_t frames)
    {
        if (!converter_) {
            auto count = reader_.read(interleaved, frames);
            if (count) {
                position_ += *count;
            }
            return count;
        }
        std::size_t done = 0;
        while (done < frames) {
            const std::size_t ready = buffer_.size() / channels_ - offset_;
            if (ready > 0) {
                const std::size_t take = std::min(ready, frames - done);
                std::copy_n(buffer_.data() + offset_ * channels_, take * channels_, interleaved + done * channels_);
                offset_ += take;
                done += take;
                continue;
            }
            buffer_.clear();
            offset_ = 0;
            if (flushed_) {
                break;
            }
            if (auto converted = convert_more(); !converted) {
                return std::unexpected(converted.error());
            }
        }
        position_ += done;
        return done;
    }

private:
    explicit Feed(AudioReader reader)
        : reader_(std::move(reader))
        , source_rate_(reader_.sample_rate())
        , rate_(preview_rate(source_rate_))
        , channels_(reader_.channels())
    {
    }

    Result<void> convert_more()
    {
        std::size_t count = 0;
        if (!source_done_) {
            const auto read = reader_.read(raw_.data(), block_frames);
            if (!read) {
                return std::unexpected(read.error());
            }
            count = *read;
            source_done_ = count < block_frames;
        }
        const int capacity = swr_get_out_samples(converter_.get(), static_cast<int>(count));
        if (capacity < 0) {
            return fail("Cannot convert the preview's sample rate.");
        }
        buffer_.resize(static_cast<std::size_t>(capacity) * channels_);
        auto* out = reinterpret_cast<std::uint8_t*>(buffer_.data());
        const auto* in = reinterpret_cast<const std::uint8_t*>(raw_.data());
        int converted = 0;
        if (count > 0) {
            converted = swr_convert(converter_.get(), &out, capacity, &in, static_cast<int>(count));
        } else {
            // The source has ended: drain the converter.
            converted = swr_convert(converter_.get(), &out, capacity, nullptr, 0);
            flushed_ = converted <= 0;
        }
        if (converted < 0) {
            return fail("Cannot convert the preview's sample rate.");
        }
        buffer_.resize(static_cast<std::size_t>(converted) * channels_);
        return {};
    }

    AudioReader reader_;
    std::uint32_t source_rate_ = 0;
    std::uint32_t rate_ = 0;
    std::uint32_t channels_ = 0;
    std::unique_ptr<SwrContext, SwrFreer> converter_;
    std::vector<float> raw_;
    std::vector<float> buffer_;
    std::size_t offset_ = 0;
    std::uint64_t position_ = 0;
    bool source_done_ = false;
    bool flushed_ = false;
};

// Segments in source frames as segments in preview frames.
std::vector<StreamSegment> at_rate(std::vector<StreamSegment> segments, double scale)
{
    if (scale != 1) {
        for (StreamSegment& segment : segments) {
            segment.source_frame = static_cast<std::uint64_t>(std::llround(static_cast<double>(segment.source_frame) * scale));
        }
    }
    return segments;
}

}

std::vector<StreamSegment> stream_segments(const RenderPlan& plan)
{
    // Every frame at which the time or the pitch ratio changes.
    std::vector<std::uint64_t> starts { 0 };
    for (const TimeAnchor& anchor : plan.time_map) {
        starts.push_back(anchor.source_frame);
    }
    for (const PitchAnchor& anchor : plan.pitch_map) {
        starts.push_back(anchor.source_frame);
    }
    std::ranges::sort(starts);
    starts.erase(std::ranges::unique(starts).begin(), starts.end());

    const auto time_at = [&](std::uint64_t frame) {
        TimeAnchor before {};
        for (const TimeAnchor& anchor : plan.time_map) {
            if (anchor.source_frame > frame) {
                if (anchor.source_frame > before.source_frame) {
                    return static_cast<double>(anchor.target_frame - before.target_frame)
                        / static_cast<double>(anchor.source_frame - before.source_frame);
                }
                break;
            }
            before = anchor;
        }
        return plan.time_ratio;
    };
    const auto frequency_at = [&](std::uint64_t frame) {
        double ratio = plan.frequency_ratio;
        for (const PitchAnchor& anchor : plan.pitch_map) {
            if (anchor.source_frame > frame) {
                break;
            }
            ratio = plan.frequency_ratio * (plan.pitch_kind == MapKind::pitch ? std::exp2(anchor.value / 12.0) : anchor.value);
        }
        return ratio;
    };
    std::vector<StreamSegment> segments;
    for (const std::uint64_t start : starts) {
        const StreamSegment segment { start, time_at(start), frequency_at(start) };
        if (segments.empty() || segments.back().time_ratio != segment.time_ratio
            || segments.back().frequency_ratio != segment.frequency_ratio) {
            segments.push_back(segment);
        }
    }
    return segments;
}

struct StretchStream::State {
    std::optional<Feed> reader;  // the source at the preview rate
    double scale = 1;  // preview frames per source frame
    std::uint32_t sample_rate = 0;
    std::uint32_t channels = 0;
    StreamSettings settings;
    std::shared_ptr<SilentLogger> logger = std::make_shared<SilentLogger>();
    std::unique_ptr<RubberBandStretcher> stretcher;
    bool restart_pending = false;
    double applied_time = 0;
    double applied_frequency = 0;

    std::vector<float> input;  // interleaved
    std::vector<std::vector<float>> planar;
    std::vector<float*> pointers;
    std::vector<float> fifo;  // interleaved output not yet produced
    std::size_t fifo_offset = 0;  // in frames

    double position = 0;
    double ideal = 0;  // output frames the input so far should give
    double produced = 0;  // output frames kept since the last restart
    std::size_t to_drop = 0;
    bool input_done = false;
    bool finished = false;
    std::size_t fade_length = 0;
    std::size_t faded = 0;  // frames of the current fade-in already produced

    [[nodiscard]] const StreamSegment& segment(double frame) const { return segment_at(settings.segments, frame); }

    Result<void> restart_at(std::uint64_t frame)
    {
        if (auto moved = reader->seek(frame); !moved) {
            return moved;
        }
        position = static_cast<double>(reader->position());
        fifo.clear();
        fifo_offset = 0;
        input_done = false;
        finished = false;
        faded = 0;
        ideal = 0;
        produced = 0;
        restart_pending = false;
        stretcher.reset();
        if (settings.original) {
            return {};
        }
        RubberBandStretcher::Options options = RubberBandStretcher::OptionEngineFiner | RubberBandStretcher::OptionProcessRealTime;
        if (settings.preserve_formants) {
            options |= RubberBandStretcher::OptionFormantPreserved;
        }
        if (settings.centre_focus && channels == 2) {
            options |= RubberBandStretcher::OptionChannelsTogether;
        }
        if (settings.short_window) {
            options |= RubberBandStretcher::OptionWindowShort;
        }
        if (settings.pitch_hq) {
            options |= RubberBandStretcher::OptionPitchHighQuality;
        }
        const StreamSegment& current = segment(position);
        stretcher = std::make_unique<RubberBandStretcher>(sample_rate, channels, logger, options, current.time_ratio, current.frequency_ratio);
        stretcher->setDebugLevel(0);
        stretcher->setMaxProcessSize(block_frames);
        applied_time = current.time_ratio;
        applied_frequency = current.frequency_ratio;
        // As for real-time file rendering: pad the start and drop the start delay.
        for (auto& channel : planar) {
            std::ranges::fill(channel, 0.0f);
        }
        std::size_t to_pad = stretcher->getPreferredStartPad();
        while (to_pad > 0) {
            const std::size_t pad = std::min(to_pad, block_frames);
            stretcher->process(pointers.data(), pad, false);
            to_pad -= pad;
        }
        to_drop = stretcher->getStartDelay();
        return {};
    }

    void append(const float* const* channel_data, std::size_t frames)
    {
        // Like real-time file rendering, stop at the ideal length once the input has ended.
        if (input_done) {
            frames = static_cast<std::size_t>(std::clamp(std::ceil(ideal - produced), 0.0, static_cast<double>(frames)));
        }
        produced += static_cast<double>(frames);
        const std::size_t base = fifo.size();
        fifo.resize(base + frames * channels);
        for (std::size_t i = 0; i < frames; ++i) {
            for (std::uint32_t c = 0; c < channels; ++c) {
                fifo[base + i * channels + c] = channel_data[c][i];
            }
        }
    }

    Result<void> step()
    {
        if (settings.original) {
            const auto count = reader->read(input.data(), block_frames);
            if (!count) {
                return std::unexpected(count.error());
            }
            fifo.insert(fifo.end(), input.begin(), input.begin() + static_cast<std::ptrdiff_t>(*count * channels));
            finished = *count < block_frames;
            return {};
        }
        const auto at = static_cast<double>(reader->position());
        const StreamSegment& current = segment(at);
        if (current.time_ratio != applied_time) {
            stretcher->setTimeRatio(current.time_ratio);
            applied_time = current.time_ratio;
        }
        if (current.frequency_ratio != applied_frequency) {
            stretcher->setPitchScale(current.frequency_ratio);
            applied_frequency = current.frequency_ratio;
        }
        if (!input_done) {
            std::size_t this_block = block_frames;
            auto next = std::ranges::upper_bound(settings.segments, reader->position(), {}, &StreamSegment::source_frame);
            if (next != settings.segments.end()) {
                this_block = static_cast<std::size_t>(std::min<std::uint64_t>(this_block, next->source_frame - reader->position()));
            }
            const auto count = reader->read(input.data(), this_block);
            if (!count) {
                return std::unexpected(count.error());
            }
            for (std::size_t i = 0; i < *count; ++i) {
                for (std::uint32_t c = 0; c < channels; ++c) {
                    planar[c][i] = input[i * channels + c];
                }
            }
            input_done = *count < this_block;
            ideal += static_cast<double>(*count) * current.time_ratio;
            stretcher->process(pointers.data(), *count, input_done);
        }
        int available = 0;
        while ((available = stretcher->available()) > 0) {
            const std::size_t take = std::min(static_cast<std::size_t>(available), block_frames);
            stretcher->retrieve(pointers.data(), take);
            if (to_drop > 0) {
                const std::size_t drop = std::min(to_drop, take);
                to_drop -= drop;
                if (drop < take) {
                    std::vector<const float*> rest;
                    for (const auto& channel : planar) {
                        rest.push_back(channel.data() + drop);
                    }
                    append(rest.data(), take - drop);
                }
                continue;
            }
            append(pointers.data(), take);
        }
        if (input_done && available <= 0) {
            finished = true;
        }
        return {};
    }
};

StretchStream::StretchStream(std::unique_ptr<State> state)
    : state_(std::move(state))
{
}
StretchStream::StretchStream(StretchStream&&) noexcept = default;
StretchStream& StretchStream::operator=(StretchStream&&) noexcept = default;
StretchStream::~StretchStream() = default;

Result<StretchStream> StretchStream::open(const std::filesystem::path& path, StreamSettings settings)
{
    if (settings.segments.empty() || settings.segments.front().source_frame != 0) {
        return fail("Preview segments must start at the first frame.");
    }
    auto reader = Feed::open(path);
    if (!reader) {
        return fail(reader.error());
    }
    auto state = std::make_unique<State>();
    state->sample_rate = reader->rate();
    state->channels = reader->channels();
    state->scale = static_cast<double>(reader->rate()) / reader->source_rate();
    state->reader = std::move(*reader);
    settings.segments = at_rate(std::move(settings.segments), state->scale);
    state->settings = std::move(settings);
    state->input.resize(block_frames * state->channels);
    state->planar.assign(state->channels, std::vector<float>(block_frames));
    for (auto& channel : state->planar) {
        state->pointers.push_back(channel.data());
    }
    state->fade_length = state->sample_rate / 100;
    if (auto ready = state->restart_at(0); !ready) {
        return fail(ready.error());
    }
    return StretchStream(std::move(state));
}

std::uint32_t StretchStream::sample_rate() const noexcept { return state_->sample_rate; }
std::uint32_t StretchStream::channels() const noexcept { return state_->channels; }
std::uint32_t StretchStream::source_rate() const noexcept { return state_->reader->source_rate(); }

bool StretchStream::configure(StreamSettings settings)
{
    State& s = *state_;
    if (settings.segments.empty() || settings.segments.front().source_frame != 0) {
        return false;
    }
    settings.segments = at_rate(std::move(settings.segments), s.scale);
    const StreamSettings& old = s.settings;
    const bool restart = settings.original != old.original
        || (!settings.original
            && (settings.short_window != old.short_window || settings.centre_focus != old.centre_focus || settings.pitch_hq != old.pitch_hq));
    if (!restart && s.stretcher && settings.preserve_formants != old.preserve_formants) {
        s.stretcher->setFormantOption(
            settings.preserve_formants ? RubberBandStretcher::OptionFormantPreserved : RubberBandStretcher::OptionFormantShifted);
    }
    s.settings = std::move(settings);
    s.restart_pending = s.restart_pending || restart;
    return restart;
}

Result<void> StretchStream::seek(std::uint64_t frame)
{
    return state_->restart_at(static_cast<std::uint64_t>(std::llround(static_cast<double>(frame) * state_->scale)));
}

Result<std::size_t> StretchStream::produce(float* interleaved, std::size_t frames)
{
    State& s = *state_;
    if (s.restart_pending) {
        if (auto restarted = s.restart_at(static_cast<std::uint64_t>(std::llround(s.position))); !restarted) {
            return std::unexpected(restarted.error());
        }
    }
    const std::uint32_t channels = s.channels;
    std::size_t done = 0;
    while (done < frames) {
        const std::size_t ready = s.fifo.size() / channels - s.fifo_offset;
        if (ready == 0) {
            s.fifo.clear();
            s.fifo_offset = 0;
            if (s.finished) {
                break;
            }
            if (auto stepped = s.step(); !stepped) {
                return std::unexpected(stepped.error());
            }
            continue;
        }
        const std::size_t take = std::min(ready, frames - done);
        const float* from = s.fifo.data() + s.fifo_offset * channels;
        float* to = interleaved + done * channels;
        for (std::size_t i = 0; i < take; ++i) {
            const float gain = s.faded < s.fade_length ? static_cast<float>(s.faded) / static_cast<float>(s.fade_length) : 1.0f;
            if (s.faded < s.fade_length) {
                ++s.faded;
            }
            for (std::uint32_t c = 0; c < channels; ++c) {
                to[i * channels + c] = std::clamp(from[i * channels + c] * gain, -1.0f, 1.0f);
            }
        }
        s.fifo_offset += take;
        s.position += static_cast<double>(take) * speed();
        done += take;
    }
    return done;
}

double StretchStream::source_position() const noexcept { return state_->position / state_->scale; }

double StretchStream::speed() const noexcept
{
    const State& s = *state_;
    return s.settings.original ? 1.0 : 1.0 / s.segment(s.position).time_ratio;
}

}
