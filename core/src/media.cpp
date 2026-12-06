#include <audiostretch/media.hpp>

#include <audiostretch/loudness.hpp>

#include "platform.hpp"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/audio_fifo.h>
#include <libavutil/channel_layout.h>
#include <libavutil/opt.h>
#include <libavutil/version.h>
#include <libswresample/swresample.h>
}

#include <algorithm>
#include <array>
#include <format>
#include <mutex>
#include <optional>
#include <thread>

namespace audiostretch {

namespace {

std::unexpected<std::string> fail(std::string message)
{
    return std::unexpected(std::move(message));
}

std::string av_error(int code)
{
    std::array<char, AV_ERROR_MAX_STRING_SIZE> text {};
    av_strerror(code, text.data(), text.size());
    return text.data();
}

void quiet_ffmpeg()
{
    static std::once_flag once;
    std::call_once(once, [] { av_log_set_level(AV_LOG_QUIET); });
}

std::string utf8_path(const std::filesystem::path& path)
{
    const std::u8string text = path.u8string();
    return std::string(text.begin(), text.end());
}

bool is_lossless(std::string_view codec)
{
    static constexpr std::array lossless { "flac", "alac", "wavpack", "ape", "tta", "truehd", "mlp" };
    return codec.starts_with("pcm_") || std::ranges::find(lossless, codec) != lossless.end();
}

struct FormatCloser {
    void operator()(AVFormatContext* context) const noexcept { avformat_close_input(&context); }
};
struct CodecFreer {
    void operator()(AVCodecContext* context) const noexcept { avcodec_free_context(&context); }
};
struct SwrFreer {
    void operator()(SwrContext* context) const noexcept { swr_free(&context); }
};
struct FrameFreer {
    void operator()(AVFrame* frame) const noexcept { av_frame_free(&frame); }
};
struct PacketFreer {
    void operator()(AVPacket* packet) const noexcept { av_packet_free(&packet); }
};
struct FifoFreer {
    void operator()(AVAudioFifo* fifo) const noexcept { av_audio_fifo_free(fifo); }
};
struct OutputCloser {
    void operator()(AVFormatContext* context) const noexcept
    {
        if (context->pb) {
            avio_closep(&context->pb);
        }
        avformat_free_context(context);
    }
};

using FramePtr = std::unique_ptr<AVFrame, FrameFreer>;
using PacketPtr = std::unique_ptr<AVPacket, PacketFreer>;

}

struct AudioReader::State {
    std::filesystem::path path;
    std::unique_ptr<AVFormatContext, FormatCloser> format;
    std::unique_ptr<AVCodecContext, CodecFreer> codec;
    std::unique_ptr<SwrContext, SwrFreer> resampler;
    PacketPtr packet { av_packet_alloc() };
    FramePtr frame { av_frame_alloc() };
    int stream = -1;
    std::uint32_t sample_rate = 0;
    std::uint32_t channels = 0;
    std::uint32_t bit_depth = 0;
    std::string codec_name;
    std::string title;
    bool lossy = false;
    double estimated = 0;
    AVChannelLayout layout {};
    int resampler_format = -1;
    std::vector<float> pending;  // converted frames not yet returned
    std::size_t pending_offset = 0;  // in floats
    bool flushed = false;
    bool finished = false;
    std::uint64_t position = 0;  // frame index of the next frame read() returns
    std::optional<std::uint64_t> align_to;  // after a container seek: the frame to resume at

    ~State() { av_channel_layout_uninit(&layout); }

    Result<void> configure_resampler(const AVFrame& decoded)
    {
        if (static_cast<std::uint32_t>(decoded.sample_rate) != sample_rate
            || static_cast<std::uint32_t>(decoded.ch_layout.nb_channels) != channels) {
            return fail("The audio changes sample rate or channel count partway through. AudioStretch cannot process it.");
        }
        if (resampler && decoded.format == resampler_format) {
            return {};
        }
        // Same rate and channel count, so this only converts the sample format and interleaves.
        AVChannelLayout in {};
        if (decoded.ch_layout.order == AV_CHANNEL_ORDER_UNSPEC) {
            av_channel_layout_default(&in, static_cast<int>(channels));
        } else {
            av_channel_layout_copy(&in, &decoded.ch_layout);
        }
        SwrContext* context = nullptr;
        const int status = swr_alloc_set_opts2(&context, &in, AV_SAMPLE_FMT_FLT, static_cast<int>(sample_rate), &in,
            static_cast<AVSampleFormat>(decoded.format), static_cast<int>(sample_rate), 0, nullptr);
        av_channel_layout_uninit(&in);
        if (status < 0 || !context) {
            return fail("Cannot prepare the audio converter: " + av_error(status));
        }
        resampler.reset(context);
        if (const int init = swr_init(context); init < 0) {
            return fail("Cannot prepare the audio converter: " + av_error(init));
        }
        resampler_format = decoded.format;
        return {};
    }

    Result<void> append(const AVFrame& decoded)
    {
        if (auto ready = configure_resampler(decoded); !ready) {
            return ready;
        }
        const std::size_t base = pending.size();
        pending.resize(base + static_cast<std::size_t>(decoded.nb_samples) * channels);
        auto* out = reinterpret_cast<std::uint8_t*>(pending.data() + base);
        const int converted = swr_convert(resampler.get(), &out, decoded.nb_samples,
            const_cast<const std::uint8_t**>(decoded.extended_data), decoded.nb_samples);
        if (converted < 0) {
            return fail("Cannot convert decoded audio: " + av_error(converted));
        }
        pending.resize(base + static_cast<std::size_t>(converted) * channels);
        return {};
    }

    // After a container seek: false drops a decoded frame that ends before the target; otherwise
    // `skip` is how many of its frames precede the target, and the position is set.
    bool align(const AVFrame& decoded, std::size_t& skip)
    {
        const std::uint64_t target = *align_to;
        const AVStream* st = format->streams[stream];
        if (decoded.best_effort_timestamp == AV_NOPTS_VALUE) {
            position = target;
            align_to.reset();
            return true;
        }
        const std::int64_t start = st->start_time == AV_NOPTS_VALUE ? 0 : st->start_time;
        const std::int64_t at = av_rescale_q(decoded.best_effort_timestamp - start, st->time_base,
            AVRational { 1, static_cast<int>(sample_rate) });
        if (at + decoded.nb_samples <= static_cast<std::int64_t>(target)) {
            return false;
        }
        skip = at < static_cast<std::int64_t>(target) ? static_cast<std::size_t>(static_cast<std::int64_t>(target) - at) : 0;
        position = static_cast<std::uint64_t>(std::max<std::int64_t>(at, static_cast<std::int64_t>(target)));
        align_to.reset();
        return true;
    }

    // Decodes until more frames are pending or the stream ends.
    Result<void> decode_more()
    {
        while (!finished) {
            int status = avcodec_receive_frame(codec.get(), frame.get());
            if (status == 0) {
                std::size_t skip = 0;
                if (align_to && !align(*frame, skip)) {
                    av_frame_unref(frame.get());
                    continue;
                }
                auto appended = append(*frame);
                av_frame_unref(frame.get());
                if (!appended) {
                    return appended;
                }
                pending_offset = std::min(pending.size(), pending_offset + skip * channels);
                if (pending.size() > pending_offset) {
                    return {};
                }
                continue;
            }
            if (status == AVERROR_EOF) {
                finished = true;
                return {};
            }
            if (status != AVERROR(EAGAIN)) {
                return fail("Cannot decode the audio: " + av_error(status));
            }
            if (flushed) {
                finished = true;
                return {};
            }
            status = av_read_frame(format.get(), packet.get());
            if (status == AVERROR_EOF) {
                flushed = true;
                status = avcodec_send_packet(codec.get(), nullptr);
            } else if (status < 0) {
                return fail("Cannot read the audio file: " + av_error(status));
            } else {
                if (packet->stream_index == stream) {
                    status = avcodec_send_packet(codec.get(), packet.get());
                    // A damaged packet is skipped, as the ffmpeg tool does.
                    if (status == AVERROR_INVALIDDATA) {
                        status = 0;
                    }
                }
                av_packet_unref(packet.get());
            }
            if (status < 0 && status != AVERROR_EOF) {
                return fail("Cannot decode the audio: " + av_error(status));
            }
        }
        return {};
    }
};

AudioReader::AudioReader(std::unique_ptr<State> state)
    : state_(std::move(state))
{
}
AudioReader::AudioReader(AudioReader&&) noexcept = default;
AudioReader& AudioReader::operator=(AudioReader&&) noexcept = default;
AudioReader::~AudioReader() = default;

namespace {

// Whether `text` is well-formed UTF-8, so it can go into JSON and file names.
bool valid_utf8(std::string_view text) noexcept
{
    for (std::size_t i = 0; i < text.size();) {
        const auto lead = static_cast<unsigned char>(text[i]);
        const std::size_t length = lead < 0x80 ? 1 : (lead >> 5) == 0x6 ? 2 : (lead >> 4) == 0xE ? 3 : (lead >> 3) == 0x1E ? 4 : 0;
        if (length == 0 || i + length > text.size() || (length == 2 && lead < 0xC2)) {
            return false;
        }
        std::uint32_t code = length == 1 ? lead : lead & (0x7F >> length);
        for (std::size_t k = 1; k < length; ++k) {
            const auto next = static_cast<unsigned char>(text[i + k]);
            if ((next & 0xC0) != 0x80) {
                return false;
            }
            code = code << 6 | (next & 0x3F);
        }
        if ((length == 3 && (code < 0x800 || (code >= 0xD800 && code <= 0xDFFF))) || (length == 4 && (code < 0x10000 || code > 0x10FFFF))) {
            return false;
        }
        i += length;
    }
    return true;
}

// The title tag of the container, or of the audio stream (Ogg keeps tags there), trimmed.
std::string title_tag(const AVFormatContext& format, const AVStream& stream)
{
    for (const AVDictionary* metadata : { static_cast<const AVDictionary*>(format.metadata), static_cast<const AVDictionary*>(stream.metadata) }) {
        const AVDictionaryEntry* entry = av_dict_get(metadata, "title", nullptr, 0);
        if (!entry || !entry->value) {
            continue;
        }
        std::string_view text = entry->value;
        constexpr std::string_view space = " \t\r\n";
        const auto first = text.find_first_not_of(space);
        if (first == std::string_view::npos) {
            continue;
        }
        text = text.substr(first, text.find_last_not_of(space) - first + 1);
        if (valid_utf8(text)) {
            return std::string(text);
        }
    }
    return {};
}

}

Result<AudioReader> AudioReader::open(const std::filesystem::path& path)
{
    quiet_ffmpeg();
    std::error_code error;
    if (!std::filesystem::is_regular_file(path, error)) {
        return fail("The audio file does not exist.");
    }
    auto state = std::make_unique<State>();
    state->path = path;
    AVFormatContext* format = nullptr;
    if (const int status = avformat_open_input(&format, utf8_path(path).c_str(), nullptr, nullptr); status < 0) {
        return fail("Cannot open the audio file: " + av_error(status));
    }
    state->format.reset(format);
    if (const int status = avformat_find_stream_info(format, nullptr); status < 0) {
        return fail("Cannot read the audio file's streams: " + av_error(status));
    }
    for (unsigned i = 0; i < format->nb_streams; ++i) {
        if (format->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_AUDIO) {
            state->stream = static_cast<int>(i);
            break;
        }
    }
    if (state->stream < 0) {
        return fail("The file has no audio stream.");
    }
    for (unsigned i = 0; i < format->nb_streams; ++i) {
        if (static_cast<int>(i) != state->stream) {
            format->streams[i]->discard = AVDISCARD_ALL;
        }
    }
    const AVStream* stream = format->streams[state->stream];
    state->title = title_tag(*format, *stream);
    const AVCodecParameters* parameters = stream->codecpar;
    const AVCodec* decoder = avcodec_find_decoder(parameters->codec_id);
    if (!decoder) {
        return fail(std::format("No decoder is available for {} audio.", avcodec_get_name(parameters->codec_id)));
    }
    state->codec.reset(avcodec_alloc_context3(decoder));
    if (!state->codec) {
        return fail("Out of memory.");
    }
    if (const int status = avcodec_parameters_to_context(state->codec.get(), parameters); status < 0) {
        return fail("Cannot prepare the decoder: " + av_error(status));
    }
    if (const int status = avcodec_open2(state->codec.get(), decoder, nullptr); status < 0) {
        return fail("Cannot open the decoder: " + av_error(status));
    }
    state->sample_rate = static_cast<std::uint32_t>(std::max(0, state->codec->sample_rate));
    state->channels = static_cast<std::uint32_t>(std::max(0, state->codec->ch_layout.nb_channels));
    state->bit_depth = static_cast<std::uint32_t>(std::max({ 0, parameters->bits_per_raw_sample, parameters->bits_per_coded_sample }));
    state->codec_name = avcodec_get_name(parameters->codec_id);
    state->lossy = !is_lossless(state->codec_name);
    if (!state->lossy && state->bit_depth == 0) {
        state->bit_depth = static_cast<std::uint32_t>(av_get_bytes_per_sample(state->codec->sample_fmt) * 8);
    }
    if (state->lossy) {
        state->bit_depth = 0;
    }
    if (stream->duration > 0 && stream->time_base.den > 0) {
        state->estimated = static_cast<double>(stream->duration) * av_q2d(stream->time_base);
    } else if (format->duration > 0) {
        state->estimated = static_cast<double>(format->duration) / AV_TIME_BASE;
    }
    return AudioReader(std::move(state));
}

std::uint32_t AudioReader::sample_rate() const noexcept { return state_->sample_rate; }
std::uint32_t AudioReader::channels() const noexcept { return state_->channels; }
std::uint32_t AudioReader::bit_depth() const noexcept { return state_->bit_depth; }
const std::string& AudioReader::codec() const noexcept { return state_->codec_name; }
const std::string& AudioReader::title() const noexcept { return state_->title; }
bool AudioReader::lossy() const noexcept { return state_->lossy; }
double AudioReader::estimated_duration() const noexcept { return state_->estimated; }

Result<std::size_t> AudioReader::read(float* interleaved, std::size_t frames)
{
    State& s = *state_;
    std::size_t done = 0;
    while (done < frames) {
        if (s.pending_offset == s.pending.size()) {
            s.pending.clear();
            s.pending_offset = 0;
            if (s.finished) {
                break;
            }
            if (auto more = s.decode_more(); !more) {
                return fail(more.error());
            }
            continue;
        }
        const std::size_t available = (s.pending.size() - s.pending_offset) / s.channels;
        const std::size_t take = std::min(available, frames - done);
        std::copy_n(s.pending.data() + s.pending_offset, take * s.channels, interleaved + done * s.channels);
        s.pending_offset += take * s.channels;
        done += take;
    }
    s.position += done;
    return done;
}

std::uint64_t AudioReader::position() const noexcept { return state_->align_to.value_or(state_->position); }

Result<void> AudioReader::seek(std::uint64_t frame)
{
    if (frame == 0) {
        return rewind();
    }
    State& s = *state_;
    const AVStream* st = s.format->streams[s.stream];
    std::int64_t timestamp = av_rescale_q(static_cast<std::int64_t>(frame), AVRational { 1, static_cast<int>(s.sample_rate) }, st->time_base);
    if (st->start_time != AV_NOPTS_VALUE) {
        timestamp += st->start_time;
    }
    if (av_seek_frame(s.format.get(), s.stream, timestamp, AVSEEK_FLAG_BACKWARD) >= 0) {
        avcodec_flush_buffers(s.codec.get());
        s.pending.clear();
        s.pending_offset = 0;
        s.flushed = false;
        s.finished = false;
        s.align_to = frame;
        return {};
    }
    // No seekable index: decode from the start and discard up to the frame.
    if (auto rewound = rewind(); !rewound) {
        return rewound;
    }
    std::vector<float> scratch(std::size_t { 8192 } * state_->channels);
    while (state_->position < frame) {
        const auto count = read(scratch.data(), static_cast<std::size_t>(std::min<std::uint64_t>(8192, frame - state_->position)));
        if (!count) {
            return fail(count.error());
        }
        if (*count == 0) {
            break;
        }
    }
    return {};
}

Result<void> AudioReader::rewind()
{
    // Reopening, rather than seeking, reapplies encoder delay and gapless trimming exactly as on the
    // first pass, so every pass decodes the same frames.
    auto reopened = open(state_->path);
    if (!reopened) {
        return fail(reopened.error());
    }
    *this = std::move(*reopened);
    return {};
}

struct AudioWriter::State {
    std::unique_ptr<AVFormatContext, OutputCloser> format;
    std::unique_ptr<AVCodecContext, CodecFreer> codec;
    std::unique_ptr<SwrContext, SwrFreer> converter;
    std::unique_ptr<AVAudioFifo, FifoFreer> fifo;
    PacketPtr packet { av_packet_alloc() };
    FramePtr frame { av_frame_alloc() };
    AVStream* stream = nullptr;
    std::uint32_t channels = 0;
    int frame_size = 4096;
    std::int64_t next_pts = 0;
    std::vector<std::uint8_t*> planes;
    std::vector<std::uint8_t> converted;
    bool finished = false;

    Result<void> drain_packets()
    {
        while (true) {
            const int status = avcodec_receive_packet(codec.get(), packet.get());
            if (status == AVERROR(EAGAIN) || status == AVERROR_EOF) {
                return {};
            }
            if (status < 0) {
                return fail("Cannot encode the output: " + av_error(status));
            }
            av_packet_rescale_ts(packet.get(), codec->time_base, stream->time_base);
            packet->stream_index = stream->index;
            const int written = av_interleaved_write_frame(format.get(), packet.get());
            if (written < 0) {
                return fail("Cannot write the output file: " + av_error(written));
            }
        }
    }

    Result<void> encode_from_fifo(bool final)
    {
        while (av_audio_fifo_size(fifo.get()) >= frame_size || (final && av_audio_fifo_size(fifo.get()) > 0)) {
            const int count = std::min(frame_size, av_audio_fifo_size(fifo.get()));
            av_frame_unref(frame.get());
            frame->nb_samples = count;
            frame->format = codec->sample_fmt;
            frame->sample_rate = codec->sample_rate;
            av_channel_layout_copy(&frame->ch_layout, &codec->ch_layout);
            if (const int status = av_frame_get_buffer(frame.get(), 0); status < 0) {
                return fail("Cannot allocate output audio: " + av_error(status));
            }
            if (av_audio_fifo_read(fifo.get(), reinterpret_cast<void**>(frame->data), count) != count) {
                return fail("Cannot buffer output audio.");
            }
            frame->pts = next_pts;
            next_pts += count;
            if (const int status = avcodec_send_frame(codec.get(), frame.get()); status < 0) {
                return fail("Cannot encode the output: " + av_error(status));
            }
            if (auto drained = drain_packets(); !drained) {
                return drained;
            }
        }
        return {};
    }
};

AudioWriter::AudioWriter(std::unique_ptr<State> state)
    : state_(std::move(state))
{
}
AudioWriter::AudioWriter(AudioWriter&&) noexcept = default;
AudioWriter& AudioWriter::operator=(AudioWriter&&) noexcept = default;
AudioWriter::~AudioWriter() = default;

Result<AudioWriter> AudioWriter::create(const std::filesystem::path& path, Container container, Encoding encoding,
    std::uint32_t sample_rate, std::uint32_t channels)
{
    quiet_ffmpeg();
    if (!supports(container, encoding)) {
        return fail("FLAC output supports 24-bit and 16-bit precision.");
    }
    auto state = std::make_unique<State>();
    state->channels = channels;
    const std::string name = utf8_path(path);
    AVFormatContext* format = nullptr;
    const char* muxer = container == Container::wav ? "wav" : "flac";
    if (const int status = avformat_alloc_output_context2(&format, nullptr, muxer, name.c_str()); status < 0 || !format) {
        return fail("Cannot prepare the output file: " + av_error(status));
    }
    state->format.reset(format);
    format->flags |= AVFMT_FLAG_BITEXACT;

    AVCodecID codec_id = AV_CODEC_ID_FLAC;
    AVSampleFormat sample_format = encoding == Encoding::pcm16 ? AV_SAMPLE_FMT_S16 : AV_SAMPLE_FMT_S32;
    if (container == Container::wav) {
        codec_id = encoding == Encoding::float32 ? AV_CODEC_ID_PCM_F32LE
            : encoding == Encoding::pcm24        ? AV_CODEC_ID_PCM_S24LE
                                                 : AV_CODEC_ID_PCM_S16LE;
        if (encoding == Encoding::float32) {
            sample_format = AV_SAMPLE_FMT_FLT;
        }
    }
    const AVCodec* encoder = avcodec_find_encoder(codec_id);
    if (!encoder) {
        return fail("The output encoder is unavailable.");
    }
    state->codec.reset(avcodec_alloc_context3(encoder));
    AVCodecContext* codec = state->codec.get();
    codec->sample_fmt = sample_format;
    codec->sample_rate = static_cast<int>(sample_rate);
    codec->time_base = AVRational { 1, static_cast<int>(sample_rate) };
    av_channel_layout_default(&codec->ch_layout, static_cast<int>(channels));
    codec->bits_per_raw_sample = encoding == Encoding::pcm16 ? 16 : encoding == Encoding::pcm24 ? 24 : 32;
    codec->flags |= AV_CODEC_FLAG_BITEXACT;
    if (format->oformat->flags & AVFMT_GLOBALHEADER) {
        codec->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
    }
    if (codec_id == AV_CODEC_ID_FLAC) {
        codec->compression_level = 8;
    }
    if (const int status = avcodec_open2(codec, encoder, nullptr); status < 0) {
        return fail("Cannot open the output encoder: " + av_error(status));
    }
    if (codec->frame_size > 0 && !(encoder->capabilities & AV_CODEC_CAP_VARIABLE_FRAME_SIZE)) {
        state->frame_size = codec->frame_size;
    }

    state->stream = avformat_new_stream(format, nullptr);
    if (!state->stream) {
        return fail("Cannot prepare the output stream.");
    }
    state->stream->time_base = codec->time_base;
    if (const int status = avcodec_parameters_from_context(state->stream->codecpar, codec); status < 0) {
        return fail("Cannot prepare the output stream: " + av_error(status));
    }

    SwrContext* converter = nullptr;
    if (const int status = swr_alloc_set_opts2(&converter, &codec->ch_layout, sample_format, codec->sample_rate,
            &codec->ch_layout, AV_SAMPLE_FMT_FLT, codec->sample_rate, 0, nullptr);
        status < 0 || !converter) {
        return fail("Cannot prepare the output converter: " + av_error(status));
    }
    state->converter.reset(converter);
    if (encoding != Encoding::float32) {
        av_opt_set_int(converter, "dither_method", SWR_DITHER_TRIANGULAR, 0);
        if (encoding == Encoding::pcm24) {
            av_opt_set_int(converter, "output_sample_bits", 24, 0);
        }
    }
    if (const int status = swr_init(converter); status < 0) {
        return fail("Cannot prepare the output converter: " + av_error(status));
    }
    state->fifo.reset(av_audio_fifo_alloc(sample_format, static_cast<int>(channels), 8192));
    if (!state->fifo) {
        return fail("Out of memory.");
    }

    if (const int status = avio_open(&format->pb, name.c_str(), AVIO_FLAG_WRITE); status < 0) {
        return fail("Cannot create the output file: " + av_error(status));
    }
    AVDictionary* options = nullptr;
    if (container == Container::wav) {
        av_dict_set(&options, "rf64", "auto", 0);
    }
    const int header = avformat_write_header(format, &options);
    av_dict_free(&options);
    if (header < 0) {
        return fail("Cannot write the output header: " + av_error(header));
    }
    return AudioWriter(std::move(state));
}

Result<void> AudioWriter::write(const float* interleaved, std::size_t frames)
{
    State& s = *state_;
    if (frames == 0) {
        return {};
    }
    const int bytes = av_samples_get_buffer_size(nullptr, static_cast<int>(s.channels), static_cast<int>(frames), s.codec->sample_fmt, 1);
    s.converted.resize(static_cast<std::size_t>(std::max(bytes, 0)));
    std::uint8_t* out = s.converted.data();
    const auto* in = reinterpret_cast<const std::uint8_t*>(interleaved);
    const int converted = swr_convert(s.converter.get(), &out, static_cast<int>(frames), &in, static_cast<int>(frames));
    if (converted < 0) {
        return fail("Cannot convert output audio: " + av_error(converted));
    }
    void* data = s.converted.data();
    if (av_audio_fifo_write(s.fifo.get(), &data, converted) != converted) {
        return fail("Cannot buffer output audio.");
    }
    return s.encode_from_fifo(false);
}

Result<void> AudioWriter::finish()
{
    State& s = *state_;
    if (s.finished) {
        return {};
    }
    s.finished = true;
    if (auto flushed = s.encode_from_fifo(true); !flushed) {
        return flushed;
    }
    if (const int status = avcodec_send_frame(s.codec.get(), nullptr); status < 0 && status != AVERROR_EOF) {
        return fail("Cannot finish encoding: " + av_error(status));
    }
    if (auto drained = s.drain_packets(); !drained) {
        return drained;
    }
    if (const int status = av_write_trailer(s.format.get()); status < 0) {
        return fail("Cannot finish the output file: " + av_error(status));
    }
    if (const int status = avio_closep(&s.format->pb); status < 0) {
        return fail("Cannot close the output file: " + av_error(status));
    }
    return {};
}

Result<std::string> file_sha256(const std::filesystem::path& path, std::stop_token stop)
{
    return platform::sha256_file(path, stop);
}

Result<AudioInfo> probe(const std::filesystem::path& path, std::stop_token stop, const ProgressFunction& progress)
{
    auto reader = AudioReader::open(path);
    if (!reader) {
        return fail(reader.error());
    }
    if (reader->sample_rate() < 8000 || reader->sample_rate() > 192000 || reader->channels() < 1 || reader->channels() > 8) {
        return fail("Supported audio is 8–192 kHz with 1–8 channels. No resampling or channel conversion was performed.");
    }

    // Hash on a second thread while this one decodes; both read the same file once.
    Result<std::string> hash = std::string {};
    std::stop_source hash_stop;
    std::stop_callback forward(stop, [&] { hash_stop.request_stop(); });
    std::jthread hasher([&] { hash = platform::sha256_file(path, hash_stop.get_token()); });

    AudioInfo info;
    info.sample_rate = reader->sample_rate();
    info.channels = reader->channels();
    info.bit_depth = reader->bit_depth();
    info.codec = reader->codec();
    info.title = reader->title();
    info.lossy = reader->lossy();
    const double estimated_frames = reader->estimated_duration() * info.sample_rate;
    std::vector<float> scratch(std::size_t { 16384 } * info.channels);
    LoudnessMeter meter(info.sample_rate, info.channels);
    std::uint64_t frames = 0;
    while (true) {
        if (stop.stop_requested()) {
            hash_stop.request_stop();
            return fail(std::string(cancelled_message));
        }
        auto count = reader->read(scratch.data(), 16384);
        if (!count) {
            hash_stop.request_stop();
            return fail(count.error());
        }
        if (*count == 0) {
            break;
        }
        frames += *count;
        meter.add(scratch.data(), *count);
        if (frames > max_frame) {
            hash_stop.request_stop();
            return fail("AudioStretch supports 1 to 2,147,483,647 source frames. This source is longer.");
        }
        if (progress && estimated_frames > 0) {
            progress(std::min(0.99, static_cast<double>(frames) / estimated_frames));
        }
    }
    hasher.join();
    if (!hash) {
        return fail(hash.error());
    }
    if (frames == 0) {
        return fail("The audio stream contains no samples.");
    }
    info.frame_count = frames;
    info.duration = static_cast<double>(frames) / info.sample_rate;
    info.sha256 = std::move(*hash);
    info.loudness = meter.integrated();
    info.peak = meter.peak();
    return info;
}

std::vector<std::string> ffmpeg_versions()
{
    const auto text = [](std::string_view name, unsigned version) {
        return std::format("{} {}.{}.{}", name, AV_VERSION_MAJOR(version), AV_VERSION_MINOR(version), AV_VERSION_MICRO(version));
    };
    return {
        std::format("FFmpeg {}", av_version_info()),
        text("libavformat", avformat_version()),
        text("libavcodec", avcodec_version()),
        text("libswresample", swresample_version()),
        text("libavutil", avutil_version()),
    };
}

}
