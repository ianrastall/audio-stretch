// Beat detection, steady-tempo maps and the preview stream, measured on synthetic signals.

#include <audiostretch/media.hpp>
#include <audiostretch/render.hpp>
#include <audiostretch/stream.hpp>
#include <audiostretch/tempo.hpp>
#include <audiostretch/transform.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <format>
#include <functional>
#include <numbers>
#include <random>

using namespace audiostretch;

namespace {

constexpr std::uint32_t rate = 44100;
constexpr double pi = std::numbers::pi;

class Folder {
public:
    Folder()
    {
        std::random_device random;
        path_ = std::filesystem::temp_directory_path() / std::format("audiostretch-tempo-{:08x}", random());
        std::filesystem::create_directories(path_);
    }
    ~Folder()
    {
        std::error_code ignored;
        std::filesystem::remove_all(path_, ignored);
    }
    const std::filesystem::path& path() const { return path_; }

private:
    std::filesystem::path path_;
};

void write_mono(const std::filesystem::path& path, const std::vector<float>& samples)
{
    auto writer = AudioWriter::create(path, Container::wav, Encoding::float32, rate, 1);
    REQUIRE(writer);
    REQUIRE(writer->write(samples.data(), samples.size()));
    REQUIRE(writer->finish());
}

std::vector<float> read_mono(const std::filesystem::path& path)
{
    auto reader = AudioReader::open(path);
    REQUIRE(reader);
    std::vector<float> all;
    std::vector<float> buffer(4096 * reader->channels());
    while (true) {
        const auto count = reader->read(buffer.data(), 4096);
        REQUIRE(count);
        if (*count == 0) {
            break;
        }
        for (std::size_t i = 0; i < *count; ++i) {
            all.push_back(buffer[i * reader->channels()]);
        }
    }
    return all;
}

// Beat times, in seconds, for a tempo that moves linearly from `from_bpm` to `to_bpm`.
std::vector<double> beat_times(double seconds, double from_bpm, double to_bpm, double first = 0.5)
{
    std::vector<double> beats { first };
    double phase = 0;
    const double step = 1.0 / rate;
    for (double t = first; t < seconds - 0.3; t += step) {
        phase += (from_bpm + (to_bpm - from_bpm) * t / seconds) / 60 * step;
        if (phase >= 1) {
            phase -= 1;
            beats.push_back(t);
        }
    }
    return beats;
}

// A kick and a noise click on each beat over a quiet sustained chord.
std::vector<float> drums(double seconds, const std::vector<double>& beats)
{
    std::mt19937 random(7);
    std::uniform_real_distribution<float> noise(-1, 1);
    std::vector<float> out(static_cast<std::size_t>(seconds * rate));
    for (std::size_t i = 0; i < out.size(); ++i) {
        const double t = static_cast<double>(i) / rate;
        out[i] = static_cast<float>(0.04 * (std::sin(2 * pi * 220 * t) + std::sin(2 * pi * 277.18 * t) + std::sin(2 * pi * 329.63 * t)));
    }
    for (const double beat : beats) {
        const auto start = static_cast<std::size_t>(beat * rate);
        for (std::size_t k = 0; k < rate / 4 && start + k < out.size(); ++k) {
            const double t = static_cast<double>(k) / rate;
            out[start + k] += static_cast<float>(0.5 * std::sin(2 * pi * 60 * t) * std::exp(-t * 30) + 0.3 * noise(random) * std::exp(-t * 200));
        }
    }
    return out;
}

double frequency_of(const std::vector<float>& samples, std::size_t from, std::size_t to)
{
    std::size_t crossings = 0;
    for (std::size_t i = from + 1; i < to; ++i) {
        if (samples[i - 1] < 0 && samples[i] >= 0) {
            ++crossings;
        }
    }
    return static_cast<double>(crossings) * rate / static_cast<double>(to - from);
}

std::vector<float> produce_all(StretchStream& stream)
{
    std::vector<float> out;
    std::vector<float> block(1000 * stream.channels());
    while (true) {
        const auto count = stream.produce(block.data(), 1000);
        REQUIRE(count);
        out.insert(out.end(), block.begin(), block.begin() + static_cast<std::ptrdiff_t>(*count * stream.channels()));
        if (*count < 1000) {
            break;
        }
    }
    return out;
}

}

TEST_CASE("a steady beat is found at its tempo", "[audio]")
{
    const Folder folder;
    const auto input = folder.path() / "steady.wav";
    const auto beats = beat_times(30, 120, 120);
    write_mono(input, drums(30, beats));
    const auto analysis = analyze_tempo(input);
    REQUIRE(analysis);
    INFO(analysis->summary);
    CHECK(analysis->reliable);
    CHECK(std::abs(analysis->bpm - 120) < 0.3);
    CHECK(analysis->drift < 0.02);
    CHECK(analysis->summary.ends_with("steady"));
    CHECK(analysis->beats.size() >= beats.size() - 4);
}

TEST_CASE("a drifting beat is tracked and evened out", "[audio]")
{
    const Folder folder;
    const auto input = folder.path() / "drifting.wav";
    const auto beats = beat_times(40, 110, 130);
    write_mono(input, drums(40, beats));
    const auto info = probe(input);
    REQUIRE(info);
    const auto analysis = analyze_tempo(input);
    REQUIRE(analysis);
    INFO(analysis->summary);
    REQUIRE(analysis->reliable);
    CHECK(analysis->slowest_bpm < 114);
    CHECK(analysis->fastest_bpm > 126);
    CHECK(analysis->drift > 0.2);

    // Each detected beat lies within 25 ms of a true beat (allowing a constant offset).
    std::vector<double> errors;
    for (const double frame : analysis->beats) {
        const double t = frame / rate;
        const auto nearest = std::ranges::min_element(beats, {}, [&](double b) { return std::abs(b - t); });
        errors.push_back(t - *nearest);
    }
    std::vector<double> sorted = errors;
    std::ranges::sort(sorted);
    const double offset = sorted[sorted.size() / 2];
    std::size_t close = 0;
    for (const double error : errors) {
        close += std::abs(error - offset) < 0.025 ? 1 : 0;
    }
    CHECK(static_cast<double>(close) >= 0.95 * static_cast<double>(errors.size()));

    // Rendering with the steady-tempo map at +10% tempo gives an even beat in the output.
    RenderRequest request;
    request.input = input;
    request.output = folder.path() / "steady.wav";
    request.transform.time_mode = TimeMode::tempo_change;
    request.transform.time_value = 10;
    REQUIRE(apply_steady_tempo(request, *info, *analysis));
    CHECK(request.transform.steady_tempo);
    CHECK(request.maps.time_points.size() > 20);
    const auto planned = plan(request, *info);
    REQUIRE(planned);
    CHECK_FALSE(planned->realtime);
    const auto outcome = render(request, {});
    REQUIRE(outcome);
    CHECK(std::abs(outcome->actual_duration - 40 / 1.1) < 0.1);
    const auto after = analyze_tempo(request.output);
    REQUIRE(after);
    INFO(after->summary);
    CHECK(after->reliable);
    CHECK(after->drift < 0.03);
    CHECK(after->fastest_bpm / after->slowest_bpm < 1.03);
    CHECK(std::abs(after->bpm - analysis->bpm * 1.1) < 1.0);
}

TEST_CASE("noise and silence have no steady beat", "[audio]")
{
    const Folder folder;
    std::mt19937 random(3);
    std::normal_distribution<float> noise(0, 0.2f);
    std::vector<float> samples(20 * rate);
    for (float& sample : samples) {
        sample = noise(random);
    }
    write_mono(folder.path() / "noise.wav", samples);
    const auto noisy = analyze_tempo(folder.path() / "noise.wav");
    REQUIRE(noisy);
    CHECK_FALSE(noisy->reliable);
    CHECK(noisy->summary == "No steady beat found");

    write_mono(folder.path() / "silence.wav", std::vector<float>(5 * rate, 0.0f));
    const auto silent = analyze_tempo(folder.path() / "silence.wav");
    REQUIRE(silent);
    CHECK_FALSE(silent->reliable);

    RenderRequest request;
    request.input = folder.path() / "noise.wav";
    const auto info = probe(request.input);
    REQUIRE(info);
    CHECK_FALSE(apply_steady_tempo(request, *info, *noisy));
}

TEST_CASE("the reader seeks to a frame", "[audio]")
{
    const Folder folder;
    std::vector<float> ramp(3 * rate);
    for (std::size_t i = 0; i < ramp.size(); ++i) {
        ramp[i] = static_cast<float>(i % 1000) / 1000.0f;
    }
    write_mono(folder.path() / "ramp.wav", ramp);
    auto reader = AudioReader::open(folder.path() / "ramp.wav");
    REQUIRE(reader);
    REQUIRE(reader->seek(100000));
    CHECK(reader->position() == 100000);
    std::vector<float> block(10);
    REQUIRE(reader->read(block.data(), 10));
    CHECK(block[0] == ramp[100000]);
    CHECK(block[9] == ramp[100009]);
    CHECK(reader->position() == 100010);
    REQUIRE(reader->seek(0));
    REQUIRE(reader->read(block.data(), 10));
    CHECK(block[3] == ramp[3]);
}

TEST_CASE("the preview stream stretches, shifts, seeks and switches", "[audio]")
{
    const Folder folder;
    const auto input = folder.path() / "tone.wav";
    std::vector<float> tone(3 * rate);
    for (std::size_t i = 0; i < tone.size(); ++i) {
        tone[i] = static_cast<float>(0.3 * std::sin(2 * pi * 440 * static_cast<double>(i) / rate));
    }
    write_mono(input, tone);
    const std::size_t fade = rate / 100;

    StreamSettings original;
    original.original = true;
    auto plain = StretchStream::open(input, original);
    REQUIRE(plain);
    const auto same = produce_all(*plain);
    REQUIRE(same.size() == tone.size());
    CHECK(std::equal(same.begin() + static_cast<std::ptrdiff_t>(fade), same.end(), tone.begin() + static_cast<std::ptrdiff_t>(fade)));
    CHECK(std::abs(same[fade / 2]) <= std::abs(tone[fade / 2]));

    REQUIRE(plain->seek(rate));
    std::vector<float> block(2000);
    REQUIRE(plain->produce(block.data(), 2000));
    CHECK(block[1500] == tone[rate + 1500]);
    CHECK(std::abs(plain->source_position() - (rate + 2000)) < 1);

    StreamSettings slower;
    slower.segments = { { 0, 1.5, std::exp2(3 / 12.0) } };
    auto stretched = StretchStream::open(input, slower);
    REQUIRE(stretched);
    const auto longer = produce_all(*stretched);
    CHECK(std::abs(static_cast<double>(longer.size()) - 1.5 * static_cast<double>(tone.size())) < 0.1 * rate);
    CHECK(std::abs(frequency_of(longer, rate, 3 * rate) - 440 * std::exp2(3 / 12.0)) < 5);

    StreamSettings mapped;
    mapped.segments = { { 0, 1.0, 1.0 }, { rate, 2.0, 1.0 } };
    auto segmented = StretchStream::open(input, mapped);
    REQUIRE(segmented);
    const auto piecewise = produce_all(*segmented);
    CHECK(std::abs(static_cast<double>(piecewise.size()) - 5.0 * rate) < 0.1 * rate);

    auto live = StretchStream::open(input, slower);
    REQUIRE(live);
    REQUIRE(live->produce(block.data(), 2000));
    StreamSettings faster = slower;
    faster.segments = { { 0, 0.8, 1.0 } };
    CHECK_FALSE(live->configure(faster));
    StreamSettings back = faster;
    back.original = true;
    CHECK(live->configure(back));
    REQUIRE(live->produce(block.data(), 2000));
    CHECK(live->speed() == 1.0);
}

TEST_CASE("high-rate sources preview at 48 kHz", "[audio]")
{
    const Folder folder;
    const auto input = folder.path() / "tone96.wav";
    constexpr std::uint32_t high = 96000;
    std::vector<float> tone(2 * high);
    for (std::size_t i = 0; i < tone.size(); ++i) {
        tone[i] = static_cast<float>(0.3 * std::sin(2 * pi * 1000 * static_cast<double>(i) / high));
    }
    {
        auto writer = AudioWriter::create(input, Container::wav, Encoding::float32, high, 1);
        REQUIRE(writer);
        REQUIRE(writer->write(tone.data(), tone.size()));
        REQUIRE(writer->finish());
    }
    StreamSettings original;
    original.original = true;
    auto plain = StretchStream::open(input, original);
    REQUIRE(plain);
    CHECK(plain->sample_rate() == 48000);
    const auto same = produce_all(*plain);
    CHECK(std::abs(static_cast<double>(same.size()) - 96000.0) < 64);
    CHECK(std::abs(plain->source_position() - static_cast<double>(tone.size())) < 128);
    // At 48 kHz a 1 kHz tone crosses zero 1000 times a second.
    CHECK(std::abs(frequency_of(same, 4800, 91200) * 48000.0 / rate - 1000) < 5);

    REQUIRE(plain->seek(high));
    CHECK(std::abs(plain->source_position() - high) < 2);

    StreamSettings slower;
    slower.segments = { { 0, 1.0, 1.0 }, { high, 2.0, 1.0 } };
    auto stretched = StretchStream::open(input, slower);
    REQUIRE(stretched);
    const auto longer = produce_all(*stretched);
    CHECK(std::abs(static_cast<double>(longer.size()) - 3.0 * 48000) < 0.1 * 48000);
}

TEST_CASE("plans become preview segments")
{
    RenderPlan constant;
    constant.time_ratio = 1.25;
    constant.frequency_ratio = 0.5;
    const auto one = stream_segments(constant);
    REQUIRE(one.size() == 1);
    CHECK(one[0] == StreamSegment { 0, 1.25, 0.5 });

    RenderPlan mapped;
    mapped.time_ratio = 1;
    mapped.time_map = { { 100, 200 }, { 300, 300 } };
    mapped.pitch_map = { { 100, 12 } };
    mapped.pitch_kind = MapKind::pitch;
    const auto many = stream_segments(mapped);
    // After the last anchor the plan's own ratio applies again.
    REQUIRE(many.size() == 3);
    CHECK(many[0] == StreamSegment { 0, 2.0, 1.0 });
    CHECK(many[1] == StreamSegment { 100, 0.5, 2.0 });
    CHECK(many[2] == StreamSegment { 300, 1.0, 2.0 });
}

// Run with AUDIOSTRETCH_PERF_SOURCE set to a long recording: prints how much faster than real time the
// preview stream produces 60 seconds of output in each mode.
TEST_CASE("preview stream throughput", "[.perf]")
{
    char* value = nullptr;
    std::size_t length = 0;
    if (_dupenv_s(&value, &length, "AUDIOSTRETCH_PERF_SOURCE") != 0 || value == nullptr) {
        SKIP("AUDIOSTRETCH_PERF_SOURCE is not set");
    }
    const std::string source_text(value);
    std::free(value);
    const std::filesystem::path source(source_text);  // the environment is in the active code page
    struct Mode {
        const char* name;
        StreamSettings settings;
    };
    std::vector<Mode> modes(4);
    modes[0].name = "original";
    modes[0].settings.original = true;
    modes[1].name = "tempo +5%";
    modes[1].settings.segments = { { 0, 1 / 1.05, 1 } };
    modes[2].name = "tempo +5% pitch +2 formants";
    modes[2].settings.segments = { { 0, 1 / 1.05, std::exp2(2 / 12.0) } };
    modes[2].settings.preserve_formants = true;
    modes[3].name = "pitch +3 high quality";
    modes[3].settings.segments = { { 0, 1, std::exp2(3 / 12.0) } };
    modes[3].settings.pitch_hq = true;
    for (const Mode& mode : modes) {
        auto stream = StretchStream::open(source, mode.settings);
        REQUIRE(stream);
        const std::size_t total = 60 * static_cast<std::size_t>(stream->sample_rate());
        std::vector<float> block(1024 * stream->channels());
        const auto started = std::chrono::steady_clock::now();
        std::size_t done = 0;
        while (done < total) {
            const auto produced = stream->produce(block.data(), 1024);
            REQUIRE(produced);
            if (*produced == 0) {
                break;
            }
            done += *produced;
        }
        const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
        WARN(std::format("{}: {} Hz, {:.1f}x real time", mode.name, stream->sample_rate(),
            static_cast<double>(done) / stream->sample_rate() / seconds));
    }
}
