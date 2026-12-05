#pragma once

#include <QObject>
#include <QString>

#include <memory>

namespace audiostretch {

// Plays one audio file at a time on the default output device. Decoding runs on its own thread and
// the device callback only copies from a ring buffer, so nothing blocks the GUI thread.
class Player final : public QObject {
    Q_OBJECT

public:
    explicit Player(QObject* parent = nullptr);
    ~Player() override;

    // Starts playing `path`, stopping any current playback. Reports failure through failed().
    void play(const QString& path);
    void stop();
    [[nodiscard]] bool playing() const noexcept;
    [[nodiscard]] QString currentPath() const;

signals:
    void started(const QString& path);
    // Playback ended, by reaching the end of the file or by stop().
    void stopped();
    void failed(const QString& message);
    // Seconds of audio played so far, about ten times a second.
    void positionChanged(double seconds);

private:
    struct Session;
    void finish(Session* session);

    std::unique_ptr<Session> session_;
};

}
