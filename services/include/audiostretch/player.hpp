#pragma once

#include <audiostretch/stream.hpp>

#include <QObject>
#include <QString>

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <thread>

namespace audiostretch {

// Plays audio on the default output device: a file as it is, or a live preview of a source stretched
// as StreamSettings describe. A producer thread keeps about a fifth of a second of audio ahead of the
// device, so nothing blocks the GUI thread. New ratios are heard within that fifth of a second; a seek,
// or a switch between the original and the stretched sound, cuts over at the heard position with short
// fades.
class Player final : public QObject {
    Q_OBJECT

public:
    // `silent` plays to a null device that consumes audio at the same pace, for tests.
    enum class Output { device, silent };

    explicit Player(QObject* parent = nullptr, Output output = Output::device);
    ~Player() override;

    // Starts playing `path` from `startSeconds` of the source, replacing any current playback. The
    // default settings play the file unchanged. Reports failure through failed().
    void play(const QString& path, const StreamSettings& settings = StreamSettings { .original = true }, double startSeconds = 0);
    // Applies new settings to the current playback.
    void setSettings(const StreamSettings& settings);
    // Continues the current playback from `seconds` of the source.
    void seek(double seconds);
    void stop();

    [[nodiscard]] bool playing() const noexcept;
    [[nodiscard]] QString currentPath() const;
    [[nodiscard]] StreamSettings settings() const;
    // The source position being heard, in seconds.
    [[nodiscard]] double position() const;

signals:
    void started(const QString& path);
    // Playback ended, by reaching the end of the source or by stop().
    void stopped();
    void failed(const QString& message);
    // The source position being heard, in seconds, about twenty times a second.
    void positionChanged(double seconds);
    // How many times in this playback the device ran out of audio.
    void underrunsChanged(int count);

private:
    struct Session;
    void finish(std::uint64_t id);
    void fail(std::uint64_t id, const QString& message);
    void retire();
    // Closes a session on the reaper thread: joining its producer and closing the device can take
    // as long as a seek or a decode, which the GUI thread must never wait for.
    void close(std::unique_ptr<Session> session);

    Output output_;
    std::uint64_t nextId_ = 1;
    std::unique_ptr<Session> session_;

    std::mutex reaperMutex_;
    std::condition_variable reaperWake_;
    std::deque<std::unique_ptr<Session>> closing_;
    bool reaperStop_ = false;
    std::thread reaper_;
};

}
