// Measured acceptance for the full R3 frontend, ported from Jupiter AudioStretch 0.3.0's
// tests/verify_r3.py and tests/verify_audio.py. Synthetic signals do not replace listening to music.

#include <audiostretch/job.hpp>
#include <audiostretch/loudness.hpp>
#include <audiostretch/media.hpp>
#include <audiostretch/render.hpp>
#include <audiostretch/transform.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <complex>
#include <format>
#include <fstream>
#include <functional>
#include <numbers>
#include <random>

using namespace audiostretch;

namespace {

constexpr std::uint32_t rate = 44100;
constexpr double pi = std::numbers::pi;

class TempFolder {
public:
    TempFolder()
    {
        std::random_device random;
        path_ = std::filesystem::temp_directory_path() / std::format("audiostretch-test-{:08x}", random());
        std::filesystem::create_directories(path_);
    }
    ~TempFolder()
    {
        std::error_code ignored;
        std::filesystem::remove_all(path_, ignored);
    }
    const std::filesystem::path& path() const { return path_; }

private:
    std::filesystem::path path_;
};

void write_signal(const std::filesystem::path& path, double seconds, const std::function<double(std::size_t)>& sample,
    Encoding encoding = Encoding::pcm16, std::uint32_t sample_rate = rate, std::uint32_t channels = 1)
{
    const auto container = container_for(path).value();
    auto writer = AudioWriter::create(path, container, encoding, sample_rate, channels);
    REQUIRE(writer);
    const auto frames = static_cast<std::size_t>(seconds * sample_rate);
    std::vector<float> buffer;
    buffer.reserve(frames * channels);
    for (std::size_t i = 0; i < frames; ++i) {
        for (std::uint32_t c = 0; c < channels; ++c) {
            buffer.push_back(static_cast<float>(sample(i)));
        }
    }
    REQUIRE(writer->write(buffer.data(), frames));
    REQUIRE(writer->finish());
}

void write_tone(const std::filesystem::path& path, double frequency = 440, double amplitude = 0.3, double seconds = 6,
    Encoding encoding = Encoding::pcm16)
{
    write_signal(path, seconds, [=](std::size_t i) { return amplitude * std::sin(2 * pi * frequency * static_cast<double>(i) / rate); }, encoding);
}

// The first channel of a file as floats.
std::vector<float> samples(const std::filesystem::path& path)
{
    auto reader = AudioReader::open(path);
    REQUIRE(reader);
    const std::uint32_t channels = reader->channels();
    std::vector<float> buffer(4096 * channels);
    std::vector<float> mono;
    while (true) {
        const auto count = reader->read(buffer.data(), 4096);
        REQUIRE(count);
        if (*count == 0) {
            break;
        }
        for (std::size_t i = 0; i < *count; ++i) {
            mono.push_back(buffer[i * channels]);
        }
    }
    return mono;
}

double hz(const std::vector<float>& data, double start = 0.7, double end = 2.5)
{
    const auto first = static_cast<std::size_t>(start * rate);
    const auto last = std::min(data.size(), static_cast<std::size_t>(end * rate));
    std::vector<double> crossings;
    for (std::size_t i = first + 1; i < last; ++i) {
        if (data[i - 1] <= 0 && data[i] > 0) {
            crossings.push_back(static_cast<double>(i - 1) - data[i - 1] / (data[i] - data[i - 1]));
        }
    }
    REQUIRE(crossings.size() > 2);
    return static_cast<double>(crossings.size() - 1) * rate / (crossings.back() - crossings.front());
}

Result<RenderOutcome> render_file(const std::filesystem::path& input, const std::filesystem::path& output,
    const std::function<void(RenderRequest&)>& configure = {})
{
    RenderRequest request;
    request.input = input;
    request.output = output;
    request.encoding = container_for(output) == Container::flac ? Encoding::pcm24 : Encoding::float32;
    if (configure) {
        configure(request);
    }
    return render(request, {});
}

AudioInfo info_of(const std::filesystem::path& path)
{
    auto info = probe(path);
    REQUIRE(info);
    return *info;
}

}

TEST_CASE("constant transforms measure the expected pitch and duration", "[audio]")
{
    TempFolder temp;
    const auto source = temp.path() / "tone.wav";
    write_tone(source);
    const struct {
        const char* name;
        std::function<void(Transform&)> set;
        double duration;
        double pitch;
    } cases[] = {
        { "up12", [](Transform& t) { t.pitch_mode = PitchMode::semitones, t.pitch_value = 12; }, 6, 880 },
        { "down12", [](Transform& t) { t.pitch_mode = PitchMode::semitones, t.pitch_value = -12; }, 6, 220 },
        { "cents", [](Transform& t) { t.pitch_mode = PitchMode::cents, t.pitch_value = 700; }, 6, 440 * std::exp2(7.0 / 12) },
        { "frequency", [](Transform& t) { t.pitch_mode = PitchMode::frequency, t.pitch_value = 1.5; }, 6, 660 },
        { "bpm", [](Transform& t) { t.time_mode = TimeMode::bpm, t.source_bpm = 120, t.target_bpm = 150; }, 4.8, 440 },
        { "ratio", [](Transform& t) { t.time_mode = TimeMode::time_ratio, t.time_value = 1.25; }, 7.5, 440 },
        { "target", [](Transform& t) { t.time_mode = TimeMode::duration, t.time_value = 4.2; }, 4.2, 440 },
        { "speed", [](Transform& t) { t.time_mode = TimeMode::tempo_multiplier, t.time_value = 1.25; }, 4.8, 440 },
        { "combined", [](Transform& t) { t.time_mode = TimeMode::duration, t.time_value = 5, t.pitch_mode = PitchMode::semitones, t.pitch_value = 12; }, 5, 880 },
        { "realtime-hq", [](Transform& t) { t.realtime = true, t.pitch_hq = true, t.pitch_mode = PitchMode::semitones, t.pitch_value = 3; }, 6, 440 * std::exp2(0.25) },
        { "draft", [](Transform& t) { t.short_window = true, t.time_value = 20, t.debug = 1; }, 5, 440 },
    };
    for (const auto& c : cases) {
        INFO(c.name);
        const auto output = temp.path() / std::format("{}.wav", c.name);
        const auto outcome = render_file(source, output, [&](RenderRequest& r) { c.set(r.transform); });
        REQUIRE(outcome);
        CHECK(outcome->output.sha256 == file_sha256(output).value());
        CHECK(outcome->source.sha256 == file_sha256(source).value());
        const auto data = samples(output);
        CHECK(std::fabs(hz(data) - c.pitch) < 2);
        const double duration = static_cast<double>(data.size()) / rate;
        CHECK(std::fabs(duration - c.duration) < (outcome->plan.realtime ? 0.3 : 0.03));
    }
}

TEST_CASE("pitch and frequency maps change pitch at their anchors", "[audio]")
{
    TempFolder temp;
    const auto source = temp.path() / "tone.wav";
    write_tone(source);
    const AudioInfo info = info_of(source);
    for (const auto& [kind, text, initial] : { std::tuple { MapKind::pitch, "0 0\n88200 12\n176400 -12\n", 1.0 },
             std::tuple { MapKind::frequency, "0 1\n88200 2\n176400 0.5\n", std::exp2(0.25) } }) {
        const auto output = temp.path() / std::format("map{}.wav", static_cast<int>(kind));
        const auto outcome = render_file(source, output, [&](RenderRequest& r) {
            r.maps = import_map(text, kind, false, {}, info).value();
            if (initial != 1.0) {
                r.transform.pitch_mode = PitchMode::semitones;
                r.transform.pitch_value = 3;
            }
        });
        REQUIRE(outcome);
        CHECK(outcome->plan.realtime);
        const auto data = samples(output);
        CHECK(std::fabs(hz(data, 0.7, 1.5) - 440 * initial) < 2);
        CHECK(std::fabs(hz(data, 2.8, 3.6) - 880 * initial) < 2);
        CHECK(std::fabs(hz(data, 4.7, 5.5) - 220 * initial) < 2);
    }
}

TEST_CASE("time-map anchors move impulses to their targets", "[audio]")
{
    TempFolder temp;
    const auto source = temp.path() / "impulses.wav";
    write_signal(source, 6, [](std::size_t i) {
        const std::size_t second = i / rate;
        return second == 1 || second == 3 || second == 5 ? 0.7 * std::exp(-static_cast<double>(i % rate) / 80) * std::sin(2 * pi * 2000 * static_cast<double>(i) / rate) : 0.0;
    });
    const AudioInfo info = info_of(source);
    const auto output = temp.path() / "timemap.wav";
    const auto outcome = render_file(source, output, [&](RenderRequest& r) { r.maps = import_map("1 0.75\n3 3.25\n5 5.5\n", MapKind::time, true, {}, info).value(); });
    REQUIRE(outcome);
    CHECK(outcome->plan.time_map.front().source_frame != 0);
    const auto data = samples(output);
    for (const double expected : { 0.75, 3.25, 5.5 }) {
        const auto a = static_cast<std::size_t>((expected - 0.15) * rate);
        const auto b = static_cast<std::size_t>((expected + 0.15) * rate);
        const auto peak = std::max_element(data.begin() + static_cast<std::ptrdiff_t>(a), data.begin() + static_cast<std::ptrdiff_t>(b),
            [](float x, float y) { return std::fabs(x) < std::fabs(y); });
        const double at = static_cast<double>(peak - data.begin()) / rate;
        CHECK(std::fabs(at - expected) < 0.055);
    }
}

TEST_CASE("formant preservation keeps the vowel envelope", "[audio]")
{
    TempFolder temp;
    const auto vowel = temp.path() / "vowel.wav";
    std::vector<std::pair<double, double>> harmonics;
    for (int f = 100; f <= 3000; f += 100) {
        harmonics.emplace_back(f, std::exp(-std::pow((f - 700) / 130.0, 2)) + 0.65 * std::exp(-std::pow((f - 1300) / 180.0, 2)));
    }
    write_signal(vowel, 3, [&](std::size_t i) {
        double sum = 0;
        for (const auto& [f, amplitude] : harmonics) {
            sum += amplitude * std::sin(2 * pi * f * static_cast<double>(i) / rate);
        }
        return sum * 0.08;
    });
    const auto band = [](const std::vector<float>& data, std::initializer_list<double> frequencies) {
        double total = 0;
        for (const double f : frequencies) {
            std::complex<double> value;
            for (std::size_t i = 0; i < 8192; ++i) {
                const double window = 0.5 - 0.5 * std::cos(2 * pi * static_cast<double>(i) / 8191);
                value += static_cast<double>(data[rate + i]) * window * std::polar(1.0, -2 * pi * f * static_cast<double>(i) / rate);
            }
            total += std::norm(value);
        }
        return total;
    };
    const auto envelope = [&](const std::filesystem::path& path) {
        const auto data = samples(path);
        return band(data, { 600, 800, 1200 }) / band(data, { 2400, 2600, 2800 });
    };
    const auto plain = temp.path() / "plain.wav";
    const auto preserved = temp.path() / "preserved.wav";
    REQUIRE(render_file(vowel, plain, [](RenderRequest& r) { r.transform.pitch_mode = PitchMode::semitones, r.transform.pitch_value = 12; }));
    REQUIRE(render_file(vowel, preserved, [](RenderRequest& r) {
        r.transform.pitch_mode = PitchMode::semitones, r.transform.pitch_value = 12, r.transform.preserve_formants = true;
    }));
    CHECK(envelope(preserved) > envelope(plain) * 2);
}

TEST_CASE("clipping restarts at reduced gain or clamps", "[audio]")
{
    TempFolder temp;
    const auto loud = temp.path() / "loud.wav";
    write_tone(loud, 440, 1.2, 6, Encoding::float32);
    for (const bool clamp : { false, true }) {
        INFO(clamp);
        const auto output = temp.path() / std::format("clip{}.wav", clamp);
        const auto outcome = render_file(loud, output, [&](RenderRequest& r) {
            r.transform.pitch_mode = PitchMode::semitones, r.transform.pitch_value = 7, r.transform.clamp = clamp;
        });
        REQUIRE(outcome);
        const auto data = samples(output);
        CHECK(std::ranges::max(data, {}, [](float x) { return std::fabs(x); }) <= 1.00001f);
        CHECK(outcome->clipping_messages.empty() == clamp);
        if (!clamp) {
            CHECK(outcome->gain < 1);
        }
    }
}

TEST_CASE("loudness follows BS.1770 calibration")
{
    for (const std::uint32_t sample_rate : { 44100u, 48000u, 96000u }) {
        INFO(sample_rate);
        const auto measure = [&](std::uint32_t channels, double amplitude, double seconds) {
            LoudnessMeter meter(sample_rate, channels);
            const auto frames = static_cast<std::size_t>(seconds * sample_rate);
            std::vector<float> block(frames * channels);
            for (std::size_t i = 0; i < frames; ++i) {
                const double x = amplitude * std::sin(2 * pi * 997 * static_cast<double>(i) / sample_rate);
                for (std::uint32_t c = 0; c < channels; ++c) {
                    block[i * channels + c] = static_cast<float>(x);
                }
            }
            meter.add(block.data(), frames);
            return std::pair { meter.integrated(), meter.peak() };
        };
        // A full-scale 997 Hz sine in one channel reads -3.01 LUFS; the same at 0.1 in two reads -20.
        CHECK(std::fabs(measure(1, 1.0, 5).first + 3.01) < 0.05);
        CHECK(std::fabs(measure(2, 0.1, 5).first + 20.0) < 0.05);
        CHECK(std::fabs(measure(2, 0.1, 5).second - 0.1) < 1e-4);
        CHECK(std::isnan(measure(2, 0.0, 5).first));
        CHECK(std::isnan(measure(2, 0.5, 0.3).first));
    }
}

TEST_CASE("normalization gain is capped by the source peak")
{
    AudioInfo info;
    info.sample_rate = rate;
    info.channels = 2;
    info.frame_count = rate * 10;
    info.duration = 10;
    info.loudness = -30;
    info.peak = 0.5;  // -6.02 dBFS
    RenderRequest request;
    request.transform.normalize = true;
    auto planned = plan(request, info);
    REQUIRE(planned);
    // 14 dB would reach -16 LUFS, but the peak may rise only to -1 dBFS.
    CHECK(std::fabs(planned->input_gain_db - (-1 - 20 * std::log10(0.5))) < 1e-9);
    CHECK(std::ranges::any_of(planned->warnings, [](const std::string& w) { return w.contains("raised by"); }));
    info.loudness = -9;
    planned = plan(request, info);
    REQUIRE(planned);
    CHECK(std::fabs(planned->input_gain_db + 7) < 1e-9);
    CHECK(std::fabs(planned->input_gain - std::pow(10.0, -7.0 / 20)) < 1e-12);
    request.transform.normalize = false;
    planned = plan(request, info);
    REQUIRE(planned);
    CHECK(planned->input_gain == 1);
    request.output_rate = 4000;
    CHECK_FALSE(plan(request, info));
}

TEST_CASE("normalizing to -16 LUFS avoids the clipping restart", "[audio]")
{
    TempFolder temp;
    const auto loud = temp.path() / "loud.wav";
    write_tone(loud, 440, 1.2, 6, Encoding::float32);
    const auto output = temp.path() / "normalized.wav";
    const auto outcome = render_file(loud, output, [](RenderRequest& r) {
        r.transform.pitch_mode = PitchMode::semitones, r.transform.pitch_value = 7, r.transform.normalize = true;
    });
    REQUIRE(outcome);
    CHECK(outcome->clipping_messages.empty());
    CHECK(outcome->gain == 1);
    // A 1.2 sine at 440 Hz reads about -2.1 LUFS, so the source comes down about 13.9 dB.
    CHECK(std::fabs(outcome->plan.input_gain_db + 13.9) < 0.2);
    CHECK(std::fabs(outcome->output.loudness + 16) < 0.5);
    CHECK(outcome->receipt_json.contains("\"input_gain_db\""));
}

TEST_CASE("the output sample rate is converted before or after stretching", "[audio]")
{
    TempFolder temp;
    // Down: 96 kHz stereo to 44.1 kHz 16-bit; the stretch runs at 44.1 kHz.
    const auto high = temp.path() / "high.flac";
    write_signal(high, 3, [](std::size_t i) { return 0.3 * std::sin(2 * pi * 440 * static_cast<double>(i) / 96000); }, Encoding::pcm24, 96000, 2);
    const auto down = temp.path() / "down.wav";
    const auto lowered = render_file(high, down, [](RenderRequest& r) {
        r.encoding = Encoding::pcm16, r.output_rate = 44100, r.transform.time_value = 10;
    });
    REQUIRE(lowered);
    CHECK(lowered->output.sample_rate == 44100);
    CHECK(lowered->output.bit_depth == 16);
    CHECK(lowered->output.channels == 2);
    CHECK(std::fabs(lowered->output.duration - 3 / 1.1) < 0.01);
    CHECK(std::fabs(hz(samples(down)) - 440) < 2);

    // Up: 44.1 kHz to 96 kHz 24-bit; the stretch runs at 44.1 kHz and the result is converted.
    const auto low = temp.path() / "low.wav";
    write_tone(low, 440, 0.3, 3);
    const auto up = temp.path() / "up.flac";
    const auto raised = render_file(low, up, [](RenderRequest& r) { r.encoding = Encoding::pcm24, r.output_rate = 96000, r.transform.time_value = -10; });
    REQUIRE(raised);
    CHECK(raised->output.sample_rate == 96000);
    CHECK(raised->output.bit_depth == 24);
    CHECK(std::fabs(raised->output.duration - 3 / 0.9) < 0.01);
    // hz() counts 44,100 samples as a second, so 440 Hz at 96 kHz reads 440 * 44100 / 96000.
    CHECK(std::fabs(hz(samples(up)) - 440.0 * rate / 96000) < 1);
}

TEST_CASE("debug level 3 needs explicit consent", "[audio]")
{
    TempFolder temp;
    const auto source = temp.path() / "tone.wav";
    write_tone(source, 440, 0.3, 2);
    const auto output = temp.path() / "ticks.wav";
    CHECK_FALSE(render_file(source, output, [](RenderRequest& r) { r.transform.debug = 3; }));
    const auto outcome = render_file(source, output, [](RenderRequest& r) { r.transform.debug = 3, r.transform.diagnostic_ticks = true; });
    REQUIRE(outcome);
    CHECK(std::ranges::any_of(outcome->plan.warnings, [](const std::string& w) { return w.contains("ticks"); }));
}

TEST_CASE("receipt replay uses its snapshot maps and rejects a changed source", "[audio]")
{
    TempFolder temp;
    const auto source = temp.path() / "tone.wav";
    write_tone(source);
    const AudioInfo info = info_of(source);
    const auto original = render_file(source, temp.path() / "original.wav",
        [&](RenderRequest& r) { r.maps = import_map("0 0\n88200 12\n", MapKind::pitch, false, {}, info).value(); });
    REQUIRE(original);

    auto job = parse_job(original->receipt_json);
    REQUIRE(job);
    job->output = temp.path() / "replayed.wav";
    const auto replayed = render(*job, {});
    REQUIRE(replayed);
    CHECK(replayed->plan.pitch_map == original->plan.pitch_map);
    CHECK(std::fabs(hz(samples(job->output), 2.8, 3.6) - 880) < 2);

    const auto changed = temp.path() / "changed.wav";
    write_tone(changed, 441);
    job->input = changed;
    job->output = temp.path() / "changed-result.wav";
    const auto rejected = render(*job, {});
    REQUIRE_FALSE(rejected);
    CHECK_FALSE(std::filesystem::exists(job->output));
}

TEST_CASE("invalid settings and maps leave no output", "[audio]")
{
    TempFolder temp;
    const auto source = temp.path() / "tone.wav";
    write_tone(source, 440, 0.3, 2);
    const auto output = temp.path() / "invalid.wav";
    const std::function<void(RenderRequest&)> invalid[] = {
        [](RenderRequest& r) { r.transform.debug = 3; },
        [](RenderRequest& r) { r.transform.time_mode = TimeMode::duration, r.transform.time_value = 0; },
        [](RenderRequest& r) { r.transform.pitch_mode = PitchMode::frequency, r.transform.pitch_value = 0; },
        [](RenderRequest& r) { r.transform.pitch_hq = true; },
        [](RenderRequest& r) { r.transform.time_value = std::numeric_limits<double>::quiet_NaN(); },
        [&](RenderRequest& r) {
            r.maps = import_map("0 0\n44100 44100\n", MapKind::time, false, {}, info_of(source)).value();
            r.transform.realtime = true;
        },
    };
    for (const auto& configure : invalid) {
        CHECK_FALSE(render_file(source, output, configure));
    }
    CHECK_FALSE(std::filesystem::exists(output));
    const auto leftovers = std::ranges::distance(std::filesystem::directory_iterator(temp.path()));
    CHECK(leftovers == 1);
}

TEST_CASE("formats, precision, rates, channels and Unicode paths are preserved", "[audio]")
{
    TempFolder temp;
    const auto folder = temp.path() / L"Source é 音 with spaces";
    std::filesystem::create_directories(folder);
    const auto source = folder / L"Tone é 音.wav";
    write_tone(source);

    const struct {
        const wchar_t* name;
        Encoding encoding;
        double tempo;
        double duration;
        std::uint32_t bits;
    } cases[] = {
        { L"float.wav", Encoding::float32, 25, 4.8, 32 },
        { L"flac24.flac", Encoding::pcm24, -20, 7.5, 24 },
        { L"pcm16.wav", Encoding::pcm16, 5.125, 6 / 1.05125, 16 },
    };
    for (const auto& c : cases) {
        const auto output = folder / c.name;
        const auto outcome = render_file(source, output, [&](RenderRequest& r) { r.encoding = c.encoding, r.transform.time_value = c.tempo; });
        REQUIRE(outcome);
        CHECK(outcome->output.bit_depth == c.bits);
        CHECK(std::fabs(outcome->output.duration - c.duration) < 0.03);
        CHECK(std::fabs(hz(samples(output)) - 440) < 2);
    }

    const auto stereo = temp.path() / "stereo96.flac";
    write_signal(stereo, 2, [](std::size_t i) { return 0.3 * std::sin(2 * pi * 440 * static_cast<double>(i) / 96000); }, Encoding::pcm24, 96000, 2);
    const auto outcome = render_file(stereo, temp.path() / "stereo96-out.flac", [](RenderRequest& r) { r.centre_focus = true, r.transform.time_value = 10; });
    REQUIRE(outcome);
    CHECK(outcome->output.sample_rate == 96000);
    CHECK(outcome->output.channels == 2);
    CHECK(outcome->output.bit_depth == 24);
    CHECK(std::ranges::find(outcome->plan.options, "--centre-focus") != outcome->plan.options.end());
}

TEST_CASE("existing outputs and source aliases are protected", "[audio]")
{
    TempFolder temp;
    const auto source = temp.path() / "tone.wav";
    write_tone(source, 440, 0.3, 1);
    const auto output = temp.path() / "out.wav";
    {
        std::ofstream(output) << "existing";
    }
    CHECK_FALSE(render_file(source, output));
    CHECK(file_sha256(output).value() == file_sha256(output).value());
    std::ifstream before(output);
    std::string text;
    before >> text;
    CHECK(text == "existing");
    before.close();
    REQUIRE(render_file(source, output, [](RenderRequest& r) { r.overwrite = true; }));
    CHECK(info_of(output).frame_count > 0);

    const auto alias = temp.path() / "alias.wav";
    std::filesystem::create_hard_link(source, alias);
    CHECK_FALSE(render_file(source, alias, [](RenderRequest& r) { r.overwrite = true; }));
    CHECK(file_sha256(alias).value() == file_sha256(source).value());

    RenderRequest request;
    request.input = source;
    request.output = output;
    CHECK_FALSE(validate_artifact_path(alias, request));
    CHECK(validate_artifact_path(temp.path() / "job.json", request));
}

TEST_CASE("cancellation leaves the destination untouched", "[audio]")
{
    TempFolder temp;
    const auto source = temp.path() / "tone.wav";
    write_tone(source, 440, 0.3, 4);
    const auto output = temp.path() / "cancelled.wav";
    std::stop_source stop;
    RenderRequest request;
    request.input = source;
    request.output = output;
    RenderCallbacks callbacks;
    callbacks.progress = [&](std::string_view phase, double fraction) {
        if (phase == "Processing" && fraction > 0.2) {
            stop.request_stop();
        }
    };
    const auto outcome = render(request, stop.get_token(), callbacks);
    REQUIRE_FALSE(outcome);
    CHECK(is_cancelled(outcome.error()));
    CHECK_FALSE(std::filesystem::exists(output));
    CHECK(std::ranges::distance(std::filesystem::directory_iterator(temp.path())) == 1);
}
