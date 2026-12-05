#pragma once

#include <audiostretch/model.hpp>

namespace audiostretch {

// Render jobs and receipts use the Jupiter AudioStretch 0.3.0 JSON schema: snake_case keys and
// enum numbers. A job is the request object; a receipt holds it under "request".

// A job that replays `request` with overwrite disabled. Includes the recorded source identity.
[[nodiscard]] std::string job_json(const RenderRequest& request);
// Reads a job or a receipt. Overwrite is always disabled; the caller approves replacement separately.
[[nodiscard]] Result<RenderRequest> parse_job(std::string_view json);

[[nodiscard]] std::string info_json(const AudioInfo& info);
[[nodiscard]] std::string plan_json(const RenderPlan& plan);

// Rejects a job, map or receipt path that is the request's source or output audio, or an alias of it.
[[nodiscard]] Result<void> validate_artifact_path(const std::filesystem::path& artifact, const RenderRequest& request);

// A PowerShell script that replays `request` through the CLI at `cli`.
[[nodiscard]] std::string replay_script(const RenderRequest& request, const std::filesystem::path& cli);
// The equivalent single CLI command line for display, quoted for PowerShell.
[[nodiscard]] std::string cli_command(const RenderRequest& request, const std::filesystem::path& cli);

}
