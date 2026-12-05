#include <audiostretch/player.hpp>

#include <audiostretch/media.hpp>

#include "miniaudio_config.hpp"

#include <QTimer>

#include <atomic>
#include <chrono>
#include <thread>

namespace audiostretch {

struct Player::Session {
    Player* owner = nullptr;
    QString path;
    ma_pcm_rb ring {};
    ma_device device {};
    bool ring_ready = false;
    bool device_ready = false;
    std::uint32_t channels = 0;
    std::uint32_t sample_rate = 0;
    std::atomic<bool> decoded { false };
    std::atomic<bool> ended { false };
    std::atomic<std::uint64_t> played { 0 };
    QTimer* clock = nullptr;
    std::jthread decoder;

    ~Session()
    {
        decoder.request_stop();
        if (decoder.joinable()) {
            decoder.join();
        }
        if (device_ready) {
            ma_device_uninit(&device);
        }
        if (ring_ready) {
            ma_pcm_rb_uninit(&ring);
        }
        delete clock;
    }

    // The device's real-time callback: copy decoded frames, or silence while waiting or after the end.
    static void render(ma_device* device, void* output, const void*, ma_uint32 frames)
    {
        auto* session = static_cast<Session*>(device->pUserData);
        auto* out = static_cast<float*>(output);
        ma_uint32 done = 0;
        while (done < frames) {
            ma_uint32 count = frames - done;
            void* data = nullptr;
            if (ma_pcm_rb_acquire_read(&session->ring, &count, &data) != MA_SUCCESS || count == 0) {
                break;
            }
            std::copy_n(static_cast<const float*>(data), std::size_t { count } * session->channels, out + std::size_t { done } * session->channels);
            ma_pcm_rb_commit_read(&session->ring, count);
            done += count;
        }
        std::fill(out + std::size_t { done } * session->channels, out + std::size_t { frames } * session->channels, 0.0f);
        session->played.fetch_add(done, std::memory_order_relaxed);
        if (done == 0 && session->decoded.load(std::memory_order_acquire) && !session->ended.exchange(true)) {
            QMetaObject::invokeMethod(session->owner, [owner = session->owner, session] { owner->finish(session); }, Qt::QueuedConnection);
        }
    }
};

Player::Player(QObject* parent)
    : QObject(parent)
{
}

Player::~Player()
{
    session_.reset();
}

bool Player::playing() const noexcept
{
    return static_cast<bool>(session_);
}

QString Player::currentPath() const
{
    return session_ ? session_->path : QString();
}

void Player::stop()
{
    if (session_) {
        session_.reset();
        emit stopped();
    }
}

void Player::finish(Session* session)
{
    if (session_.get() == session) {
        stop();
    }
}

void Player::play(const QString& path)
{
    stop();
    auto session = std::make_unique<Session>();
    session->owner = this;
    session->path = path;
    session->clock = new QTimer;
    session->clock->setInterval(100);
    Session* raw = session.get();
    connect(session->clock, &QTimer::timeout, this, [this, raw] {
        if (session_.get() == raw && raw->sample_rate > 0) {
            emit positionChanged(static_cast<double>(raw->played.load(std::memory_order_relaxed)) / raw->sample_rate);
        }
    });

    const std::filesystem::path file(path.toStdWString());
    session->decoder = std::jthread([this, raw, file](std::stop_token stop) {
        const auto report = [&](const QString& message) {
            QMetaObject::invokeMethod(this, [this, raw, message] {
                if (session_.get() == raw) {
                    session_.reset();
                    emit failed(message);
                }
            }, Qt::QueuedConnection);
        };
        auto reader = AudioReader::open(file);
        if (!reader) {
            report(QString::fromStdString(reader.error()));
            return;
        }
        raw->channels = reader->channels();
        raw->sample_rate = reader->sample_rate();
        if (raw->channels == 0 || raw->sample_rate == 0) {
            report(QStringLiteral("The file has no playable audio."));
            return;
        }
        if (ma_pcm_rb_init(ma_format_f32, raw->channels, raw->sample_rate, nullptr, nullptr, &raw->ring) != MA_SUCCESS) {
            report(QStringLiteral("Cannot prepare audio playback."));
            return;
        }
        raw->ring_ready = true;
        ma_device_config config = ma_device_config_init(ma_device_type_playback);
        config.playback.format = ma_format_f32;
        config.playback.channels = raw->channels;
        config.sampleRate = raw->sample_rate;
        config.dataCallback = &Session::render;
        config.pUserData = raw;
        if (ma_device_init(nullptr, &config, &raw->device) != MA_SUCCESS) {
            report(QStringLiteral("No audio output device is available."));
            return;
        }
        raw->device_ready = true;

        std::vector<float> buffer(std::size_t { 4096 } * raw->channels);
        bool running = false;
        while (!stop.stop_requested()) {
            const auto count = reader->read(buffer.data(), 4096);
            if (!count) {
                report(QString::fromStdString(count.error()));
                return;
            }
            std::size_t offset = 0;
            while (offset < *count && !stop.stop_requested()) {
                ma_uint32 writable = static_cast<ma_uint32>(*count - offset);
                void* data = nullptr;
                if (ma_pcm_rb_acquire_write(&raw->ring, &writable, &data) == MA_SUCCESS && writable > 0) {
                    std::copy_n(buffer.data() + offset * raw->channels, std::size_t { writable } * raw->channels, static_cast<float*>(data));
                    ma_pcm_rb_commit_write(&raw->ring, writable);
                    offset += writable;
                } else {
                    if (!running) {
                        // The ring is full: start the device and let it drain.
                        if (ma_device_start(&raw->device) != MA_SUCCESS) {
                            report(QStringLiteral("Cannot start audio playback."));
                            return;
                        }
                        running = true;
                        QMetaObject::invokeMethod(this, [this, raw] {
                            if (session_.get() == raw) {
                                raw->clock->start();
                                emit started(raw->path);
                            }
                        }, Qt::QueuedConnection);
                    }
                    std::this_thread::sleep_for(std::chrono::milliseconds(5));
                }
            }
            if (*count == 0) {
                break;
            }
        }
        raw->decoded.store(true, std::memory_order_release);
        if (!running && !stop.stop_requested()) {
            if (ma_device_start(&raw->device) != MA_SUCCESS) {
                report(QStringLiteral("Cannot start audio playback."));
                return;
            }
            QMetaObject::invokeMethod(this, [this, raw] {
                if (session_.get() == raw) {
                    raw->clock->start();
                    emit started(raw->path);
                }
            }, Qt::QueuedConnection);
        }
    });
    session_ = std::move(session);
}

}
