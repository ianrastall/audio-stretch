#pragma once

#include <audiostretch/model.hpp>

#include <functional>
#include <stop_token>

namespace audiostretch {

struct RenderCallbacks {
    // The current phase and the fraction (0-1) of that phase done. Called at most every 1024 frames.
    std::function<void(std::string_view phase, double fraction)> progress;
    // One log line: pipeline steps, notes and Rubber Band diagnostics.
    std::function<void(std::string_view line)> log;
};

struct RenderOutcome {
    AudioInfo source;
    AudioInfo output;
    RenderPlan plan;
    double actual_duration = 0;
    double duration_error = 0;  // actual - expected, seconds
    float gain = 1;  // final gain after any clipping recovery
    std::vector<std::string> clipping_messages;
    std::string receipt_json;
};

// Decodes the source, stretches it with Rubber Band R3 (Finer), encodes into a working folder next
// to the output, validates the result and publishes it with a same-volume move. The source is never
// opened for writing. The output is replaced only when request.overwrite is set and the destination
// is unchanged since the render started. Cancellation through `stop` returns cancelled_message.
[[nodiscard]] Result<RenderOutcome> render(const RenderRequest& request, std::stop_token stop, const RenderCallbacks& callbacks = {});

// The linked Rubber Band library version, such as "4.0.0".
[[nodiscard]] std::string_view rubberband_version() noexcept;

}
