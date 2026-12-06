// The player on miniaudio's null device, which consumes audio at real-time pace without sound.

#include <audiostretch/media.hpp>
#include <audiostretch/player.hpp>

#include <catch2/catch_test_macros.hpp>

#include <QCoreApplication>
#include <QElapsedTimer>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <format>
#include <functional>
#include <numbers>
#include <random>
#include <thread>

using namespace audiostretch;

namespace {

constexpr std::uint32_t rate = 44100;

QCoreApplication& application()
{
    static int argc = 1;
    static char name[] = "services_tests";
    static char* argv[] = { name, nullptr };
    static QCoreApplication app(argc, argv);
    return app;
}

class Folder {
public:
    Folder()
    {
        std::random_device random;
        path_ = std::filesystem::temp_directory_path() / std::format("audiostretch-player-{:08x}", random());
        std::filesystem::create_directories(path_);
    }
    ~Folder()
    {
        std::error_code ignored;
        std::filesystem::remove_all(path_, ignored);
    }
    const std::filesystem::path& path() const { return path_; }

private:
    std::filesystem::path path_;
};

std::filesystem::path write_tone(const std::filesystem::path& path, double seconds, double amplitude = 0.3)
{
    std::vector<float> samples(static_cast<std::size_t>(seconds * rate) * 2);
    for (std::size_t i = 0; i < samples.size() / 2; ++i) {
        const auto value = static_cast<float>(amplitude * std::sin(2 * std::numbers::pi * 440 * static_cast<double>(i) / rate));
        samples[2 * i] = value;
        samples[2 * i + 1] = value;
    }
    auto writer = AudioWriter::create(path, Container::wav, Encoding::float32, rate, 2);
    REQUIRE(writer);
    REQUIRE(writer->write(samples.data(), samples.size() / 2));
    REQUIRE(writer->finish());
    return path;
}

// Runs the event loop until `done` holds or `seconds` pass; returns whether it held.
bool wait_for(const std::function<bool()>& done, double seconds)
{
    QElapsedTimer timer;
    timer.start();
    while (!done()) {
        if (timer.elapsed() > static_cast<qint64>(seconds * 1000)) {
            return false;
        }
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return true;
}

void run_for(double seconds)
{
    wait_for([] { return false; }, seconds);
}

struct Recorder {
    bool started = false;
    bool stopped = false;
    QString failure;
    int underruns = 0;

    explicit Recorder(Player& player)
    {
        QObject::connect(&player, &Player::started, [this] { started = true; });
        QObject::connect(&player, &Player::stopped, [this] { stopped = true; });
        QObject::connect(&player, &Player::failed, [this](const QString& message) { failure = message; });
        QObject::connect(&player, &Player::underrunsChanged, [this](int count) { underruns = count; });
    }
};

}

TEST_CASE("the player plays a file to the end")
{
    application();
    const Folder folder;
    const auto file = write_tone(folder.path() / "tone.wav", 1.5);
    Player player(nullptr, Player::Output::silent);
    const Recorder recorder(player);
    player.play(QString::fromStdWString(file.wstring()));
    REQUIRE(wait_for([&] { return recorder.started || !recorder.failure.isEmpty(); }, 5));
    REQUIRE(recorder.failure.isEmpty());
    run_for(0.5);
    // The heard position follows the clock.
    CHECK(std::abs(player.position() - 0.5) < 0.15);
    REQUIRE(wait_for([&] { return recorder.stopped; }, 5));
    CHECK_FALSE(player.playing());
    CHECK(recorder.underruns == 0);
}

TEST_CASE("the preview seeks, switches to the original and changes speed while playing")
{
    application();
    const Folder folder;
    const auto file = write_tone(folder.path() / "tone.wav", 8);
    Player player(nullptr, Player::Output::silent);
    const Recorder recorder(player);

    StreamSettings slower;
    slower.segments = { { 0, 2.0, 1.0 } };
    player.play(QString::fromStdWString(file.wstring()), slower, 2.0);
    REQUIRE(wait_for([&] { return recorder.started || !recorder.failure.isEmpty(); }, 5));
    REQUIRE(recorder.failure.isEmpty());
    run_for(0.6);
    // At half speed, 0.6 seconds of listening covers 0.3 seconds of the source.
    CHECK(std::abs(player.position() - 2.3) < 0.1);

    // The switch to the original continues from what was being heard, not from what was buffered.
    const double before = player.position();
    StreamSettings original = slower;
    original.original = true;
    player.setSettings(original);
    run_for(0.1);
    const double after = player.position();
    CHECK(after >= before);
    CHECK(after - before < 0.2);
    run_for(0.5);
    CHECK(std::abs(player.position() - after - 0.5) < 0.12);

    player.seek(6.0);
    run_for(0.3);
    CHECK(std::abs(player.position() - 6.3) < 0.12);

    // Back to stretching, then a live change to double speed.
    StreamSettings faster;
    faster.segments = { { 0, 0.5, 1.0 } };
    player.setSettings(slower);
    run_for(0.2);
    player.setSettings(faster);
    run_for(0.3);  // the buffer of the old speed plays out
    const double from = player.position();
    run_for(0.4);
    CHECK(std::abs(player.position() - from - 0.8) < 0.12);
#ifdef NDEBUG
    // Unoptimized Rubber Band and FFmpeg stretch at double speed barely faster than real time, so
    // dropouts are only ruled out in optimized builds, where the preview runs about ten times faster.
    CHECK(recorder.underruns == 0);
#endif
    CHECK(recorder.failure.isEmpty());

    player.stop();
    CHECK(recorder.stopped);
    CHECK_FALSE(player.playing());
    run_for(0.1);
}

TEST_CASE("play, seek and stop never wait for the stream on the calling thread")
{
    application();
    Folder folder;
    const auto file = write_tone(folder.path() / "tone.wav", 30);
    Player player(nullptr, Player::Output::silent);
    StreamSettings stretched;
    stretched.segments = { StreamSegment { 0, 1.25, 1.0 } };
    stretched.preserve_formants = true;
    stretched.pitch_hq = true;

    // Each call returns at once; closing a session, which joins its producer, happens elsewhere.
    double slowest = 0;
    const auto timed = [&](const std::function<void()>& call) {
        const auto start = std::chrono::steady_clock::now();
        call();
        slowest = std::max(slowest, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
    };
    for (int round = 0; round < 20; ++round) {
        timed([&] { player.play(QString::fromStdWString(file.wstring()), stretched, round % 7); });
        for (int seek = 0; seek < 5; ++seek) {
            timed([&] { player.seek(seek * 3.0); });
            QCoreApplication::processEvents();
        }
        stretched.short_window = !stretched.short_window;
        timed([&] { player.setSettings(stretched); });
        run_for(0.01);
        timed([&] { player.stop(); });
    }
    CHECK(slowest < 20);
    CHECK_FALSE(player.playing());
}

TEST_CASE("the player reports a file it cannot open")
{
    application();
    Player player(nullptr, Player::Output::silent);
    const Recorder recorder(player);
    player.play(QStringLiteral("C:/no/such/file.wav"));
    REQUIRE(wait_for([&] { return !recorder.failure.isEmpty(); }, 5));
    CHECK_FALSE(player.playing());
    CHECK_FALSE(recorder.started);
}

// Opt in with "[.device]": plays a quiet, stretched tone through the default WASAPI output.
TEST_CASE("the preview plays on the output device", "[.device]")
{
    application();
    const Folder folder;
    const auto file = write_tone(folder.path() / "quiet.wav", 1.0, 0.02);
    Player player;
    const Recorder recorder(player);
    StreamSettings slower;
    slower.segments = { { 0, 1.5, 1.0 } };
    player.play(QString::fromStdWString(file.wstring()), slower);
    REQUIRE(wait_for([&] { return recorder.started || !recorder.failure.isEmpty(); }, 5));
    REQUIRE(recorder.failure.toStdString().empty());
    run_for(0.5);
    CHECK(std::abs(player.position() - 0.5 / 1.5) < 0.1);
    REQUIRE(wait_for([&] { return recorder.stopped; }, 5));
    CHECK(recorder.underruns == 0);
    CHECK(recorder.failure.isEmpty());
}