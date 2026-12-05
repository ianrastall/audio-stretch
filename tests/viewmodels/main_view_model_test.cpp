#include <audiostretch/main_view_model.hpp>
#include <audiostretch/reference.hpp>
#include <audiostretch/transform.hpp>
#include <audiostretch/media.hpp>
#include <audiostretch/version.hpp>

#include <catch2/catch_session.hpp>
#include <catch2/catch_test_macros.hpp>

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QSettings>
#include <QTemporaryDir>

#include <cmath>
#include <functional>
#include <numbers>

using namespace audiostretch;

namespace {

// Runs the event loop until `done` holds or ten seconds pass.
bool waitFor(const std::function<bool()>& done)
{
    QElapsedTimer timer;
    timer.start();
    while (!done() && timer.elapsed() < 10000) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    }
    return done();
}

QString writeTone(const QTemporaryDir& folder, double seconds = 2)
{
    const QString path = folder.filePath(QStringLiteral("tone é.wav"));
    auto writer = AudioWriter::create(path.toStdWString(), Container::wav, Encoding::pcm16, 44100, 1);
    REQUIRE(writer);
    std::vector<float> samples(static_cast<std::size_t>(seconds * 44100));
    for (std::size_t i = 0; i < samples.size(); ++i) {
        samples[i] = static_cast<float>(0.3 * std::sin(2 * std::numbers::pi * 440 * static_cast<double>(i) / 44100));
    }
    REQUIRE(writer->write(samples.data(), samples.size()));
    REQUIRE(writer->finish());
    return path;
}

// A kick on every beat at a steady tempo over a quiet chord.
QString writeBeat(const QTemporaryDir& folder, double bpm, double seconds)
{
    const QString path = folder.filePath(QStringLiteral("beat.wav"));
    constexpr std::uint32_t rate = 44100;
    std::vector<float> samples(static_cast<std::size_t>(seconds * rate));
    for (std::size_t i = 0; i < samples.size(); ++i) {
        const double t = static_cast<double>(i) / rate;
        samples[i] = static_cast<float>(0.04 * (std::sin(2 * std::numbers::pi * 220 * t) + std::sin(2 * std::numbers::pi * 330 * t)));
    }
    for (double beat = 0.5; beat < seconds - 0.3; beat += 60 / bpm) {
        const auto start = static_cast<std::size_t>(beat * rate);
        for (std::size_t k = 0; k < rate / 4 && start + k < samples.size(); ++k) {
            const double t = static_cast<double>(k) / rate;
            samples[start + k] += static_cast<float>(0.6 * std::sin(2 * std::numbers::pi * 60 * t) * std::exp(-t * 30)
                + 0.2 * std::sin(2 * std::numbers::pi * 3000 * t) * std::exp(-t * 300));
        }
    }
    auto writer = AudioWriter::create(path.toStdWString(), Container::wav, Encoding::float32, rate, 1);
    REQUIRE(writer);
    REQUIRE(writer->write(samples.data(), samples.size()));
    REQUIRE(writer->finish());
    return path;
}

}

TEST_CASE("main view model reports version and status")
{
    const MainViewModel viewModel;
    CHECK(viewModel.version().toStdString() == audiostretch::version());
    CHECK(viewModel.status() == QStringLiteral("Ready"));
    CHECK_FALSE(viewModel.canExport());
}

TEST_CASE("fields keep typed text and report errors per field")
{
    MainViewModel viewModel;
    viewModel.setTimeValue(QStringLiteral("abc"));
    CHECK_FALSE(viewModel.timeError().isEmpty());
    CHECK(viewModel.timeValue() == QStringLiteral("abc"));
    viewModel.setTimeValue(QStringLiteral("5"));
    CHECK(viewModel.timeError().isEmpty());
    viewModel.setPitchMode(PitchMode::semitones);
    viewModel.setPitchValue(QStringLiteral("1,5"));
    CHECK_FALSE(viewModel.pitchError().isEmpty());
    viewModel.setTimeMode(TimeMode::duration);
    viewModel.setTimeValue(QStringLiteral("1:61"));
    CHECK_FALSE(viewModel.timeError().isEmpty());
    viewModel.setTimeValue(QStringLiteral("1:05.5"));
    CHECK(viewModel.timeError().isEmpty());
}

TEST_CASE("opening, planning, converting, job maps and rendering")
{
    QTemporaryDir folder;
    REQUIRE(folder.isValid());
    const QString source = writeTone(folder);

    MainViewModel viewModel;
    viewModel.openSource(source);
    CHECK(viewModel.sourceState() == MainViewModel::SourceState::checking);
    REQUIRE(waitFor([&] { return viewModel.sourceState() != MainViewModel::SourceState::checking; }));
    REQUIRE(viewModel.sourceState() == MainViewModel::SourceState::ready);
    CHECK(viewModel.sourceInfo()->frame_count == 88200);
    CHECK(viewModel.outputPath().endsWith(QStringLiteral("tone é_stretched.wav")));
    CHECK(viewModel.sourceSummary().contains(QStringLiteral("mono")));

    viewModel.setTimeMode(TimeMode::tempo_change);
    viewModel.setTimeValue(QStringLiteral("25"));
    REQUIRE(viewModel.plan());
    CHECK(std::fabs(viewModel.plan()->expected_duration - 1.6) < 1e-9);
    viewModel.setTimeMode(TimeMode::duration);
    CHECK(viewModel.timeValue() == QStringLiteral("0:01.600"));
    viewModel.setTimeMode(TimeMode::bpm);
    CHECK(viewModel.targetBpm() == QStringLiteral("150"));
    viewModel.setTimeMode(TimeMode::tempo_change);
    CHECK(viewModel.timeValue() == QStringLiteral("25"));

    viewModel.setContainer(Container::flac);
    CHECK(viewModel.encoding() == Encoding::pcm24);
    CHECK(viewModel.outputPath().endsWith(QStringLiteral(".flac")));
    viewModel.setEncoding(Encoding::float32);
    CHECK(viewModel.encoding() == Encoding::pcm24);
    CHECK(viewModel.commandPreview().contains(QStringLiteral("--tempo-change 25")));

    // Maps arrive only with render jobs; a pitch map forces the real-time engine.
    Maps maps = bind_maps(*viewModel.sourceInfo());
    maps.pitch_kind = MapKind::pitch;
    maps.pitch_points = { { 0, 0 }, { 44100, 12 } };
    viewModel.setMaps(maps);
    CHECK(viewModel.mapsSummary().contains(QStringLiteral("pitch map with 2 point(s)")));
    REQUIRE(viewModel.plan());
    CHECK(viewModel.plan()->realtime);
    const auto mapped = viewModel.previewSettings(false);
    REQUIRE(mapped);
    CHECK(mapped->segments.size() == 2);
    viewModel.clearMaps();
    CHECK_FALSE(viewModel.hasMaps());
    CHECK(viewModel.mapsSummary().isEmpty());

    REQUIRE(viewModel.canExport());
    viewModel.exportAudio(false);
    CHECK(viewModel.busy());
    REQUIRE(waitFor([&] { return !viewModel.busy(); }));
    INFO(viewModel.resultText().toStdString());
    REQUIRE(viewModel.jobState() == MainViewModel::JobState::completed);
    CHECK(viewModel.hasReceipt());
    CHECK(QFile::exists(viewModel.outputPath()));
    CHECK(viewModel.log().contains(QStringLiteral("Completed")));

    bool saved = false;
    QString message;
    QObject::connect(&viewModel, &MainViewModel::artifactFinished, [&](const QString& text, bool failed) {
        saved = !failed;
        message = text;
    });
    viewModel.saveReceipt(viewModel.outputPath());
    REQUIRE(waitFor([&] { return !message.isEmpty(); }));
    CHECK_FALSE(saved);
    message.clear();
    const QString job = folder.filePath(QStringLiteral("job.json"));
    viewModel.exportJob(job);
    REQUIRE(waitFor([&] { return !message.isEmpty(); }));
    CHECK(saved);

    MainViewModel reopened;
    reopened.openJob(job);
    REQUIRE(waitFor([&] { return reopened.sourceState() == MainViewModel::SourceState::ready; }));
    CHECK(reopened.timeValue() == QStringLiteral("25"));
    CHECK(reopened.container() == Container::flac);
    CHECK(reopened.plan());
}

TEST_CASE("the beat is found and the tempo evened out")
{
    QTemporaryDir folder;
    REQUIRE(folder.isValid());
    const QString source = writeBeat(folder, 120, 20);

    MainViewModel viewModel;
    viewModel.setOutputPath(folder.filePath(QStringLiteral("steady.wav")));
    viewModel.setTimeMode(TimeMode::tempo_change);
    viewModel.setTimeValue(QStringLiteral("10"));
    viewModel.openSource(source);
    REQUIRE(waitFor([&] { return viewModel.tempoState() == MainViewModel::TempoState::detecting; }));
    CHECK(viewModel.tempoSummary() == QStringLiteral("Finding the beat…"));
    CHECK_FALSE(viewModel.steadyTempoAvailable());
    REQUIRE(waitFor([&] { return viewModel.tempoState() == MainViewModel::TempoState::ready; }));
    REQUIRE(viewModel.tempo()->reliable);
    CHECK(viewModel.tempoSummary().startsWith(QStringLiteral("120")));
    CHECK(viewModel.sourceBpm() == QStringLiteral("120"));
    CHECK(viewModel.steadyTempoAvailable());

    // Off: one constant ratio. On: a time map that keeps the speed and the duration.
    REQUIRE(viewModel.plan());
    CHECK(viewModel.plan()->time_map.empty());
    const double duration = viewModel.plan()->expected_duration;
    viewModel.setSteadyTempo(true);
    REQUIRE(viewModel.plan());
    CHECK(viewModel.plan()->time_map.size() > 10);
    CHECK(std::fabs(viewModel.plan()->expected_duration - duration) < 1e-6);
    CHECK(viewModel.request()->transform.steady_tempo);
    CHECK_FALSE(viewModel.hasMaps());
    const auto preview = viewModel.previewSettings(false);
    REQUIRE(preview);
    CHECK(preview->segments.size() > 10);
    CHECK(viewModel.previewSettings(true)->original);

    // The real-time engine cannot follow a time map, so evening out renders offline and says so.
    viewModel.setRealtime(true);
    CHECK(viewModel.steadyTempoAvailable());
    REQUIRE(viewModel.plan());
    CHECK_FALSE(viewModel.plan()->realtime);
    CHECK(viewModel.plan()->time_map.size() > 10);
    CHECK(viewModel.planWarnings().join(QLatin1Char(' ')).contains(QStringLiteral("offline engine")));
    viewModel.setRealtime(false);
    CHECK(viewModel.planWarnings().join(QLatin1Char(' ')).indexOf(QStringLiteral("offline engine")) < 0);

    // A job remembers the choice; reopening finds the beat again and rebuilds the map.
    bool done = false;
    QObject::connect(&viewModel, &MainViewModel::artifactFinished, [&] { done = true; });
    const QString job = folder.filePath(QStringLiteral("steady.job.json"));
    viewModel.exportJob(job);
    REQUIRE(waitFor([&] { return done; }));
    MainViewModel reopened;
    reopened.openJob(job);
    REQUIRE(waitFor([&] { return reopened.tempoState() == MainViewModel::TempoState::ready; }));
    CHECK(reopened.steadyTempo());
    CHECK_FALSE(reopened.hasMaps());
    REQUIRE(reopened.plan());
    CHECK(reopened.plan()->time_map == viewModel.plan()->time_map);
}

TEST_CASE("Jupiter preferences are imported once")
{
    QTemporaryDir folder;
    const QString path = folder.filePath(QStringLiteral("settings.json"));
    QFile file(path);
    REQUIRE(file.open(QIODevice::WriteOnly));
    file.write(R"({"TempoChange":7,"LastTransformJson":"{ \"timeValue\": 7, \"sourceBpm\": 120, \"targetBpm\": 120, \"realtime\": true, \"pitchHq\": true, \"debug\": 2 }","Format":"wav","Encoding":"16","CentreFocus":true,"LastFolder":"D:\\music"})");
    file.close();

    QSettings().clear();
    MainViewModel viewModel;
    REQUIRE(viewModel.importJupiterSettings(path));
    CHECK(viewModel.timeValue() == QStringLiteral("7"));
    CHECK(viewModel.encoding() == Encoding::pcm16);
    CHECK(viewModel.centreFocus());
    CHECK(viewModel.realtime());
    CHECK(viewModel.pitchHq());
    CHECK(viewModel.debugLevel() == 2);
    CHECK(viewModel.lastFolder() == QStringLiteral("D:\\music"));
    CHECK_FALSE(viewModel.importJupiterSettings(path));

    MainViewModel restored;
    restored.loadSettings();
    CHECK(restored.timeValue() == QStringLiteral("7"));
    CHECK(restored.centreFocus());
    QSettings().clear();
}

TEST_CASE("the reference manual reads as text")
{
    const QByteArray xml = R"(<help:manual xmlns:help="urn:x"><help:navigation><help:entry label="skip me"/></help:navigation>
        <help:topic><help:title>Quick start</help:title><help:category name="Basic"><help:option long="--time" short="-t" argument="RATIO">
        <help:summary>Stretch to RATIO.</help:summary></help:option></help:category></help:topic></help:manual>)";
    const QString text = formatReference(xml);
    CHECK(text.contains(QStringLiteral("Quick start")));
    CHECK(text.contains(QStringLiteral("--time, -t RATIO")));
    CHECK(text.contains(QStringLiteral("  Stretch to RATIO.")));
    CHECK_FALSE(text.contains(QStringLiteral("skip me")));
}

int main(int argc, char* argv[])
{
    QCoreApplication app(argc, argv);
    QCoreApplication::setOrganizationName(QStringLiteral("TitaniaTests"));
    QCoreApplication::setApplicationName(QStringLiteral("AudioStretchViewModelTests"));
    return Catch::Session().run(argc, argv);
}
