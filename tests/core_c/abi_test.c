/* Calls the AudioStretch C ABI from C. argv[1] is an empty working folder (forward slashes). */

#include <audiostretch_c.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(condition) do { \
    if (!(condition)) { \
        fprintf(stderr, "Line %d: %s (%s)\n", __LINE__, #condition, audiostretch_last_error()); \
        return 1; \
    } \
} while (0)

static int progress_calls = 0;

static int32_t AUDIOSTRETCH_CALL count_progress(void* user_data, const char* phase, double fraction)
{
    (void)user_data;
    if (phase && fraction >= 0.0 && fraction <= 1.0) {
        ++progress_calls;
    }
    return 0;
}

static int32_t AUDIOSTRETCH_CALL cancel_progress(void* user_data, const char* phase, double fraction)
{
    (void)user_data;
    (void)fraction;
    return strcmp(phase, "Processing") == 0;
}

static void put16(FILE* file, unsigned value)
{
    fputc((int)(value & 0xFF), file);
    fputc((int)((value >> 8) & 0xFF), file);
}

static void put32(FILE* file, unsigned long value)
{
    put16(file, (unsigned)(value & 0xFFFF));
    put16(file, (unsigned)((value >> 16) & 0xFFFF));
}

/* One second of a 440 Hz tone as 16-bit mono PCM WAV. */
static int write_tone(const char* path)
{
    const unsigned long rate = 44100;
    unsigned long i;
    FILE* file = fopen(path, "wb");
    if (!file) {
        return 0;
    }
    fwrite("RIFF", 1, 4, file);
    put32(file, 36 + rate * 2);
    fwrite("WAVEfmt ", 1, 8, file);
    put32(file, 16);
    put16(file, 1);
    put16(file, 1);
    put32(file, rate);
    put32(file, rate * 2);
    put16(file, 2);
    put16(file, 16);
    fwrite("data", 1, 4, file);
    put32(file, rate * 2);
    for (i = 0; i < rate; ++i) {
        const double sample = 0.3 * sin(2.0 * 3.14159265358979 * 440.0 * (double)i / (double)rate);
        put16(file, (unsigned)(short)(sample * 32767.0) & 0xFFFF);
    }
    return fclose(file) == 0;
}

int main(int argc, char* argv[])
{
    uint32_t abi_version = 0;
    size_t required = 0;
    char version[64] = "";
    char input[1024];
    char output[1024];
    char job[4096];
    char* text;
    audiostretch_session* session = NULL;

    CHECK(audiostretch_get_abi_version(NULL) == AUDIOSTRETCH_INVALID_ARGUMENT);
    CHECK(audiostretch_last_error()[0] != '\0');
    CHECK(audiostretch_get_abi_version(&abi_version) == AUDIOSTRETCH_OK);
    CHECK(abi_version >= 1 && audiostretch_last_error()[0] == '\0');

    CHECK(audiostretch_get_version(NULL, 0, &required) == AUDIOSTRETCH_OK);
    CHECK(required > 1 && required <= sizeof(version));
    CHECK(audiostretch_get_version(version, required - 1, &required) == AUDIOSTRETCH_BUFFER_TOO_SMALL);
    CHECK(version[0] == '\0' && audiostretch_last_error()[0] != '\0');
    CHECK(audiostretch_get_version(version, required, &required) == AUDIOSTRETCH_OK);
    CHECK(strlen(version) + 1 == required && audiostretch_last_error()[0] == '\0');

    CHECK(argc == 2);
    snprintf(input, sizeof input, "%s/tone.wav", argv[1]);
    snprintf(output, sizeof output, "%s/stretched.flac", argv[1]);
    remove(output);
    CHECK(write_tone(input));

    CHECK(audiostretch_session_create(NULL) == AUDIOSTRETCH_INVALID_ARGUMENT);
    CHECK(audiostretch_session_create(&session) == AUDIOSTRETCH_OK && session);

    CHECK(audiostretch_session_probe(session, input) == AUDIOSTRETCH_OK);
    CHECK(audiostretch_session_text(session, NULL, 0, &required) == AUDIOSTRETCH_OK);
    text = (char*)malloc(required);
    CHECK(text && audiostretch_session_text(session, text, required, &required) == AUDIOSTRETCH_OK);
    CHECK(strstr(text, "\"frame_count\": 44100") != NULL);
    free(text);

    snprintf(job, sizeof job,
        "{\"input\":\"%s\",\"output\":\"%s\",\"encoding\":\"24\",\"transform\":{\"time_mode\":0,\"time_value\":25}}", input, output);
    CHECK(audiostretch_session_plan(session, job) == AUDIOSTRETCH_OK);
    CHECK(audiostretch_session_plan(session, "{") == AUDIOSTRETCH_FAILED && audiostretch_last_error()[0] != '\0');

    CHECK(audiostretch_session_render(session, job, 0, cancel_progress, NULL) == AUDIOSTRETCH_CANCELLED);
    CHECK(audiostretch_session_render(session, job, 0, count_progress, NULL) == AUDIOSTRETCH_OK);
    CHECK(progress_calls > 0);
    CHECK(audiostretch_session_text(session, NULL, 0, &required) == AUDIOSTRETCH_OK);
    text = (char*)malloc(required);
    CHECK(text && audiostretch_session_text(session, text, required, &required) == AUDIOSTRETCH_OK);
    CHECK(strstr(text, "\"schema_version\": 2") != NULL);
    free(text);

    /* The output now exists: rendering again needs approval. */
    CHECK(audiostretch_session_render(session, job, 0, NULL, NULL) == AUDIOSTRETCH_FAILED);
    CHECK(audiostretch_session_render(session, job, 1, NULL, NULL) == AUDIOSTRETCH_OK);

    CHECK(audiostretch_session_destroy(session) == AUDIOSTRETCH_OK);
    remove(input);
    remove(output);
    return 0;
}
