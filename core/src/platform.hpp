#pragma once

#include <audiostretch/model.hpp>

#include <array>
#include <stop_token>

// Windows file services for the core: hashing, file identity and atomic publication.
namespace audiostretch::platform {

[[nodiscard]] Result<std::string> sha256_file(const std::filesystem::path& path, std::stop_token stop);

// Size, modification time and volume/file identity of an existing file, with a handle that keeps
// the identity live without blocking other readers, writers or a later replacement.
class Fingerprint {
public:
    Fingerprint() = default;
    Fingerprint(Fingerprint&& other) noexcept;
    Fingerprint& operator=(Fingerprint&& other) noexcept;
    Fingerprint(const Fingerprint&) = delete;
    Fingerprint& operator=(const Fingerprint&) = delete;
    ~Fingerprint();

    // No value when the path does not exist; an error when it is not a regular file.
    [[nodiscard]] static Result<std::optional<Fingerprint>> of(const std::filesystem::path& path);
    [[nodiscard]] bool same_state(const Fingerprint& other) const noexcept;
    void release() noexcept;  // closes the handle; the recorded values remain

private:
    void* handle_ = nullptr;
    std::uint64_t size_ = 0;
    std::uint64_t modified_ = 0;
    std::uint64_t volume_ = 0;
    std::array<unsigned char, 16> id_ {};
};

// True when both paths name the same existing file, including hard links and other aliases.
[[nodiscard]] Result<bool> same_file(const std::filesystem::path& a, const std::filesystem::path& b);

// A same-volume move; replaces an existing target only when `replace` is set.
[[nodiscard]] Result<void> publish(const std::filesystem::path& source, const std::filesystem::path& target, bool replace);

}
