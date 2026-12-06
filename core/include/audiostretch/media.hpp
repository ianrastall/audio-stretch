#pragma once

#include <audiostretch/model.hpp>

#include <functional>
#include <memory>
#include <stop_token>

namespace audiostretch {

// The first audio stream of a file, decoded by FFmpeg to interleaved 32-bit float at the source
// sample rate and channel count. Not thread-safe; one reader per thread.
class AudioReader {
public:
    [[nodiscard]] static Result<AudioReader> open(const std::filesystem::path& path);

    AudioReader(AudioReader&&) noexcept;
    AudioReader& operator=(AudioReader&&) noexcept;
    ~AudioReader();

    [[nodiscard]] std::uint32_t sample_rate() const noexcept;
    [[nodiscard]] std::uint32_t channels() const noexcept;
    [[nodiscard]] std::uint32_t bit_depth() const noexcept;
    [[nodiscard]] const std::string& codec() const noexcept;
    // The title tag, UTF-8, or empty when the file has none.
    [[nodiscard]] const std::string& title() const noexcept;
    [[nodiscard]] bool lossy() const noexcept;
    // The container's duration estimate in seconds, or 0. Exact counts come from decoding.
    [[nodiscard]] double estimated_duration() const noexcept;

    // Reads up to `frames` frames into `interleaved` (frames * channels floats). 0 means the end.
    [[nodiscard]] Result<std::size_t> read(float* interleaved, std::size_t frames);
    // Returns to the first frame.
    [[nodiscard]] Result<void> rewind();
    // Continues reading at `frame`. Frame 0 reopens the file, so it is exact. Other positions seek
    // the container and decode up to the frame; containers without timestamps decode from the start.
    [[nodiscard]] Result<void> seek(std::uint64_t frame);
    // The frame the next read() returns first.
    [[nodiscard]] std::uint64_t position() const noexcept;

private:
    struct State;
    explicit AudioReader(std::unique_ptr<State> state);
    std::unique_ptr<State> state_;
};

// Writes WAV (float, 24-bit or 16-bit PCM, RF64 when large) or FLAC (24-bit or 16-bit) with FFmpeg.
// Integer output uses triangular dither at the target precision. No tags are written.
class AudioWriter {
public:
    [[nodiscard]] static Result<AudioWriter> create(const std::filesystem::path& path, Container container, Encoding encoding,
        std::uint32_t sample_rate, std::uint32_t channels);

    AudioWriter(AudioWriter&&) noexcept;
    AudioWriter& operator=(AudioWriter&&) noexcept;
    ~AudioWriter();

    [[nodiscard]] Result<void> write(const float* interleaved, std::size_t frames);
    // Flushes the encoder and closes the file. Required for a valid file.
    [[nodiscard]] Result<void> finish();

private:
    struct State;
    explicit AudioWriter(std::unique_ptr<State> state);
    std::unique_ptr<State> state_;
};

// Called with the fraction (0-1) of a long operation; cheap and rate-limited by the caller.
using ProgressFunction = std::function<void(double fraction)>;

inline constexpr std::string_view cancelled_message = "Cancelled";
[[nodiscard]] inline bool is_cancelled(const std::string& error) noexcept { return error == cancelled_message; }

// Decodes the whole stream to count its frames exactly, and hashes the file, in parallel.
// Rejects formats outside 8-192 kHz, 1-8 channels and 1-2,147,483,647 frames.
[[nodiscard]] Result<AudioInfo> probe(const std::filesystem::path& path, std::stop_token stop = {}, const ProgressFunction& progress = {});

// SHA-256 of a file's bytes as lowercase hex.
[[nodiscard]] Result<std::string> file_sha256(const std::filesystem::path& path, std::stop_token stop = {});

// FFmpeg library versions, such as "libavcodec 62.11.100".
[[nodiscard]] std::vector<std::string> ffmpeg_versions();

}
