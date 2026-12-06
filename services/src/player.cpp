#include <audiostretch/player.hpp>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include "miniaudio_config.hpp"

#include <QTimer>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <deque>
#include <mutex>
#include <optional>
#include <thread>
#include <utility>

namespace audiostretch {

namespace {

constexpr double buffer_seconds = 0.2;  // audio kept ahead of the device
constexpr double prime_seconds = 0.06;  // buffered before the device starts or resumes
constexpr double fade_seconds = 0.005;  // fade-out before a cut or a stop
constexpr std::size_t chunk_frames = 1024;
constexpr auto flush_timeout = std::chrono::milliseconds(500);

// The source position of the frame written at `written`, and how far the source advances per frame.
struct Marker {
    std::uint64_t written = 0;
    double position = 0;
    double speed = 1;
};

void raise_priority()
{
    // The producer feeds a real-time device; let it run ahead of ordinary work.
    static_cast<void>(SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL));
}

}

struct Player::Session {
    Player* owner = nullptr;
    std::uint64_t id = 0;
    QString path;
    QTimer* clock = nullptr;
    StreamSettings settings;  // as last requested; the GUI thread's copy
    double start = 0;

    bool silent = false;
    ma_pcm_rb ring {};
    ma_context context {};
    ma_device device {};
    bool ring_ready = false;
    bool context_ready = false;
    bool device_ready = false;
    std::uint32_t channels = 0;
    std::uint32_t source_rate = 0;
    std::uint32_t fade_frames = 0;
    std::atomic<bool> ready { false };  // the fields above are set

    // Shared with the device callback.
    std::atomic<bool> priming { true };  // play silence until enough is buffered
    std::atomic<bool> input_ended { false };
    std::atomic<bool> finished { false };
    std::atomic<bool> flush_request { false };
    std::atomic<bool> flush_done { false };
    std::atomic<bool> fading_out { false };
    std::atomic<std::uint64_t> consumed { 0 };  // frames taken from the ring, played or discarded
    std::atomic<int> underruns { 0 };
    std::uint32_t fade_left = 0;  // callback only
    int reported_underruns = 0;  // GUI only

    // Requests from the GUI thread to the producer.
    std::mutex request_mutex;
    std::optional<StreamSettings> next_settings;
    std::optional<double> next_seek;
    std::atomic<bool> requested { false };

    mutable std::mutex marker_mutex;
    std::deque<Marker> markers;

    std::jthread producer;

    ~Session()
    {
        producer.request_stop();
        if (producer.joinable()) {
            producer.join();
        }
        if (device_ready) {
            ma_device_uninit(&device);
        }
        if (context_ready) {
            ma_context_uninit(&context);
        }
        if (ring_ready) {
            ma_pcm_rb_uninit(&ring);
        }
        delete clock;
    }

    // The source frame being heard.
    [[nodiscard]] double heard_frame() const
    {
        const std::uint64_t at = consumed.load(std::memory_order_acquire);
        const std::scoped_lock lock(marker_mutex);
        if (markers.empty()) {
            return start * source_rate;
        }
        auto it = std::ranges::upper_bound(markers, at, {}, &Marker::written);
        const Marker& marker = it == markers.begin() ? markers.front() : *std::prev(it);
        return marker.position + static_cast<double>(at - std::min(at, marker.written)) * marker.speed;
    }

    void add_marker(Marker marker)
    {
        const std::uint64_t at = consumed.load(std::memory_order_acquire);
        const std::scoped_lock lock(marker_mutex);
        while (markers.size() > 1 && markers[1].written <= at) {
            markers.pop_front();
        }
        if (!markers.empty() && markers.back().written == marker.written) {
            markers.back() = marker;
        } else {
            markers.push_back(marker);
        }
    }

    // Copies up to `frames` frames from the ring with a gain ramp; returns how many it copied.
    ma_uint32 take(float* out, ma_uint32 frames, float gain, float step)
    {
        ma_uint32 done = 0;
        while (done < frames) {
            ma_uint32 count = frames - done;
            void* data = nullptr;
            if (ma_pcm_rb_acquire_read(&ring, &count, &data) != MA_SUCCESS || count == 0) {
                break;
            }
            const auto* from = static_cast<const float*>(data);
            float* to = out + std::size_t { done } * channels;
            if (step == 0 && gain == 1) {
                std::copy_n(from, std::size_t { count } * channels, to);
            } else {
                for (ma_uint32 i = 0; i < count; ++i) {
                    const float g = std::max(0.0f, gain + step * static_cast<float>(i));
                    for (std::uint32_t c = 0; c < channels; ++c) {
                        to[std::size_t { i } * channels + c] = from[std::size_t { i } * channels + c] * g;
                    }
                }
                gain += step * static_cast<float>(count);
            }
            ma_pcm_rb_commit_read(&ring, count);
            done += count;
        }
        consumed.fetch_add(done, std::memory_order_acq_rel);
        return done;
    }

    void discard()
    {
        ma_uint32 count = 0;
        while ((count = ma_pcm_rb_available_read(&ring)) > 0) {
            void* data = nullptr;
            if (ma_pcm_rb_acquire_read(&ring, &count, &data) != MA_SUCCESS || count == 0) {
                break;
            }
            ma_pcm_rb_commit_read(&ring, count);
            consumed.fetch_add(count, std::memory_order_acq_rel);
        }
    }

    // The device's real-time callback.
    static void render(ma_device* device, void* output, const void*, ma_uint32 frames)
    {
        auto* s = static_cast<Session*>(device->pUserData);
        auto* out = static_cast<float*>(output);
        ma_uint32 done = 0;
        const float step = -1.0f / static_cast<float>(std::max<std::uint32_t>(1, s->fade_frames));
        if (s->flush_request.load(std::memory_order_acquire)) {
            // A cut: fade out what is about to play and drop the rest.
            if (!s->priming.load(std::memory_order_acquire)) {
                done = s->take(out, std::min(frames, s->fade_frames), 1.0f, step);
            }
            s->discard();
            s->priming.store(true, std::memory_order_release);
            s->flush_request.store(false, std::memory_order_relaxed);
            s->flush_done.store(true, std::memory_order_release);
        } else if (s->fading_out.load(std::memory_order_acquire)) {
            if (s->fade_left > 0) {
                const float gain = static_cast<float>(s->fade_left) / static_cast<float>(std::max<std::uint32_t>(1, s->fade_frames));
                done = s->take(out, std::min(frames, s->fade_left), gain, step);
                s->fade_left -= std::min(s->fade_left, frames);
            }
        } else if (!s->priming.load(std::memory_order_acquire)) {
            done = s->take(out, frames, 1.0f, 0.0f);
            if (done < frames) {
                if (s->input_ended.load(std::memory_order_acquire)) {
                    if (ma_pcm_rb_available_read(&s->ring) == 0 && !s->finished.exchange(true)) {
                        QMetaObject::invokeMethod(s->owner, [owner = s->owner, id = s->id] { owner->finish(id); }, Qt::QueuedConnection);
                    }
                } else {
                    s->underruns.fetch_add(1, std::memory_order_relaxed);
                }
            }
        }
        std::fill(out + std::size_t { done } * s->channels, out + std::size_t { frames } * s->channels, 0.0f);
    }

    // The producer thread: opens the stream, starts the device and keeps the ring filled.
    void produce(const std::filesystem::path& file, StreamSettings initial, std::stop_token stop)
    {
        raise_priority();
        const auto report = [this](const QString& message) {
            QMetaObject::invokeMethod(owner, [owner = owner, id = id, message] { owner->fail(id, message); }, Qt::QueuedConnection);
        };
        auto opened = StretchStream::open(file, std::move(initial));
        if (!opened) {
            report(QString::fromStdString(opened.error()));
            return;
        }
        StretchStream& stream = *opened;
        channels = stream.channels();
        source_rate = stream.source_rate();
        const std::uint32_t rate = stream.sample_rate();
        fade_frames = std::max<std::uint32_t>(1, static_cast<std::uint32_t>(rate * fade_seconds));
        const auto prime = static_cast<ma_uint32>(rate * prime_seconds);
        if (start > 0) {
            if (auto moved = stream.seek(static_cast<std::uint64_t>(start * source_rate)); !moved) {
                report(QString::fromStdString(moved.error()));
                return;
            }
        }
        if (ma_pcm_rb_init(ma_format_f32, channels, static_cast<ma_uint32>(rate * buffer_seconds), nullptr, nullptr, &ring) != MA_SUCCESS) {
            report(QStringLiteral("Cannot prepare audio playback."));
            return;
        }
        ring_ready = true;
        ma_device_config config = ma_device_config_init(ma_device_type_playback);
        config.playback.format = ma_format_f32;
        config.playback.channels = channels;
        config.sampleRate = rate;
        config.dataCallback = &Session::render;
        config.pUserData = this;
        const ma_backend backends[] = { silent ? ma_backend_null : ma_backend_wasapi };
        if (ma_context_init(backends, 1, nullptr, &context) != MA_SUCCESS) {
            report(QStringLiteral("No audio output device is available."));
            return;
        }
        context_ready = true;
        if (ma_device_init(&context, &config, &device) != MA_SUCCESS) {
            report(QStringLiteral("No audio output device is available."));
            return;
        }
        device_ready = true;
        ready.store(true, std::memory_order_release);
        add_marker({ 0, stream.source_position(), stream.speed() });
        if (ma_device_start(&device) != MA_SUCCESS) {
            report(QStringLiteral("Cannot start audio playback."));
            return;
        }
        QMetaObject::invokeMethod(owner, [owner = owner, id = id] {
            if (owner->session_ && owner->session_->id == id) {
                owner->session_->clock->start();
                emit owner->started(owner->session_->path);
            }
        }, Qt::QueuedConnection);

        std::uint64_t written = 0;
        std::vector<float> block(chunk_frames * channels);
        while (!stop.stop_requested()) {
            if (requested.exchange(false, std::memory_order_acq_rel)) {
                std::optional<StreamSettings> changed;
                std::optional<double> target;
                {
                    const std::scoped_lock lock(request_mutex);
                    changed = std::exchange(next_settings, std::nullopt);
                    target = std::exchange(next_seek, std::nullopt);
                }
                const bool restarts = changed && stream.configure(std::move(*changed));
                if (restarts || target) {
                    const double frame = target ? *target * source_rate : heard_frame();
                    // Wait for the callback to fade out and empty the ring.
                    flush_done.store(false, std::memory_order_relaxed);
                    flush_request.store(true, std::memory_order_release);
                    const auto deadline = std::chrono::steady_clock::now() + flush_timeout;
                    while (!flush_done.load(std::memory_order_acquire) && !stop.stop_requested()) {
                        if (std::chrono::steady_clock::now() > deadline) {
                            report(QStringLiteral("The audio output device stopped responding."));
                            return;
                        }
                        std::this_thread::sleep_for(std::chrono::milliseconds(1));
                    }
                    if (auto moved = stream.seek(static_cast<std::uint64_t>(std::max(0.0, frame))); !moved) {
                        report(QString::fromStdString(moved.error()));
                        return;
                    }
                    written = consumed.load(std::memory_order_acquire);
                    input_ended.store(false, std::memory_order_release);
                    {
                        const std::scoped_lock lock(marker_mutex);
                        markers.clear();
                    }
                    add_marker({ written, stream.source_position(), stream.speed() });
                }
            }
            if (input_ended.load(std::memory_order_acquire)) {
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
                continue;
            }
            const ma_uint32 room = ma_pcm_rb_available_write(&ring);
            if (room < chunk_frames / 2) {
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
                continue;
            }
            const std::size_t wanted = std::min<std::size_t>(room, chunk_frames);
            add_marker({ written, stream.source_position(), stream.speed() });
            const auto produced = stream.produce(block.data(), wanted);
            if (!produced) {
                report(QString::fromStdString(produced.error()));
                return;
            }
            std::size_t offset = 0;
            while (offset < *produced) {
                ma_uint32 count = static_cast<ma_uint32>(*produced - offset);
                void* data = nullptr;
                if (ma_pcm_rb_acquire_write(&ring, &count, &data) != MA_SUCCESS || count == 0) {
                    break;
                }
                std::copy_n(block.data() + offset * channels, std::size_t { count } * channels, static_cast<float*>(data));
                ma_pcm_rb_commit_write(&ring, count);
                offset += count;
            }
            written += offset;
            if (*produced < wanted) {
                input_ended.store(true, std::memory_order_release);
                priming.store(false, std::memory_order_release);
            } else if (priming.load(std::memory_order_acquire) && ma_pcm_rb_available_read(&ring) >= prime) {
                priming.store(false, std::memory_order_release);
            }
        }
    }
};

Player::Player(QObject* parent, Output output)
    : QObject(parent)
    , output_(output)
{
    reaper_ = std::thread([this] {
        std::unique_lock lock(reaperMutex_);
        while (true) {
            reaperWake_.wait(lock, [this] { return reaperStop_ || !closing_.empty(); });
            if (closing_.empty()) {
                return;
            }
            std::unique_ptr<Session> session = std::move(closing_.front());
            closing_.pop_front();
            lock.unlock();
            // Let the fade-out started by retire() play before the device closes.
            if (session->fading_out.load(std::memory_order_acquire) && session->ready.load(std::memory_order_acquire)) {
                std::this_thread::sleep_for(std::chrono::milliseconds(40));
            }
            session.reset();
            lock.lock();
        }
    });
}

Player::~Player()
{
    if (session_) {
        session_->clock->stop();
        close(std::move(session_));
    }
    {
        const std::scoped_lock lock(reaperMutex_);
        reaperStop_ = true;
    }
    reaperWake_.notify_one();
    reaper_.join();
}

void Player::close(std::unique_ptr<Session> session)
{
    // The clock belongs to the GUI thread; the rest of the session closes on the reaper.
    delete std::exchange(session->clock, nullptr);
    session->producer.request_stop();
    {
        const std::scoped_lock lock(reaperMutex_);
        closing_.push_back(std::move(session));
    }
    reaperWake_.notify_one();
}

bool Player::playing() const noexcept
{
    return static_cast<bool>(session_);
}

QString Player::currentPath() const
{
    return session_ ? session_->path : QString();
}

StreamSettings Player::settings() const
{
    return session_ ? session_->settings : StreamSettings {};
}

double Player::position() const
{
    if (!session_) {
        return 0;
    }
    if (!session_->ready.load(std::memory_order_acquire)) {
        return session_->start;
    }
    return session_->heard_frame() / session_->source_rate;
}

void Player::retire()
{
    if (!session_) {
        return;
    }
    // Fade out instead of cutting the device off mid-wave, then close it.
    Session* raw = session_.get();
    raw->clock->stop();
    raw->fade_left = raw->fade_frames;
    raw->fading_out.store(true, std::memory_order_release);
    close(std::move(session_));
}

void Player::stop()
{
    if (session_) {
        retire();
        emit stopped();
    }
}

void Player::finish(std::uint64_t id)
{
    if (session_ && session_->id == id) {
        stop();
    }
}

void Player::fail(std::uint64_t id, const QString& message)
{
    if (session_ && session_->id == id) {
        session_->clock->stop();
        close(std::move(session_));
        emit failed(message);
    }
}

void Player::play(const QString& path, const StreamSettings& settings, double startSeconds)
{
    retire();
    auto session = std::make_unique<Session>();
    session->owner = this;
    session->id = nextId_++;
    session->silent = output_ == Output::silent;
    session->path = path;
    session->settings = settings;
    session->start = std::max(0.0, startSeconds);
    session->clock = new QTimer;
    session->clock->setInterval(50);
    Session* raw = session.get();
    connect(session->clock, &QTimer::timeout, this, [this, raw] {
        if (session_.get() != raw) {
            return;
        }
        emit positionChanged(position());
        const int underruns = raw->underruns.load(std::memory_order_relaxed);
        if (underruns != raw->reported_underruns) {
            raw->reported_underruns = underruns;
            emit underrunsChanged(underruns);
        }
    });
    const std::filesystem::path file(path.toStdWString());
    session->producer = std::jthread([raw, file, settings](std::stop_token stop) { raw->produce(file, settings, std::move(stop)); });
    session_ = std::move(session);
}

void Player::setSettings(const StreamSettings& settings)
{
    if (!session_) {
        return;
    }
    session_->settings = settings;
    {
        const std::scoped_lock lock(session_->request_mutex);
        session_->next_settings = settings;
    }
    session_->requested.store(true, std::memory_order_release);
}

void Player::seek(double seconds)
{
    if (!session_) {
        return;
    }
    {
        const std::scoped_lock lock(session_->request_mutex);
        session_->next_seek = std::max(0.0, seconds);
    }
    session_->requested.store(true, std::memory_order_release);
}

}
