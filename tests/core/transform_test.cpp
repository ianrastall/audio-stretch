#include <audiostretch/job.hpp>
#include <audiostretch/transform.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <limits>

using namespace audiostretch;

namespace {

AudioInfo source()
{
    AudioInfo info;
    info.sample_rate = 48000;
    info.channels = 2;
    info.duration = 6.0;
    info.frame_count = 288000;
    info.sha256 = "source";
    return info;
}

}

TEST_CASE("constant time modes and pitch resolve to the same plan as Jupiter 0.3.0")
{
    RenderRequest request;
    const struct {
        TimeMode mode;
        double value;
        double expected;
    } cases[] = {
        { TimeMode::tempo_change, 25.0, 4.8 },
        { TimeMode::tempo_multiplier, 1.25, 4.8 },
        { TimeMode::time_ratio, 2.0, 12.0 },
        { TimeMode::duration, 3.0, 3.0 },
    };
    for (const auto& c : cases) {
        request.transform.time_mode = c.mode;
        request.transform.time_value = c.value;
        const auto resolved = plan(request, source());
        REQUIRE(resolved);
        CHECK(resolved->expected_duration == Catch::Approx(c.expected).epsilon(1e-12));
        CHECK(resolved->options.front() == "--fine");
    }
    request.transform.time_mode = TimeMode::bpm;
    request.transform.source_bpm = 120;
    request.transform.target_bpm = 150;
    request.transform.pitch_mode = PitchMode::cents;
    request.transform.pitch_value = 1200;
    const auto resolved = plan(request, source());
    REQUIRE(resolved);
    CHECK(resolved->frequency_ratio == 2.0);
    CHECK(resolved->expected_duration == Catch::Approx(4.8));
    CHECK(resolved->options == std::vector<std::string> { "--fine", "--tempo", "120:150", "--pitch", "12" });
}

TEST_CASE("unsafe values and unconsented diagnostics are rejected")
{
    RenderRequest request;
    for (const double value : { -100.0, std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::infinity() }) {
        request.transform.time_value = value;
        CHECK_FALSE(plan(request, source()));
    }
    request.transform = {};
    request.transform.debug = 3;
    CHECK_FALSE(plan(request, source()));
    request.transform.diagnostic_ticks = true;
    const auto resolved = plan(request, source());
    REQUIRE(resolved);
    CHECK(std::ranges::any_of(resolved->warnings, [](const std::string& w) { return w.contains("ticks"); }));

    request.transform = {};
    request.transform.pitch_hq = true;
    CHECK_FALSE(plan(request, source()));
    request.transform = {};
    request.transform.preserve_formants = true;
    CHECK_FALSE(plan(request, source()));
    request.transform = {};
    request.transform.pitch_mode = PitchMode::frequency;
    request.transform.pitch_value = 0;
    CHECK_FALSE(plan(request, source()));
    request.transform = {};
    request.output = "C:/out.flac";
    CHECK_FALSE(plan(request, source()));
    request.encoding = Encoding::pcm24;
    CHECK(plan(request, source()));
}

TEST_CASE("map import rounds seconds and rejects duplicates")
{
    const auto imported = import_map("0.5 0.75\n2 2.5", MapKind::time, true, {}, source());
    REQUIRE(imported);
    CHECK(imported->time_points[0] == TimeAnchor { 24000, 36000 });
    CHECK_FALSE(import_map("1 1\n1 2", MapKind::time, false, {}, source()));
    CHECK_FALSE(parse_coordinate("2147483648", false, 48000));
    CHECK_FALSE(import_map("0 0 extra\n", MapKind::pitch, false, {}, source()));
    CHECK_FALSE(import_map("0 nan\n", MapKind::pitch, false, {}, source()));
    CHECK_FALSE(import_map("2 1\n1 2\n", MapKind::pitch, false, {}, source()));
    const auto pitch = import_map("0 0\n96000 12\n", MapKind::pitch, false, {}, source());
    REQUIRE(pitch);
    CHECK(export_map(*pitch, MapKind::pitch, true) == "0 0\n2 12\n");
}

TEST_CASE("maps are bound to their source and engine modes are enforced")
{
    RenderRequest request;
    Maps maps = bind_maps(source());
    maps.time_points.push_back({ 96000, 48000 });
    request.maps = maps;
    auto resolved = plan(request, source());
    REQUIRE(resolved);
    CHECK(export_time_map(resolved->time_map) == "96000 48000\n288000 288000\n");

    // The explicit origin is accepted but omitted from the native map (Rubber Band 4.0.0 R3 divides by it).
    request.maps.time_points.insert(request.maps.time_points.begin(), { 0, 0 });
    resolved = plan(request, source());
    REQUIRE(resolved);
    CHECK(export_time_map(resolved->time_map) == "96000 48000\n288000 288000\n");

    request.transform.realtime = true;
    CHECK_FALSE(plan(request, source()));
    request.transform.realtime = false;
    request.maps.pitch_points.push_back({ 0, 12 });
    CHECK_FALSE(plan(request, source()));
    request.maps.time_points.clear();
    resolved = plan(request, source());
    REQUIRE(resolved);
    CHECK(resolved->realtime);
    request.maps.source_sha256 = "changed";
    CHECK_FALSE(plan(request, source()));
}

TEST_CASE("time-map endpoints must agree with the selected duration")
{
    RenderRequest request;
    request.transform.time_mode = TimeMode::time_ratio;
    request.transform.time_value = 2;
    request.maps = bind_maps(source());
    request.maps.time_points = { { 288000, 500000 } };
    CHECK_FALSE(plan(request, source()));
    request.maps.time_points = { { 288000, 576000 } };
    CHECK(plan(request, source()));
    request.maps.time_points = { { 100000, 576000 } };
    CHECK_FALSE(plan(request, source()));
}

TEST_CASE("mode conversion keeps the effective ratio")
{
    RenderRequest request;
    request.transform.time_value = 25;
    auto converted = convert_time(request, source(), TimeMode::duration);
    REQUIRE(converted);
    CHECK(converted->time_value == Catch::Approx(4.8));
    request.transform = *converted;
    converted = convert_time(request, source(), TimeMode::bpm);
    REQUIRE(converted);
    CHECK(converted->source_bpm == 120);
    CHECK(converted->target_bpm == Catch::Approx(150));

    request.transform.pitch_mode = PitchMode::semitones;
    request.transform.pitch_value = 12;
    const auto pitch = convert_pitch(request, source(), PitchMode::frequency);
    REQUIRE(pitch);
    CHECK(pitch->pitch_value == Catch::Approx(2.0));
}

TEST_CASE("jobs round-trip and Jupiter 0.2 and 0.3 jobs open")
{
    RenderRequest request;
    request.input = L"C:/audio/Source é 音.wav";
    request.output = "C:/audio/out.flac";
    request.encoding = Encoding::pcm16;
    request.overwrite = true;
    request.centre_focus = true;
    request.transform.time_mode = TimeMode::bpm;
    request.transform.source_bpm = 100;
    request.transform.target_bpm = 110;
    request.maps = bind_maps(source());
    request.maps.pitch_kind = MapKind::frequency;
    request.maps.pitch_points = { { 0, 1.5 } };
    request.source_info = source();
    request.source_info->title = "The Unforgettable Fire é 音";

    const auto parsed = parse_job(job_json(request));
    REQUIRE(parsed);
    CHECK(parsed->input == request.input);
    CHECK(parsed->encoding == Encoding::pcm16);
    CHECK_FALSE(parsed->overwrite);
    CHECK(parsed->centre_focus);
    CHECK(parsed->transform.target_bpm == 110);
    CHECK(parsed->maps.pitch_points == request.maps.pitch_points);
    CHECK(parsed->maps.pitch_kind == MapKind::frequency);
    REQUIRE(parsed->source_info);
    CHECK(parsed->source_info->sha256 == "source");
    CHECK(parsed->source_info->title == "The Unforgettable Fire é 音");

    const auto legacy = parse_job(R"({"input":"a.wav","output":"b.wav","tempo_change":7,"encoding":"24","transform":null})");
    REQUIRE(legacy);
    CHECK(legacy->transform.time_mode == TimeMode::tempo_change);
    CHECK(legacy->transform.time_value == 7);
    CHECK_FALSE(parse_job(R"({"tempo_change":400,"transform":null})"));

    const auto receipt = parse_job(R"({"request":{"input":"a.wav","output":"b.wav","encoding":"float",
        "transform":{"time_mode":3,"time_value":1.5,"quiet":true},"maps":{"pitch_kind":1,"pitch_points":[],"time_points":[]}}})");
    REQUIRE(receipt);
    CHECK(receipt->transform.time_mode == TimeMode::time_ratio);
    CHECK_FALSE(parse_job("not json"));
}

TEST_CASE("numbers format without exponents or locale")
{
    CHECK(format_number(1.0) == "1");
    CHECK(format_number(0.5) == "0.5");
    CHECK(format_number(1e-7) == "0.0000001");
    CHECK(parse_number("1.25") == 1.25);
    CHECK_FALSE(parse_number("1,25"));
    CHECK_FALSE(parse_number("1.25x"));
}
