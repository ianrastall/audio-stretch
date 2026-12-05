#include <audiostretch/main_view_model.hpp>
#include <audiostretch/maps_view_model.hpp>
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

TEST_CASE("opening, planning, converting, mapping and rendering")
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

    MapsViewModel maps(viewModel);
    maps.reset();
    maps.setKind(MapKind::pitch);
    CHECK(maps.importText(QStringLiteral("0 0\n1 12\n")).isEmpty());
    CHECK(maps.rowCount() == 2);
    maps.setSeconds(false);
    CHECK(maps.data(maps.index(1, 0), Qt::DisplayRole).toString() == QStringLiteral("44100"));
    CHECK_FALSE(maps.importText(QStringLiteral("0 0\n0 1\n")).isEmpty());
    CHECK(maps.rowCount() == 2);
    REQUIRE(maps.apply());
    CHECK(viewModel.maps().pitch_points.size() == 2);
    REQUIRE(viewModel.plan());
    CHECK(viewModel.plan()->realtime);
    maps.setKind(MapKind::time);
    maps.addRow();
    CHECK(maps.setData(maps.index(0, 0), QStringLiteral("0.5"), Qt::EditRole));
    CHECK(maps.data(maps.index(0, 0), Qt::EditRole).toString() == QStringLiteral("0.5"));
    CHECK_FALSE(maps.validate());
    CHECK(maps.statusIsError());
    viewModel.clearMaps();
    CHECK_FALSE(viewModel.hasMaps());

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
