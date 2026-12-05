#ifndef AUDIOSTRETCH_C_H
#define AUDIOSTRETCH_C_H

/* AudioStretch C ABI. Strings are UTF-8. Every function returns a status and never throws.
   Jobs, plans, probes and receipts are JSON in the AudioStretch job schema (see README.md). */

#include <stddef.h>
#include <stdint.h>

#if defined(_WIN32)
#if defined(AUDIOSTRETCH_C_BUILD)
#define AUDIOSTRETCH_API __declspec(dllexport)
#else
#define AUDIOSTRETCH_API __declspec(dllimport)
#endif
#define AUDIOSTRETCH_CALL __cdecl
#else
#define AUDIOSTRETCH_API __attribute__((visibility("default")))
#define AUDIOSTRETCH_CALL
#endif

#ifdef __cplusplus
#define AUDIOSTRETCH_NOEXCEPT noexcept
extern "C" {
#else
#define AUDIOSTRETCH_NOEXCEPT
#endif

/* Status codes never change meaning. */
typedef int32_t audiostretch_status;
enum {
    AUDIOSTRETCH_OK = 0,
    AUDIOSTRETCH_INVALID_ARGUMENT = 1,
    AUDIOSTRETCH_BUFFER_TOO_SMALL = 2,
    AUDIOSTRETCH_INTERNAL_ERROR = 3,
    AUDIOSTRETCH_FAILED = 4,    /* The operation failed; audiostretch_last_error says why. */
    AUDIOSTRETCH_CANCELLED = 5  /* The progress callback asked to stop. */
};

/* Increases with every incompatible change to this header. */
AUDIOSTRETCH_API audiostretch_status AUDIOSTRETCH_CALL audiostretch_get_abi_version(uint32_t* version) AUDIOSTRETCH_NOEXCEPT;

/* required receives the byte count including the NUL. Pass NULL and zero to query it. */
AUDIOSTRETCH_API audiostretch_status AUDIOSTRETCH_CALL audiostretch_get_version(char* buffer, size_t capacity, size_t* required) AUDIOSTRETCH_NOEXCEPT;

/* The UTF-8 message for the most recent failed call on this thread, or an empty string.
   Valid until the next call on this thread. */
AUDIOSTRETCH_API const char* AUDIOSTRETCH_CALL audiostretch_last_error(void) AUDIOSTRETCH_NOEXCEPT;

/* A session holds the text result of its last successful operation. One thread at a time. */
typedef struct audiostretch_session audiostretch_session;

/* Receives the current phase and the fraction (0 to 1) of it done. Return nonzero to cancel. */
typedef int32_t (AUDIOSTRETCH_CALL* audiostretch_progress_fn)(void* user_data, const char* phase, double fraction);

AUDIOSTRETCH_API audiostretch_status AUDIOSTRETCH_CALL audiostretch_session_create(audiostretch_session** session) AUDIOSTRETCH_NOEXCEPT;
AUDIOSTRETCH_API audiostretch_status AUDIOSTRETCH_CALL audiostretch_session_destroy(audiostretch_session* session) AUDIOSTRETCH_NOEXCEPT;

/* Decodes and hashes an audio file; the result text is its description as JSON. */
AUDIOSTRETCH_API audiostretch_status AUDIOSTRETCH_CALL audiostretch_session_probe(audiostretch_session* session, const char* path) AUDIOSTRETCH_NOEXCEPT;

/* Validates a job against its source; the result text is the processing plan as JSON. */
AUDIOSTRETCH_API audiostretch_status AUDIOSTRETCH_CALL audiostretch_session_plan(audiostretch_session* session, const char* job_json) AUDIOSTRETCH_NOEXCEPT;

/* Renders a job. overwrite approves replacing an existing output. progress may be NULL.
   The result text is the render receipt as JSON. */
AUDIOSTRETCH_API audiostretch_status AUDIOSTRETCH_CALL audiostretch_session_render(audiostretch_session* session, const char* job_json,
    int32_t overwrite, audiostretch_progress_fn progress, void* user_data) AUDIOSTRETCH_NOEXCEPT;

/* Copies the last result text. required receives the byte count including the NUL. */
AUDIOSTRETCH_API audiostretch_status AUDIOSTRETCH_CALL audiostretch_session_text(const audiostretch_session* session, char* buffer,
    size_t capacity, size_t* required) AUDIOSTRETCH_NOEXCEPT;

#ifdef __cplusplus
}
#endif

#endif
