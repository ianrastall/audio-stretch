#include <audiostretch/job.hpp>

#include "json_io.hpp"
#include "platform.hpp"

#include <cmath>
#include <limits>
#include <format>

namespace audiostretch {

namespace json_io {

namespace {

std::unexpected<std::string> fail(std::string message)
{
    return std::unexpected(std::move(message));
}

template <typename T>
T value_or(const Json& object, const char* key, T fallback)
{
    const auto found = object.find(key);
    if (found == object.end() || found->is_null()) {
        return fallback;
    }
    return found->template get<T>();
}

bool present(const Json& object, const char* key)
{
    const auto found = object.find(key);
    return found != object.end() && !found->is_null();
}

}

std::string utf8(const std::filesystem::path& path)
{
    const std::u8string text = path.u8string();
    return std::string(text.begin(), text.end());
}

std::filesystem::path path_from_utf8(const std::string& text)
{
    return std::filesystem::path(std::u8string(text.begin(), text.end()));
}

Json to_json(const AudioInfo& info)
{
    return Json {
        { "bit_depth", info.bit_depth },
        { "channels", info.channels },
        { "codec", info.codec },
        { "duration", info.duration },
        { "frame_count", info.frame_count },
        { "lossy", info.lossy },
        { "sample_rate", info.sample_rate },
        { "sha256", info.sha256 },
        { "loudness_lufs", std::isfinite(info.loudness) ? Json(info.loudness) : Json(nullptr) },
        { "sample_peak", info.peak },
        { "title", info.title },
    };
}

Json to_json(const Transform& t)
{
    return Json {
        { "time_mode", static_cast<int>(t.time_mode) },
        { "time_value", t.time_value },
        { "source_bpm", t.source_bpm },
        { "target_bpm", t.target_bpm },
        { "pitch_mode", static_cast<int>(t.pitch_mode) },
        { "pitch_value", t.pitch_value },
        { "preserve_formants", t.preserve_formants },
        { "realtime", t.realtime },
        { "short_window", t.short_window },
        { "pitch_hq", t.pitch_hq },
        { "clamp", t.clamp },
        { "normalize_loudness", t.normalize },
        { "debug", t.debug },
        { "diagnostic_ticks", t.diagnostic_ticks },
        { "steady_tempo", t.steady_tempo },
    };
}

Json to_json(const Maps& maps)
{
    Json time = Json::array();
    for (const TimeAnchor& point : maps.time_points) {
        time.push_back({ { "source_frame", point.source_frame }, { "target_frame", point.target_frame } });
    }
    Json pitch = Json::array();
    for (const PitchAnchor& point : maps.pitch_points) {
        pitch.push_back({ { "source_frame", point.source_frame }, { "value", point.value } });
    }
    return Json {
        { "pitch_kind", static_cast<int>(maps.pitch_kind) },
        { "pitch_points", std::move(pitch) },
        { "sample_rate", maps.sample_rate },
        { "source_frames", maps.source_frames },
        { "source_sha256", maps.source_sha256 },
        { "time_points", std::move(time) },
    };
}

Json to_json(const RenderRequest& request)
{
    Json json {
        { "input", utf8(request.input) },
        { "output", utf8(request.output) },
        { "encoding", std::string(to_string(request.encoding)) },
        { "overwrite", false },
        { "centre_focus", request.centre_focus },
        { "output_rate", request.output_rate },
        { "tempo_change", 0.0 },
        { "transform", to_json(request.transform) },
        { "maps", to_json(request.maps) },
    };
    json["source_info"] = request.source_info ? to_json(*request.source_info) : Json(nullptr);
    return json;
}

Json to_json(const RenderPlan& plan)
{
    std::string time_map;
    for (const TimeAnchor& point : plan.time_map) {
        time_map += std::format("{} {}\n", point.source_frame, point.target_frame);
    }
    std::string pitch_map;
    for (const PitchAnchor& point : plan.pitch_map) {
        pitch_map += std::format("{} {}\n", point.source_frame, format_number(point.value));
    }
    return Json {
        { "expected_duration", plan.expected_duration },
        { "frequency_ratio", plan.frequency_ratio },
        { "input_gain_db", plan.input_gain_db },
        { "options", plan.options },
        { "output_rate", plan.output_rate },
        { "output_frames", plan.output_frames },
        { "pitch_kind", static_cast<int>(plan.pitch_kind) },
        { "pitch_map_text", pitch_map },
        { "realtime", plan.realtime },
        { "summary", plan.summary },
        { "time_map_text", time_map },
        { "time_ratio", plan.time_ratio },
        { "warnings", plan.warnings },
    };
}

Result<AudioInfo> info_from_json(const Json& json)
{
    try {
        AudioInfo info;
        info.sample_rate = value_or<std::uint32_t>(json, "sample_rate", 0);
        info.channels = value_or<std::uint32_t>(json, "channels", 0);
        info.bit_depth = value_or<std::uint32_t>(json, "bit_depth", 0);
        info.codec = value_or<std::string>(json, "codec", {});
        info.duration = value_or<double>(json, "duration", 0);
        info.lossy = value_or<bool>(json, "lossy", false);
        info.frame_count = value_or<std::uint64_t>(json, "frame_count", 0);
        info.sha256 = value_or<std::string>(json, "sha256", {});
        info.loudness = value_or<double>(json, "loudness_lufs", std::numeric_limits<double>::quiet_NaN());
        info.peak = value_or<double>(json, "sample_peak", -1.0);
        info.title = value_or<std::string>(json, "title", {});
        return info;
    } catch (const std::exception& error) {
        return fail(std::format("Invalid source description: {}", error.what()));
    }
}

Result<RenderRequest> request_from_json(const Json& json)
{
    if (!json.is_object()) {
        return fail("Invalid render request: expected a JSON object.");
    }
    try {
        RenderRequest request;
        request.input = path_from_utf8(value_or<std::string>(json, "input", {}));
        request.output = path_from_utf8(value_or<std::string>(json, "output", {}));
        const auto encoding = parse_encoding(value_or<std::string>(json, "encoding", "float"));
        if (!encoding) {
            return fail("Invalid render request: encoding must be float, 24 or 16.");
        }
        request.encoding = *encoding;
        request.overwrite = false;
        request.centre_focus = value_or<bool>(json, "centre_focus", false);
        request.output_rate = value_or<std::uint32_t>(json, "output_rate", 0);
        if (present(json, "transform")) {
            const Json& t = json.at("transform");
            Transform& transform = request.transform;
            transform.time_mode = static_cast<TimeMode>(value_or<int>(t, "time_mode", 0));
            transform.time_value = value_or<double>(t, "time_value", 0);
            transform.source_bpm = value_or<double>(t, "source_bpm", 0);
            transform.target_bpm = value_or<double>(t, "target_bpm", 0);
            transform.pitch_mode = static_cast<PitchMode>(value_or<int>(t, "pitch_mode", 0));
            transform.pitch_value = value_or<double>(t, "pitch_value", 0);
            transform.preserve_formants = value_or<bool>(t, "preserve_formants", false);
            transform.realtime = value_or<bool>(t, "realtime", false);
            transform.short_window = value_or<bool>(t, "short_window", false);
            transform.pitch_hq = value_or<bool>(t, "pitch_hq", false);
            transform.clamp = value_or<bool>(t, "clamp", false);
            transform.normalize = value_or<bool>(t, "normalize_loudness", false);
            transform.debug = value_or<std::uint32_t>(t, "debug", 0);
            transform.diagnostic_ticks = value_or<bool>(t, "diagnostic_ticks", false);
            transform.steady_tempo = value_or<bool>(t, "steady_tempo", false);
            if (static_cast<int>(transform.time_mode) < 0 || static_cast<int>(transform.time_mode) > 4) {
                return fail("Invalid render request: unknown time mode.");
            }
            if (static_cast<int>(transform.pitch_mode) < 0 || static_cast<int>(transform.pitch_mode) > 3) {
                return fail("Invalid render request: unknown pitch mode.");
            }
        } else {
            // Jobs from AudioStretch 0.2 carried only a tempo change in the -75% to +300% range.
            const double change = value_or<double>(json, "tempo_change", 0);
            if (!std::isfinite(change) || change < -75 || change > 300) {
                return fail("Tempo change must be between -75% and +300%.");
            }
            request.transform.time_mode = TimeMode::tempo_change;
            request.transform.time_value = change;
        }
        if (present(json, "maps")) {
            const Json& m = json.at("maps");
            Maps& maps = request.maps;
            maps.sample_rate = value_or<std::uint32_t>(m, "sample_rate", 0);
            maps.source_frames = value_or<std::uint64_t>(m, "source_frames", 0);
            maps.source_sha256 = value_or<std::string>(m, "source_sha256", {});
            maps.pitch_kind = static_cast<MapKind>(value_or<int>(m, "pitch_kind", 1));
            if (present(m, "time_points")) {
                for (const Json& point : m.at("time_points")) {
                    maps.time_points.push_back({ value_or<std::uint64_t>(point, "source_frame", 0), value_or<std::uint64_t>(point, "target_frame", 0) });
                }
            }
            if (present(m, "pitch_points")) {
                for (const Json& point : m.at("pitch_points")) {
                    maps.pitch_points.push_back({ value_or<std::uint64_t>(point, "source_frame", 0), value_or<double>(point, "value", 0) });
                }
            }
            if (maps.pitch_points.empty() && maps.pitch_kind == MapKind::time) {
                maps.pitch_kind = MapKind::pitch;
            }
        }
        if (present(json, "source_info")) {
            auto info = info_from_json(json.at("source_info"));
            if (!info) {
                return fail(info.error());
            }
            request.source_info = std::move(*info);
        }
        return request;
    } catch (const std::exception& error) {
        return fail(std::format("Invalid render request: {}", error.what()));
    }
}

}

namespace {

std::string quote_powershell(std::string_view text)
{
    std::string quoted = "'";
    for (const char c : text) {
        quoted += c;
        if (c == '\'') {
            quoted += '\'';
        }
    }
    return quoted + "'";
}

}

std::string job_json(const RenderRequest& request)
{
    return json_io::to_json(request).dump(2) + "\n";
}

Result<RenderRequest> parse_job(std::string_view text)
{
    const auto json = json_io::Json::parse(text, nullptr, false);
    if (json.is_discarded()) {
        return std::unexpected(std::string("The file is not valid JSON."));
    }
    if (json.is_object() && json.contains("request") && json.at("request").is_object()) {
        return json_io::request_from_json(json.at("request"));
    }
    return json_io::request_from_json(json);
}

std::string info_json(const AudioInfo& info)
{
    return json_io::to_json(info).dump(2) + "\n";
}

std::string plan_json(const RenderPlan& plan)
{
    return json_io::to_json(plan).dump(2) + "\n";
}

Result<void> validate_artifact_path(const std::filesystem::path& artifact, const RenderRequest& request)
{
    if (!artifact.is_absolute()) {
        return std::unexpected(std::string("Choose an absolute path for the file."));
    }
    for (const std::filesystem::path& audio : { request.input, request.output }) {
        if (audio.empty()) {
            continue;
        }
        if (artifact.lexically_normal() == audio.lexically_normal()) {
            return std::unexpected(std::string("A job, map or receipt must use a different path from the audio."));
        }
        const auto same = platform::same_file(artifact, audio);
        if (!same) {
            return std::unexpected(same.error());
        }
        if (*same) {
            return std::unexpected(std::string("A job, map or receipt cannot replace the source or output audio, including an alias of it."));
        }
    }
    return {};
}

std::string cli_command(const RenderRequest& request, const std::filesystem::path& cli)
{
    const Transform& t = request.transform;
    std::string command = "& " + quote_powershell(json_io::utf8(cli));
    command += " --input " + quote_powershell(json_io::utf8(request.input));
    command += " --output " + quote_powershell(json_io::utf8(request.output));
    command += std::format(" --encoding {}", to_string(request.encoding));
    switch (t.time_mode) {
    case TimeMode::tempo_change:
        command += " --tempo-change " + format_number(t.time_value);
        break;
    case TimeMode::tempo_multiplier:
        command += " --tempo-speed " + format_number(t.time_value);
        break;
    case TimeMode::bpm:
        command += std::format(" --bpm {}:{}", format_number(t.source_bpm), format_number(t.target_bpm));
        break;
    case TimeMode::time_ratio:
        command += " --time " + format_number(t.time_value);
        break;
    case TimeMode::duration:
        command += " --duration " + format_number(t.time_value);
        break;
    }
    switch (t.pitch_mode) {
    case PitchMode::semitones:
        command += " --pitch " + format_number(t.pitch_value);
        break;
    case PitchMode::cents:
        command += " --cents " + format_number(t.pitch_value);
        break;
    case PitchMode::frequency:
        command += " --frequency " + format_number(t.pitch_value);
        break;
    case PitchMode::unchanged:
        break;
    }
    const auto flag = [&](bool on, std::string_view name) {
        if (on) {
            command += " ";
            command += name;
        }
    };
    flag(t.preserve_formants, "--formant");
    flag(request.centre_focus, "--centre-focus");
    flag(t.realtime, "--realtime");
    flag(t.short_window, "--draft");
    flag(t.pitch_hq, "--pitch-hq");
    flag(t.clamp, "--clamp");
    flag(t.normalize, "--normalize");
    if (request.output_rate != 0) {
        command += std::format(" --rate {}", request.output_rate);
    }
    if (t.debug > 0) {
        command += std::format(" --debug {}", t.debug);
    }
    flag(t.diagnostic_ticks, "--diagnostic-ticks");
    flag(t.steady_tempo, "--steady-tempo");
    return command;
}

std::string replay_script(const RenderRequest& request, const std::filesystem::path& cli)
{
    std::string script;
    script += "# AudioStretch render job. Runs the job through the AudioStretch CLI with overwrite disabled.\n";
    script += "# The CLI checks that the source still matches the recorded identity before rendering.\n";
    script += "$ErrorActionPreference = 'Stop'\n";
    script += "$cli = " + quote_powershell(json_io::utf8(cli)) + "\n";
    script += "$job = @'\n" + job_json(request) + "'@\n";
    script += "$job | & $cli --job -\n";
    script += "exit $LASTEXITCODE\n";
    return script;
}

}
