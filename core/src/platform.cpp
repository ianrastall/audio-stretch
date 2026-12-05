#include "platform.hpp"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <bcrypt.h>

#include <cstring>
#include <format>
#include <vector>

namespace audiostretch::platform {

namespace {

std::unexpected<std::string> fail(std::string message)
{
    return std::unexpected(std::move(message));
}

std::string system_message(DWORD code)
{
    wchar_t* buffer = nullptr;
    const DWORD length = FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr, code, 0, reinterpret_cast<wchar_t*>(&buffer), 0, nullptr);
    std::wstring text = length ? std::wstring(buffer, length) : std::format(L"Windows error {}", code);
    LocalFree(buffer);
    while (!text.empty() && (text.back() == L'\n' || text.back() == L'\r' || text.back() == L' ')) {
        text.pop_back();
    }
    const int bytes = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
    std::string utf8(static_cast<std::size_t>(bytes), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), utf8.data(), bytes, nullptr, nullptr);
    return utf8;
}

struct Handle {
    HANDLE value = INVALID_HANDLE_VALUE;
    explicit Handle(HANDLE h) noexcept
        : value(h)
    {
    }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    ~Handle()
    {
        if (value != INVALID_HANDLE_VALUE) {
            CloseHandle(value);
        }
    }
    explicit operator bool() const noexcept { return value != INVALID_HANDLE_VALUE; }
};

constexpr DWORD share_all = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;

}

Result<std::string> sha256_file(const std::filesystem::path& path, std::stop_token stop)
{
    Handle file(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
        FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
    if (!file) {
        return fail("Cannot read the file for hashing: " + system_message(GetLastError()));
    }
    BCRYPT_HASH_HANDLE hash = nullptr;
    if (BCryptCreateHash(BCRYPT_SHA256_ALG_HANDLE, &hash, nullptr, 0, nullptr, 0, 0) != 0) {
        return fail("Cannot start SHA-256.");
    }
    std::vector<unsigned char> buffer(std::size_t { 1 } << 20);
    while (true) {
        if (stop.stop_requested()) {
            BCryptDestroyHash(hash);
            return fail("Cancelled");
        }
        DWORD read = 0;
        if (!ReadFile(file.value, buffer.data(), static_cast<DWORD>(buffer.size()), &read, nullptr)) {
            const DWORD error = GetLastError();
            BCryptDestroyHash(hash);
            return fail("Cannot read the file for hashing: " + system_message(error));
        }
        if (read == 0) {
            break;
        }
        BCryptHashData(hash, buffer.data(), read, 0);
    }
    unsigned char digest[32] {};
    BCryptFinishHash(hash, digest, sizeof digest, 0);
    BCryptDestroyHash(hash);
    std::string hex;
    hex.reserve(64);
    for (const unsigned char byte : digest) {
        hex += std::format("{:02x}", byte);
    }
    return hex;
}

Fingerprint::Fingerprint(Fingerprint&& other) noexcept
    : handle_(std::exchange(other.handle_, nullptr))
    , size_(other.size_)
    , modified_(other.modified_)
    , volume_(other.volume_)
    , id_(other.id_)
{
}

Fingerprint& Fingerprint::operator=(Fingerprint&& other) noexcept
{
    if (this != &other) {
        release();
        handle_ = std::exchange(other.handle_, nullptr);
        size_ = other.size_;
        modified_ = other.modified_;
        volume_ = other.volume_;
        id_ = other.id_;
    }
    return *this;
}

Fingerprint::~Fingerprint()
{
    release();
}

void Fingerprint::release() noexcept
{
    if (handle_) {
        CloseHandle(handle_);
        handle_ = nullptr;
    }
}

Result<std::optional<Fingerprint>> Fingerprint::of(const std::filesystem::path& path)
{
    const DWORD attributes = GetFileAttributesW(path.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES) {
        const DWORD error = GetLastError();
        if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) {
            return std::optional<Fingerprint> {};
        }
        return fail("Cannot inspect the output path: " + system_message(error));
    }
    if (attributes & FILE_ATTRIBUTE_DIRECTORY) {
        return fail("The output path is not a regular file.");
    }
    HANDLE handle = CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES, share_all, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
        return fail("Cannot inspect the output path: " + system_message(GetLastError()));
    }
    Fingerprint result;
    result.handle_ = handle;
    FILE_BASIC_INFO basic {};
    FILE_STANDARD_INFO standard {};
    FILE_ID_INFO id {};
    if (!GetFileInformationByHandleEx(handle, FileBasicInfo, &basic, sizeof basic)
        || !GetFileInformationByHandleEx(handle, FileStandardInfo, &standard, sizeof standard)
        || !GetFileInformationByHandleEx(handle, FileIdInfo, &id, sizeof id)) {
        return fail("Cannot inspect the output path: " + system_message(GetLastError()));
    }
    result.size_ = static_cast<std::uint64_t>(standard.EndOfFile.QuadPart);
    result.modified_ = static_cast<std::uint64_t>(basic.LastWriteTime.QuadPart);
    result.volume_ = id.VolumeSerialNumber;
    std::memcpy(result.id_.data(), id.FileId.Identifier, result.id_.size());
    return std::optional<Fingerprint>(std::move(result));
}

bool Fingerprint::same_state(const Fingerprint& other) const noexcept
{
    return size_ == other.size_ && modified_ == other.modified_ && volume_ == other.volume_ && id_ == other.id_;
}

Result<bool> same_file(const std::filesystem::path& a, const std::filesystem::path& b)
{
    const auto identity = [](const std::filesystem::path& path) -> Result<std::optional<std::pair<std::uint64_t, std::array<unsigned char, 16>>>> {
        Handle handle(CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES, share_all, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr));
        if (!handle) {
            const DWORD error = GetLastError();
            if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) {
                return std::nullopt;
            }
            return fail("Cannot inspect a file: " + system_message(error));
        }
        FILE_ID_INFO id {};
        if (!GetFileInformationByHandleEx(handle.value, FileIdInfo, &id, sizeof id)) {
            return fail("Cannot inspect a file: " + system_message(GetLastError()));
        }
        std::array<unsigned char, 16> bytes {};
        std::memcpy(bytes.data(), id.FileId.Identifier, bytes.size());
        return std::pair { static_cast<std::uint64_t>(id.VolumeSerialNumber), bytes };
    };
    const auto first = identity(a);
    if (!first) {
        return fail(first.error());
    }
    const auto second = identity(b);
    if (!second) {
        return fail(second.error());
    }
    return first->has_value() && second->has_value() && **first == **second;
}

Result<void> publish(const std::filesystem::path& source, const std::filesystem::path& target, bool replace)
{
    const DWORD flags = MOVEFILE_WRITE_THROUGH | (replace ? MOVEFILE_REPLACE_EXISTING : 0);
    if (!MoveFileExW(source.c_str(), target.c_str(), flags)) {
        return fail("Cannot publish the output: " + system_message(GetLastError()));
    }
    return {};
}

}
