#include <audiostretch/transform.hpp>

#include <audiostretch/loudness.hpp>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <format>

namespace audiostretch {

namespace {

std::unexpected<std::string> fail(std::string message)
{
    return std::unexpected(std::move(message));
}

Result<double> positive(double value, std::string_view label)
{
    if (!std::isfinite(value) || value <= 0) {
        return fail(std::format("{} must be finite and greater than zero.", label));
    }
    return value;
}

std::vector<std::string_view> fields(std::string_view line)
{
    std::vector<std::string_view> result;
    std::size_t at = 0;
    while (at < line.size()) {
        while (at < line.size() && (line[at] == ' ' || line[at] == '\t' || line[at] == '\r')) {
            ++at;
        }
        const std::size_t start = at;
        while (at < line.size() && line[at] != ' ' && line[at] != '\t' && line[at] != '\r') {
            ++at;
        }
        if (at > start) {
            result.push_back(line.substr(start, at - start));
        }
    }
    return result;
}

double map_ratio(MapKind kind, double value)
{
    return kind == MapKind::pitch ? std::exp2(value / 12.0) : value;
}

}

std::string_view to_string(Encoding encoding) noexcept
{
    switch (encoding) {
    case Encoding::pcm24:
        return "24";
    case Encoding::pcm16:
        return "16";
    case Encoding::float32:
        break;
    }
    return "float";
}

std::optional<Encoding> parse_encoding(std::string_view text) noexcept
{
    if (text == "float") {
        return Encoding::float32;
    }
    if (text == "24") {
        return Encoding::pcm24;
    }
    if (text == "16") {
        return Encoding::pcm16;
    }
    return std::nullopt;
}

std::optional<Container> container_for(const std::filesystem::path& output)
{
    std::wstring extension = output.extension().wstring();
    std::ranges::transform(extension, extension.begin(), [](wchar_t c) { return c >= L'A' && c <= L'Z' ? static_cast<wchar_t>(c - L'A' + L'a') : c; });
    if (extension == L".wav") {
        return Container::wav;
    }
    if (extension == L".flac") {
        return Container::flac;
    }
    return std::nullopt;
}

bool supports(Container container, Encoding encoding) noexcept
{
    return container == Container::wav || encoding != Encoding::float32;
}

std::string format_number(double value)
{
    char buffer[400];
    const auto result = std::to_chars(buffer, buffer + sizeof buffer, value, std::chars_format::fixed);
    if (result.ec != std::errc {}) {
        return std::format("{}", value);
    }
    return std::string(buffer, result.ptr);
}

std::optional<double> parse_number(std::string_view text) noexcept
{
    if (!text.empty() && text.front() == '+') {
        text.remove_prefix(1);
    }
    double value = 0;
    const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
    if (text.empty() || result.ec != std::errc {} || result.ptr != text.data() + text.size()) {
        return std::nullopt;
    }
    return value;
}

Result<std::uint64_t> parse_coordinate(std::string_view text, bool seconds, std::uint32_t sample_rate)
{
    if (seconds) {
        const auto value = parse_number(text);
        if (!value) {
            return fail("A map position must be a number (use a decimal point).");
        }
        if (!std::isfinite(*value) || *value < 0) {
            return fail("Map positions cannot be negative or non-finite.");
        }
        const double frame = std::round(*value * sample_rate);
        if (frame > static_cast<double>(max_frame)) {
            return fail("Map position exceeds the 32-bit frame limit.");
        }
        return static_cast<std::uint64_t>(frame);
    }
    std::uint64_t frame = 0;
    if (!text.empty() && text.front() == '+') {
        text.remove_prefix(1);
    }
    const auto result = std::from_chars(text.data(), text.data() + text.size(), frame);
    if (text.empty() || result.ec == std::errc::invalid_argument || result.ptr != text.data() + text.size()) {
        return fail("Frame positions must be nonnegative whole numbers.");
    }
    if (result.ec == std::errc::result_out_of_range || frame > max_frame) {
        return fail("Map position exceeds the 32-bit frame limit.");
    }
    return frame;
}

Maps bind_maps(const AudioInfo& source)
{
    Maps maps;
    maps.sample_rate = source.sample_rate;
    maps.source_frames = source.frame_count;
    maps.source_sha256 = source.sha256;
    return maps;
}

Result<void> validate_maps(const Maps& maps, const AudioInfo& source)
{
    if (maps.empty()) {
        return {};
    }
    if (maps.sample_rate != source.sample_rate || maps.source_frames != source.frame_count || maps.source_sha256.empty()
        || maps.source_sha256 != source.sha256) {
        return fail("These maps belong to a different source or sample rate. Clear them, or open the source they were made for.");
    }
    if (maps.time_points.size() > 10000 || maps.pitch_points.size() > 10000) {
        return fail("A map may contain at most 10,000 rows.");
    }

    std::optional<std::uint64_t> last;
    std::optional<std::uint64_t> target;
    for (const TimeAnchor& point : maps.time_points) {
        if (point.source_frame > source.frame_count || point.target_frame > max_frame) {
            return fail("A time-map point is outside the source or output frame range.");
        }
        if (last && point.source_frame <= *last) {
            return fail("Time-map source frames must increase strictly. Duplicate frames are not accepted.");
        }
        if (target && point.target_frame <= *target) {
            return fail("Time-map output frames must increase strictly.");
        }
        if (point.source_frame == 0 && point.target_frame != 0) {
            return fail("The source's first frame must map to output frame zero.");
        }
        if (point.source_frame > 0 && point.target_frame == 0) {
            return fail("A positive source frame must map to a positive output frame.");
        }
        last = point.source_frame;
        target = point.target_frame;
    }

    if (!maps.pitch_points.empty() && maps.pitch_kind != MapKind::pitch && maps.pitch_kind != MapKind::frequency) {
        return fail("Choose a pitch map or a frequency map.");
    }
    last.reset();
    for (const PitchAnchor& point : maps.pitch_points) {
        if (point.source_frame >= source.frame_count) {
            return fail("Pitch-map positions must fall before the end of the source.");
        }
        if (last && point.source_frame <= *last) {
            return fail("Pitch- and frequency-map source frames must increase strictly. Duplicate frames are not accepted.");
        }
        if (!std::isfinite(point.value)) {
            return fail("Map values must be finite.");
        }
        if (auto ratio = positive(map_ratio(maps.pitch_kind, point.value), "Map frequency ratio"); !ratio) {
            return fail(ratio.error());
        }
        last = point.source_frame;
    }
    return {};
}

Result<Maps> import_map(std::string_view text, MapKind kind, bool seconds, const Maps& current, const AudioInfo& source)
{
    Maps maps = current.empty() ? bind_maps(source) : current;
    if (auto valid = validate_maps(maps, source); !valid) {
        return fail(valid.error());
    }
    if (kind == MapKind::time) {
        maps.time_points.clear();
    } else {
        maps.pitch_points.clear();
        maps.pitch_kind = kind;
    }

    std::size_t line_number = 0;
    while (!text.empty()) {
        const std::size_t end = text.find('\n');
        const std::string_view line = text.substr(0, end);
        text = end == std::string_view::npos ? std::string_view {} : text.substr(end + 1);
        ++line_number;
        const auto values = fields(line);
        if (values.empty()) {
            continue;
        }
        const auto line_error = [&](std::string_view message) { return fail(std::format("Map line {}: {}", line_number, message)); };
        if (values.size() != 2) {
            return line_error("Expected exactly two columns.");
        }
        const auto position = parse_coordinate(values[0], seconds, source.sample_rate);
        if (!position) {
            return line_error(position.error());
        }
        if (kind == MapKind::time) {
            const auto destination = parse_coordinate(values[1], seconds, source.sample_rate);
            if (!destination) {
                return line_error(destination.error());
            }
            maps.time_points.push_back({ *position, *destination });
        } else {
            const auto value = parse_number(values[1]);
            if (!value) {
                return line_error("Map shift or ratio must be numeric (use a decimal point).");
            }
            maps.pitch_points.push_back({ *position, *value });
        }
    }
    if (auto valid = validate_maps(maps, source); !valid) {
        return fail(valid.error());
    }
    return maps;
}

std::string export_map(const Maps& maps, MapKind kind, bool seconds)
{
    const auto position = [&](std::uint64_t frame) {
        return seconds ? format_number(static_cast<double>(frame) / maps.sample_rate) : std::to_string(frame);
    };
    std::string text;
    if (kind == MapKind::time) {
        for (const TimeAnchor& point : maps.time_points) {
            text += std::format("{} {}\n", position(point.source_frame), position(point.target_frame));
        }
    } else {
        for (const PitchAnchor& point : maps.pitch_points) {
            text += std::format("{} {}\n", position(point.source_frame), format_number(point.value));
        }
    }
    return text;
}

std::string export_time_map(const std::vector<TimeAnchor>& points)
{
    std::string text;
    for (const TimeAnchor& point : points) {
        text += std::format("{} {}\n", point.source_frame, point.target_frame);
    }
    return text;
}

std::string export_pitch_map(const std::vector<PitchAnchor>& points)
{
    std::string text;
    for (const PitchAnchor& point : points) {
        text += std::format("{} {}\n", point.source_frame, format_number(point.value));
    }
    return text;
}

Result<RenderPlan> plan(const RenderRequest& request, const AudioInfo& info)
{
    if (!request.output.empty()) {
        const auto container = container_for(request.output);
        if (!container || !supports(*container, request.encoding)) {
            return fail("Choose WAV (32-bit float, 24-bit or 16-bit) or FLAC (24-bit or 16-bit) and a matching output extension.");
        }
    }
    if (info.sample_rate == 0 || info.frame_count == 0 || info.frame_count > max_frame || !std::isfinite(info.duration)
        || info.duration <= 0) {
        return fail("Audio must have a known positive duration and at most 2,147,483,647 frames.");
    }
    if (request.output_rate != 0 && (request.output_rate < 8000 || request.output_rate > 192000)) {
        return fail("The output sample rate must be from 8 to 192 kHz.");
    }

    const Transform& t = request.transform;
    Result<double> ratio = 1.0;
    std::string tempo_argument;
    switch (t.time_mode) {
    case TimeMode::tempo_change:
        ratio = positive(1.0 + t.time_value / 100.0, "Tempo multiplier").transform([](double m) { return 1.0 / m; });
        if (ratio) {
            tempo_argument = format_number(1.0 + t.time_value / 100.0);
        }
        break;
    case TimeMode::tempo_multiplier:
        ratio = positive(t.time_value, "Tempo multiplier").transform([](double m) { return 1.0 / m; });
        tempo_argument = format_number(t.time_value);
        break;
    case TimeMode::bpm: {
        const auto source_bpm = positive(t.source_bpm, "Source BPM");
        const auto target_bpm = positive(t.target_bpm, "Target BPM");
        ratio = !source_bpm ? fail(source_bpm.error()) : !target_bpm ? fail(target_bpm.error()) : Result<double>(*source_bpm / *target_bpm);
        tempo_argument = std::format("{}:{}", format_number(t.source_bpm), format_number(t.target_bpm));
        break;
    }
    case TimeMode::time_ratio:
        ratio = positive(t.time_value, "Duration multiplier");
        break;
    case TimeMode::duration:
        ratio = positive(t.time_value, "Target duration").transform([&](double seconds) { return seconds / info.duration; });
        break;
    default:
        return fail("Unknown time mode.");
    }
    if (!ratio) {
        return fail(ratio.error());
    }
    if (auto valid = positive(*ratio, "Time ratio"); !valid) {
        return fail(valid.error());
    }

    RenderPlan result;
    result.time_ratio = *ratio;
    result.expected_duration = info.duration * *ratio;
    const double output_frames = std::round(result.expected_duration * info.sample_rate);
    if (!std::isfinite(output_frames) || output_frames < 1 || output_frames > static_cast<double>(max_frame)) {
        return fail("The requested output must contain 1 to 2,147,483,647 frames.");
    }
    result.output_frames = static_cast<std::uint64_t>(output_frames);

    double frequency = 1;
    switch (t.pitch_mode) {
    case PitchMode::unchanged:
        break;
    case PitchMode::semitones:
        frequency = std::exp2(t.pitch_value / 12.0);
        break;
    case PitchMode::cents:
        frequency = std::exp2(t.pitch_value / 1200.0);
        break;
    case PitchMode::frequency:
        if (auto valid = positive(t.pitch_value, "Frequency ratio"); !valid) {
            return fail(valid.error());
        }
        frequency = t.pitch_value;
        break;
    default:
        return fail("Unknown pitch mode.");
    }
    if (t.pitch_mode != PitchMode::unchanged && !std::isfinite(t.pitch_value)) {
        return fail("Pitch must be finite.");
    }
    if (auto valid = positive(frequency, "Effective frequency ratio"); !valid) {
        return fail(valid.error());
    }
    result.frequency_ratio = frequency;

    if (t.debug > 3 || (t.debug == 3 && !t.diagnostic_ticks)) {
        return fail("Debug level 3 adds audible ticks. Turn on Diagnostic render to use it.");
    }

    const Maps& maps = request.maps;
    if (auto valid = validate_maps(maps, info); !valid) {
        return fail(valid.error());
    }
    const bool has_pitch_map = !maps.pitch_points.empty();
    result.realtime = t.realtime || has_pitch_map;
    if (result.realtime && !maps.time_points.empty()) {
        return fail("R3 time maps require offline processing. Pitch and frequency maps force real-time processing, so they cannot be combined with a time map.");
    }
    if (t.preserve_formants && frequency == 1.0 && !has_pitch_map) {
        return fail("Formant preservation requires a pitch change or a pitch or frequency map.");
    }
    for (const PitchAnchor& point : maps.pitch_points) {
        if (auto valid = positive(frequency * map_ratio(maps.pitch_kind, point.value), "Combined map frequency ratio"); !valid) {
            return fail(valid.error());
        }
    }

    auto& options = result.options;
    auto& warnings = result.warnings;
    options.emplace_back("--fine");
    switch (t.time_mode) {
    case TimeMode::tempo_change:
    case TimeMode::tempo_multiplier:
    case TimeMode::bpm:
        options.insert(options.end(), { "--tempo", tempo_argument });
        break;
    case TimeMode::time_ratio:
        options.insert(options.end(), { "--time", format_number(t.time_value) });
        break;
    case TimeMode::duration:
        options.insert(options.end(), { "--duration", format_number(t.time_value) });
        break;
    }
    if (t.pitch_mode == PitchMode::semitones) {
        options.insert(options.end(), { "--pitch", format_number(t.pitch_value) });
    } else if (t.pitch_mode == PitchMode::cents) {
        options.insert(options.end(), { "--pitch", format_number(t.pitch_value / 100.0) });
    } else if (t.pitch_mode == PitchMode::frequency) {
        options.insert(options.end(), { "--frequency", format_number(t.pitch_value) });
    }
    if (t.preserve_formants) {
        options.emplace_back("--formant");
    }
    if (request.centre_focus) {
        if (info.channels == 2) {
            options.emplace_back("--centre-focus");
        } else {
            warnings.emplace_back("Centre focus applies only to stereo; it is omitted for this source.");
        }
    }
    if (result.realtime) {
        options.emplace_back("--realtime");
        warnings.emplace_back("Real-time engine file render: exact output duration is not guaranteed.");
    }
    if (has_pitch_map) {
        warnings.emplace_back("The pitch or frequency map selects high-consistency pitch processing; offsets are relative to the initial pitch.");
    }
    if (t.short_window) {
        options.emplace_back("--window-short");
        warnings.emplace_back("Short-window draft mode trades quality for lower CPU use.");
    }
    if (t.pitch_hq) {
        if (!result.realtime) {
            return fail("Real-time pitch quality has no effect offline. Turn it off or select real-time processing.");
        }
        if (has_pitch_map) {
            warnings.emplace_back("The map overrides real-time high-quality pitch with high-consistency processing.");
        } else {
            options.emplace_back("--pitch-hq");
        }
    }
    if (t.clamp) {
        options.emplace_back("--ignore-clipping");
    }
    result.output_rate = request.output_rate != 0 ? request.output_rate : info.sample_rate;
    std::string level;
    if (t.normalize) {
        if (std::isfinite(info.loudness)) {
            double gain_db = loudness_target - info.loudness;
            if (gain_db > 0 && info.peak > 0) {
                const double headroom = normalize_peak_ceiling - 20.0 * std::log10(info.peak);
                if (gain_db > headroom) {
                    gain_db = std::max(0.0, headroom);
                    warnings.emplace_back(std::format("The source is raised by {:.1f} dB only, so its peaks stay below {:.0f} dBFS.", gain_db,
                        normalize_peak_ceiling));
                }
            }
            result.input_gain_db = gain_db;
            result.input_gain = std::pow(10.0, gain_db / 20.0);
            level = std::format(" · Source {:.1f} LUFS, gain {:+.1f} dB", info.loudness, gain_db);
        } else if (info.peak < 0) {
            level = " · Loudness measured when the render starts";
        } else {
            level = " · Source silent, gain unchanged";
        }
    }
    std::string rate;
    if (result.output_rate != info.sample_rate) {
        rate = std::format(" · Output {} kHz", format_number(result.output_rate / 1000.0));
    }
    if (t.debug > 0) {
        options.insert(options.end(), { "--debug", std::to_string(t.debug) });
    }
    if (t.debug == 3) {
        warnings.emplace_back("Diagnostic render: audible debug ticks are present in the output.");
    }

    std::vector<TimeAnchor> time_map = maps.time_points;
    if (!time_map.empty()) {
        const TimeAnchor last = time_map.back();
        if (last.source_frame == info.frame_count && last.target_frame != result.output_frames) {
            return fail("The final time-map target must match the duration selected in Time. Change the duration or the final point.");
        }
        if (last.source_frame < info.frame_count && last.target_frame >= result.output_frames) {
            return fail("An intermediate time-map target must fall before the selected output duration.");
        }
        if (last.source_frame != info.frame_count) {
            time_map.push_back({ info.frame_count, result.output_frames });
        }
        // Rubber Band 4.0.0 R3 divides the first target by the first source frame when it reads a key-frame
        // map, so an explicit 0 -> 0 origin makes its initial ratio NaN. The origin is implicit.
        if (time_map.front().source_frame == 0) {
            time_map.erase(time_map.begin());
            warnings.emplace_back("The origin 0 → 0 is implicit and omitted from the native time map for R3 compatibility.");
        }
        Maps normalized = maps;
        normalized.time_points = time_map;
        if (auto valid = validate_maps(normalized, info); !valid) {
            return fail(valid.error());
        }
    }
    result.time_map = std::move(time_map);
    result.pitch_map = maps.pitch_points;
    result.pitch_kind = maps.pitch_kind;
    result.summary = std::format("Time {:.9f}× · Frequency {:.9f}× · Expected {:.6f}s · R3/Finer {}{}{}", result.time_ratio,
        result.frequency_ratio, result.expected_duration, result.realtime ? "real-time file render" : "offline", level, rate);
    return result;
}

Result<Transform> convert_time(const RenderRequest& request, const AudioInfo& source, TimeMode mode)
{
    const auto resolved = plan(request, source);
    if (!resolved) {
        return fail(resolved.error());
    }
    Transform result = request.transform;
    switch (mode) {
    case TimeMode::tempo_change:
        result.time_value = (1.0 / resolved->time_ratio - 1.0) * 100.0;
        break;
    case TimeMode::tempo_multiplier:
        result.time_value = 1.0 / resolved->time_ratio;
        break;
    case TimeMode::time_ratio:
        result.time_value = resolved->time_ratio;
        break;
    case TimeMode::duration:
        result.time_value = resolved->expected_duration;
        break;
    case TimeMode::bpm:
        if (!std::isfinite(result.source_bpm) || result.source_bpm <= 0) {
            result.source_bpm = 120;
        }
        result.target_bpm = result.source_bpm / resolved->time_ratio;
        break;
    default:
        return fail("Unknown time mode.");
    }
    result.time_mode = mode;
    return result;
}

Result<Transform> convert_pitch(const RenderRequest& request, const AudioInfo& source, PitchMode mode)
{
    const auto resolved = plan(request, source);
    if (!resolved) {
        return fail(resolved.error());
    }
    Transform result = request.transform;
    switch (mode) {
    case PitchMode::unchanged:
        result.pitch_value = 0;
        if (request.maps.pitch_points.empty()) {
            result.preserve_formants = false;
        }
        break;
    case PitchMode::semitones:
        result.pitch_value = std::log2(resolved->frequency_ratio) * 12.0;
        break;
    case PitchMode::cents:
        result.pitch_value = std::log2(resolved->frequency_ratio) * 1200.0;
        break;
    case PitchMode::frequency:
        result.pitch_value = resolved->frequency_ratio;
        break;
    default:
        return fail("Unknown pitch mode.");
    }
    result.pitch_mode = mode;
    return result;
}

}
