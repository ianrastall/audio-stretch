#include <audiostretch/job.hpp>
#include <audiostretch/media.hpp>
#include <audiostretch/render.hpp>
#include <audiostretch/tempo.hpp>
#include <audiostretch/transform.hpp>
#include <audiostretch/version.hpp>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <format>
#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
#include <optional>
#include <print>
#include <string>
#include <vector>

namespace {

using namespace audiostretch;

std::stop_source interrupt;

BOOL WINAPI on_console_event(DWORD event)
{
    if (event == CTRL_C_EVENT || event == CTRL_BREAK_EVENT) {
        interrupt.request_stop();
        return TRUE;
    }
    return FALSE;
}

constexpr std::string_view usage = R"(Usage:
  audio-stretch-cli --input <audio> --output <file.wav|file.flac> [options]
  audio-stretch-cli --job <job-or-receipt.json|-> [--input <audio>] [--output <file>] [--overwrite]
  audio-stretch-cli --probe <audio>
  audio-stretch-cli --detect-tempo <audio>
  audio-stretch-cli --version

Time (choose one; default is unchanged):
  --tempo-change <percent>   +5 plays 5% faster; output duration = source / 1.05
  --tempo-speed <x>          Tempo multiplier
  --bpm <from>:<to>          Convert between tempos
  --time <ratio>             Duration multiplier; above 1 lengthens
  --duration <seconds>       Target duration

Pitch (choose one; default is unchanged):
  --pitch <semitones>  --cents <cents>  --frequency <ratio>
  --formant                  Preserve formants

Processing:
  --realtime                 Use the real-time engine for the file render
  --draft                    R3 short-window draft (lower CPU and quality)
  --pitch-hq                 High-quality pitch in real-time processing
  --centre-focus             Stereo centre focus
  --clamp                    Clamp clipping instead of restarting at reduced gain
  --normalize                Bring the source to -16 LUFS before stretching
  --debug <0-3>              Rubber Band diagnostics; 3 needs --diagnostic-ticks
  --diagnostic-ticks         Allow audible debug ticks at level 3

Steady tempo:
  --steady-tempo             Detect the beat and move it onto an even grid at the
                             average tempo; the time option still sets the speed

Maps (two columns: source position, then target, semitone shift or frequency ratio):
  --timemap <file>  --pitchmap <file>  --freqmap <file>
  --map-seconds              Positions are seconds instead of sample frames

Output:
  --encoding float|24|16     Default float for WAV, 24 for FLAC
  --rate <hz>                Output sample rate; default is the source rate
  --overwrite                Replace an existing output
  --plan                     Print the processing plan and stop
  --receipt <file>           Also save the render receipt to a new file
  --quiet                    No progress or log on standard error

A successful render prints its receipt as JSON on standard output.
)";

struct Options {
    std::map<std::string, std::string, std::less<>> values;
    std::vector<std::string> flags;

    [[nodiscard]] bool has(std::string_view name) const
    {
        return values.contains(name) || std::ranges::find(flags, name) != flags.end();
    }
    [[nodiscard]] std::optional<std::string> value(std::string_view name) const
    {
        const auto found = values.find(name);
        return found == values.end() ? std::nullopt : std::optional(found->second);
    }
};

std::string utf8(std::wstring_view text)
{
    const int bytes = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
    std::string result(static_cast<std::size_t>(bytes), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), result.data(), bytes, nullptr, nullptr);
    return result;
}

std::filesystem::path path_of(const std::string& text)
{
    return std::filesystem::absolute(std::filesystem::path(std::u8string(text.begin(), text.end())));
}

std::string display(const std::filesystem::path& path)
{
    const auto text = path.u8string();
    return std::string(text.begin(), text.end());
}

std::optional<std::string> read_text(const std::filesystem::path& path)
{
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        return std::nullopt;
    }
    return std::string(std::istreambuf_iterator<char>(file), {});
}

int failure(std::string_view message, int code = 1)
{
    std::println(stderr, "audio-stretch-cli: {}", message);
    return code;
}

int exit_code(const std::string& error)
{
    return is_cancelled(error) ? 130 : 1;
}

int run(int argc, wchar_t* argv[])
{
    static constexpr std::array<std::string_view, 20> valued { "--rate", "--input", "--output", "--job", "--probe", "--detect-tempo", "--tempo-change", "--tempo-speed",
        "--bpm", "--time", "--duration", "--pitch", "--cents", "--frequency", "--debug", "--timemap", "--pitchmap", "--freqmap",
        "--encoding", "--receipt" };
    static constexpr std::array<std::string_view, 15> switches { "--normalize", "--formant", "--realtime", "--draft", "--pitch-hq", "--centre-focus", "--steady-tempo",
        "--clamp", "--diagnostic-ticks", "--map-seconds", "--overwrite", "--plan", "--quiet", "--version", "--help" };

    Options options;
    for (int i = 1; i < argc; ++i) {
        const std::string argument = utf8(argv[i]);
        if (std::ranges::find(valued, argument) != valued.end()) {
            if (i + 1 >= argc) {
                return failure(std::format("{} needs a value.", argument), 2);
            }
            if (options.values.contains(argument)) {
                return failure(std::format("{} appears more than once.", argument), 2);
            }
            options.values[argument] = utf8(argv[++i]);
        } else if (std::ranges::find(switches, argument) != switches.end()) {
            options.flags.push_back(argument);
        } else {
            return failure(std::format("Unknown argument {}. Run --help for usage.", argument), 2);
        }
    }

    if (options.has("--version")) {
        std::println("audio-stretch-cli {}", version());
        return 0;
    }
    if (options.has("--help") || argc == 1) {
        std::print("{}", usage);
        return 0;
    }
    const bool quiet = options.has("--quiet");

    if (const auto probed = options.value("--probe")) {
        const auto info = probe(path_of(*probed), interrupt.get_token());
        if (!info) {
            return failure(info.error(), exit_code(info.error()));
        }
        std::print("{}", info_json(*info));
        return 0;
    }

    if (const auto detected = options.value("--detect-tempo")) {
        const auto analysis = analyze_tempo(path_of(*detected), interrupt.get_token());
        if (!analysis) {
            return failure(analysis.error(), exit_code(analysis.error()));
        }
        std::string beats;
        for (const double frame : analysis->beats) {
            beats += std::format("{}{:.4f}", beats.empty() ? "" : ", ", frame / analysis->sample_rate);
        }
        std::print("{{\n  \"reliable\": {},\n  \"bpm\": {:.3f},\n  \"slowest_bpm\": {:.3f},\n  \"fastest_bpm\": {:.3f},\n"
                   "  \"drift_seconds\": {:.4f},\n  \"alignment\": {:.3f},\n  \"summary\": \"{}\",\n  \"beat_seconds\": [{}]\n}}\n",
            analysis->reliable, analysis->bpm, analysis->slowest_bpm, analysis->fastest_bpm, analysis->drift, analysis->alignment,
            analysis->summary, beats);
        return 0;
    }

    RenderRequest request;
    if (const auto job = options.value("--job")) {
        const std::optional<std::string> text = *job == "-" ? std::optional(std::string(std::istreambuf_iterator<char>(std::cin), {}))
                                                            : read_text(path_of(*job));
        if (!text) {
            return failure("Cannot read the job file.");
        }
        auto parsed = parse_job(*text);
        if (!parsed) {
            return failure(parsed.error());
        }
        request = std::move(*parsed);
        if (const auto input = options.value("--input")) {
            request.input = path_of(*input);
        }
        if (const auto output = options.value("--output")) {
            request.output = path_of(*output);
        }
    } else {
        const auto input = options.value("--input");
        const auto output = options.value("--output");
        if (!input || !output) {
            return failure("Give --input and --output, or --job. Run --help for usage.", 2);
        }
        request.input = path_of(*input);
        request.output = path_of(*output);
        Transform& t = request.transform;

        std::string error;
        const auto number = [&](std::string_view name) -> std::optional<double> {
            const auto text = options.value(name);
            if (!text) {
                return std::nullopt;
            }
            const auto value = parse_number(*text);
            if (!value && error.empty()) {
                error = std::format("{} needs a number (use a decimal point).", name);
            }
            return value;
        };
        int time_options = 0;
        for (const auto& [flag, mode] : { std::pair { "--tempo-change", TimeMode::tempo_change }, { "--tempo-speed", TimeMode::tempo_multiplier },
                 { "--time", TimeMode::time_ratio }, { "--duration", TimeMode::duration } }) {
            if (const auto value = number(flag)) {
                t.time_mode = mode;
                t.time_value = *value;
                ++time_options;
            }
        }
        if (const auto bpm = options.value("--bpm")) {
            const auto colon = bpm->find(':');
            const auto from = colon == std::string::npos ? std::nullopt : parse_number(std::string_view(*bpm).substr(0, colon));
            const auto to = colon == std::string::npos ? std::nullopt : parse_number(std::string_view(*bpm).substr(colon + 1));
            if (!from || !to) {
                return failure("--bpm needs <from>:<to>, such as 120:150.", 2);
            }
            t.time_mode = TimeMode::bpm;
            t.source_bpm = *from;
            t.target_bpm = *to;
            ++time_options;
        }
        int pitch_options = 0;
        for (const auto& [flag, mode] : { std::pair { "--pitch", PitchMode::semitones }, { "--cents", PitchMode::cents }, { "--frequency", PitchMode::frequency } }) {
            if (const auto value = number(flag)) {
                t.pitch_mode = mode;
                t.pitch_value = *value;
                ++pitch_options;
            }
        }
        if (!error.empty()) {
            return failure(error, 2);
        }
        if (time_options > 1 || pitch_options > 1) {
            return failure("Choose one time option and one pitch option.", 2);
        }
        if (const auto debug = options.value("--debug")) {
            const auto level = parse_number(*debug);
            if (!level || *level < 0 || *level > 1000 || *level != std::floor(*level)) {
                return failure("--debug needs a whole number from 0 to 3.", 2);
            }
            t.debug = static_cast<std::uint32_t>(*level);
        }
        t.preserve_formants = options.has("--formant");
        t.realtime = options.has("--realtime");
        t.short_window = options.has("--draft");
        t.pitch_hq = options.has("--pitch-hq");
        t.clamp = options.has("--clamp");
        t.normalize = options.has("--normalize");
        t.diagnostic_ticks = options.has("--diagnostic-ticks");
        request.centre_focus = options.has("--centre-focus");

        request.encoding = container_for(request.output) == Container::flac ? Encoding::pcm24 : Encoding::float32;
        if (const auto encoding = options.value("--encoding")) {
            const auto parsed = parse_encoding(*encoding);
            if (!parsed) {
                return failure("--encoding must be float, 24 or 16.", 2);
            }
            request.encoding = *parsed;
        }

        if (options.has("--pitchmap") && options.has("--freqmap")) {
            return failure("Choose a pitch map or a frequency map, not both.", 2);
        }
        if (options.has("--timemap") || options.has("--pitchmap") || options.has("--freqmap")) {
            const auto source = probe(request.input, interrupt.get_token());
            if (!source) {
                return failure(source.error(), exit_code(source.error()));
            }
            for (const auto& [flag, kind] : { std::pair { "--timemap", MapKind::time }, { "--pitchmap", MapKind::pitch }, { "--freqmap", MapKind::frequency } }) {
                const auto file = options.value(flag);
                if (!file) {
                    continue;
                }
                const auto text = read_text(path_of(*file));
                if (!text) {
                    return failure(std::format("Cannot read the map file for {}.", flag));
                }
                auto maps = import_map(*text, kind, options.has("--map-seconds"), request.maps, *source);
                if (!maps) {
                    return failure(maps.error());
                }
                request.maps = std::move(*maps);
            }
            request.source_info = *source;
        }
    }
    request.overwrite = options.has("--overwrite");
    if (const auto rate = options.value("--rate")) {
        const auto hz = parse_number(*rate);
        if (!hz || *hz < 8000 || *hz > 192000 || *hz != std::floor(*hz)) {
            return failure("--rate needs a whole number of hertz from 8000 to 192000, such as 44100.", 2);
        }
        request.output_rate = static_cast<std::uint32_t>(*hz);
    }

    // Steady tempo: from the switch, or from a job that asks for it without carrying its map.
    if (options.has("--steady-tempo") || (request.transform.steady_tempo && request.maps.time_points.empty())) {
        if (options.has("--timemap")) {
            return failure("--steady-tempo makes its own time map; leave out --timemap.", 2);
        }
        auto source = request.source_info ? Result<AudioInfo>(*request.source_info) : probe(request.input, interrupt.get_token());
        if (!source) {
            return failure(source.error(), exit_code(source.error()));
        }
        const auto analysis = analyze_tempo(request.input, interrupt.get_token());
        if (!analysis) {
            return failure(analysis.error(), exit_code(analysis.error()));
        }
        if (!quiet) {
            std::println(stderr, "Tempo: {}", analysis->summary);
        }
        const bool wanted_realtime = request.transform.realtime;
        if (auto applied = apply_steady_tempo(request, *source, *analysis); !applied) {
            return failure(applied.error());
        }
        if (wanted_realtime && !quiet) {
            std::println(stderr, "Steady tempo renders with the offline engine; --realtime does not apply.");
        }
        request.source_info = *source;
    }

    if (options.has("--plan")) {
        auto source = request.source_info ? Result<AudioInfo>(*request.source_info) : probe(request.input, interrupt.get_token());
        if (!source) {
            return failure(source.error(), exit_code(source.error()));
        }
        const auto resolved = plan(request, *source);
        if (!resolved) {
            return failure(resolved.error());
        }
        std::print("{}", plan_json(*resolved));
        return 0;
    }

    std::optional<std::filesystem::path> receipt_path;
    if (const auto receipt = options.value("--receipt")) {
        receipt_path = path_of(*receipt);
        std::error_code exists_error;
        if (std::filesystem::exists(*receipt_path, exists_error)) {
            return failure("The receipt file already exists. Choose a new file.", 2);
        }
        if (auto valid = validate_artifact_path(*receipt_path, request); !valid) {
            return failure(valid.error(), 2);
        }
    }

    std::string current_phase;
    int last_percent = -1;
    RenderCallbacks callbacks;
    if (!quiet) {
        callbacks.progress = [&](std::string_view phase, double fraction) {
            const int percent = static_cast<int>(fraction * 100);
            if (phase == current_phase && percent == last_percent) {
                return;
            }
            if (phase != current_phase && !current_phase.empty()) {
                std::print(stderr, "\n");
            }
            current_phase = phase;
            last_percent = percent;
            std::print(stderr, "\r{} {}%", phase, percent);
        };
        callbacks.log = [&](std::string_view line) {
            if (!current_phase.empty()) {
                std::print(stderr, "\n");
                current_phase.clear();
            }
            std::println(stderr, "{}", line);
        };
    }
    const auto outcome = render(request, interrupt.get_token(), callbacks);
    if (!quiet && !current_phase.empty()) {
        std::print(stderr, "\n");
    }
    if (!outcome) {
        return failure(outcome.error(), exit_code(outcome.error()));
    }
    if (receipt_path) {
        std::ofstream file(*receipt_path, std::ios::binary);
        file << outcome->receipt_json;
        if (!file) {
            return failure(std::format("The audio was rendered, but the receipt could not be saved to {}.", display(*receipt_path)));
        }
    }
    std::print("{}", outcome->receipt_json);
    return 0;
}

}

int wmain(int argc, wchar_t* argv[])
{
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleCtrlHandler(on_console_event, TRUE);
    try {
        return run(argc, argv);
    } catch (const std::exception& error) {
        return failure(error.what());
    }
}
