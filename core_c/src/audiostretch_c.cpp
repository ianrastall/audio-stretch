#include <audiostretch_c.h>

#include <audiostretch/job.hpp>
#include <audiostretch/media.hpp>
#include <audiostretch/render.hpp>
#include <audiostretch/transform.hpp>
#include <audiostretch/version.hpp>

#include <cstring>
#include <string>

struct audiostretch_session {
    std::string text;
};

namespace {

constexpr uint32_t abiVersion = 1;
thread_local std::string lastError;

audiostretch_status fail(audiostretch_status status, std::string message) noexcept
{
    try {
        lastError = std::move(message);
    } catch (...) {
        lastError.clear();
    }
    return status;
}

audiostretch_status copy_text(std::string_view text, char* buffer, size_t capacity, size_t* required) noexcept
{
    if (!required || (!buffer && capacity != 0)) {
        return fail(AUDIOSTRETCH_INVALID_ARGUMENT, "Provide a size output and a valid buffer or zero capacity.");
    }
    *required = text.size() + 1;
    if (!buffer) {
        return audiostretch_status {AUDIOSTRETCH_OK};
    }
    if (capacity < *required) {
        return fail(AUDIOSTRETCH_BUFFER_TOO_SMALL, "The buffer is too small.");
    }
    std::memcpy(buffer, text.data(), text.size());
    buffer[text.size()] = '\0';
    return audiostretch_status {AUDIOSTRETCH_OK};
}

std::filesystem::path path_from(const char* utf8)
{
    const std::string_view text(utf8);
    return std::filesystem::path(std::u8string(text.begin(), text.end()));
}

template <typename Operation>
audiostretch_status guarded(Operation&& operation) noexcept
{
    lastError.clear();
    try {
        return operation();
    } catch (const std::exception& error) {
        return fail(AUDIOSTRETCH_INTERNAL_ERROR, error.what());
    } catch (...) {
        return fail(AUDIOSTRETCH_INTERNAL_ERROR, "Unexpected internal error.");
    }
}

}

audiostretch_status AUDIOSTRETCH_CALL audiostretch_get_abi_version(uint32_t* version) noexcept
{
    lastError.clear();
    if (!version) {
        return fail(AUDIOSTRETCH_INVALID_ARGUMENT, "An ABI version output is required.");
    }
    *version = abiVersion;
    return audiostretch_status {AUDIOSTRETCH_OK};
}

audiostretch_status AUDIOSTRETCH_CALL audiostretch_get_version(char* buffer, size_t capacity, size_t* required) noexcept
{
    lastError.clear();
    return copy_text(audiostretch::version(), buffer, capacity, required);
}

const char* AUDIOSTRETCH_CALL audiostretch_last_error(void) noexcept
{
    return lastError.c_str();
}

audiostretch_status AUDIOSTRETCH_CALL audiostretch_session_create(audiostretch_session** session) noexcept
{
    return guarded([&] {
        if (!session) {
            return fail(AUDIOSTRETCH_INVALID_ARGUMENT, "A session output is required.");
        }
        *session = new audiostretch_session;
        return audiostretch_status {AUDIOSTRETCH_OK};
    });
}

audiostretch_status AUDIOSTRETCH_CALL audiostretch_session_destroy(audiostretch_session* session) noexcept
{
    lastError.clear();
    delete session;
    return audiostretch_status {AUDIOSTRETCH_OK};
}

audiostretch_status AUDIOSTRETCH_CALL audiostretch_session_probe(audiostretch_session* session, const char* path) noexcept
{
    return guarded([&] {
        if (!session || !path) {
            return fail(AUDIOSTRETCH_INVALID_ARGUMENT, "A session and a path are required.");
        }
        const auto info = audiostretch::probe(path_from(path));
        if (!info) {
            return fail(AUDIOSTRETCH_FAILED, info.error());
        }
        session->text = audiostretch::info_json(*info);
        return audiostretch_status {AUDIOSTRETCH_OK};
    });
}

audiostretch_status AUDIOSTRETCH_CALL audiostretch_session_plan(audiostretch_session* session, const char* job_json) noexcept
{
    return guarded([&] {
        if (!session || !job_json) {
            return fail(AUDIOSTRETCH_INVALID_ARGUMENT, "A session and a job are required.");
        }
        const auto request = audiostretch::parse_job(job_json);
        if (!request) {
            return fail(AUDIOSTRETCH_FAILED, request.error());
        }
        const auto source = request->source_info ? audiostretch::Result<audiostretch::AudioInfo>(*request->source_info)
                                                 : audiostretch::probe(request->input);
        if (!source) {
            return fail(AUDIOSTRETCH_FAILED, source.error());
        }
        const auto plan = audiostretch::plan(*request, *source);
        if (!plan) {
            return fail(AUDIOSTRETCH_FAILED, plan.error());
        }
        session->text = audiostretch::plan_json(*plan);
        return audiostretch_status {AUDIOSTRETCH_OK};
    });
}

audiostretch_status AUDIOSTRETCH_CALL audiostretch_session_render(audiostretch_session* session, const char* job_json, int32_t overwrite,
    audiostretch_progress_fn progress, void* user_data) noexcept
{
    return guarded([&] {
        if (!session || !job_json) {
            return fail(AUDIOSTRETCH_INVALID_ARGUMENT, "A session and a job are required.");
        }
        auto request = audiostretch::parse_job(job_json);
        if (!request) {
            return fail(AUDIOSTRETCH_FAILED, request.error());
        }
        request->overwrite = overwrite != 0;
        std::stop_source stop;
        audiostretch::RenderCallbacks callbacks;
        if (progress) {
            std::string phase_text;
            callbacks.progress = [&, phase_text](std::string_view phase, double fraction) mutable {
                phase_text.assign(phase);
                if (progress(user_data, phase_text.c_str(), fraction) != 0) {
                    stop.request_stop();
                }
            };
        }
        const auto outcome = audiostretch::render(*request, stop.get_token(), callbacks);
        if (!outcome) {
            return fail(audiostretch::is_cancelled(outcome.error()) ? AUDIOSTRETCH_CANCELLED : AUDIOSTRETCH_FAILED, outcome.error());
        }
        session->text = outcome->receipt_json;
        return audiostretch_status {AUDIOSTRETCH_OK};
    });
}

audiostretch_status AUDIOSTRETCH_CALL audiostretch_session_text(const audiostretch_session* session, char* buffer, size_t capacity,
    size_t* required) noexcept
{
    lastError.clear();
    if (!session) {
        return fail(AUDIOSTRETCH_INVALID_ARGUMENT, "A session is required.");
    }
    return copy_text(session->text, buffer, capacity, required);
}
