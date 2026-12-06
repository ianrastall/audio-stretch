#include <audiostretch/job.hpp>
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

QString writeTone(const QTemporaryDir& folder, double seconds = 2, const QString& name = QStringLiteral("tone é.wav"))
{
    const QString path = folder.filePath(name);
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

// Adds a LIST/INFO chunk with the title tag (INAM) to the end of a WAV file.
void tagTitle(const QString& path, const QByteArray& title)
{
    QFile file(path);
    REQUIRE(file.open(QIODevice::ReadWrite));
    QByteArray wav = file.readAll();
    REQUIRE(wav.startsWith("RIFF"));
    const auto le32 = [](quint32 value) {
        QByteArray bytes(4, '\0');
        for (int i = 0; i < 4; ++i) {
            bytes[i] = static_cast<char>(value >> (8 * i) & 0xFF);
        }
        return bytes;
    };
    QByteArray name = title + '\0';
    if (name.size() % 2 != 0) {
        name += '\0';
    }
    const QByteArray info = "INFO" + QByteArray("INAM") + le32(static_cast<quint32>(title.size() + 1)) + name;
    wav += "LIST" + le32(static_cast<quint32>(info.size())) + info;
    wav.replace(4, 4, le32(static_cast<quint32>(wav.size() - 8)));
    REQUIRE(file.seek(0));
    REQUIRE(file.write(wav) == wav.size());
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

TEST_CASE("opening, planning, converting, presets and rendering")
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
    // Without a title tag the name comes from the file name; a new view model starts at +5 %.
    CHECK(viewModel.outputPath() == QDir::toNativeSeparators(folder.filePath(QStringLiteral("tone-e-5.wav"))));
    CHECK(viewModel.sourceSummary().contains(QStringLiteral("mono")));
    // A 0.3 sine at 440 Hz in one channel: -14.16 LUFS, peak -10.5 dBFS.
    CHECK(std::fabs(viewModel.sourceInfo()->loudness + 14.16) < 0.05);
    CHECK(viewModel.sourceSummary().contains(QStringLiteral("LUFS, peak -10.5 dBFS")));

    viewModel.setTimeMode(TimeMode::tempo_change);
    viewModel.setTimeValue(QStringLiteral("25"));
    REQUIRE(viewModel.plan());
    CHECK(std::fabs(viewModel.plan()->expected_duration - 1.6) < 1e-9);
    CHECK(viewModel.outputPath().endsWith(QStringLiteral("tone-e-25.wav")));
    viewModel.setTimeMode(TimeMode::duration);
    CHECK(viewModel.timeValue() == QStringLiteral("0:01.600"));
    viewModel.setTimeMode(TimeMode::bpm);
    CHECK(viewModel.targetBpm() == QStringLiteral("150"));
    viewModel.setTimeMode(TimeMode::tempo_change);
    CHECK(viewModel.timeValue() == QStringLiteral("25"));

    viewModel.setContainer(Container::flac);
    CHECK(viewModel.encoding() == Encoding::pcm24);
    CHECK(viewModel.outputPath().endsWith(QStringLiteral("tone-e-25.flac")));
    viewModel.setEncoding(Encoding::float32);
    CHECK(viewModel.encoding() == Encoding::pcm24);
    CHECK(viewModel.commandPreview().contains(QStringLiteral("--tempo-change 25")));

    // Normalization brings the source down to -16 LUFS before stretching.
    viewModel.setNormalize(true);
    REQUIRE(viewModel.plan());
    CHECK(std::fabs(viewModel.plan()->input_gain_db - (-16 - viewModel.sourceInfo()->loudness)) < 1e-9);
    CHECK(viewModel.planSummary().contains(QStringLiteral("Source -14.1 LUFS, gain -1.9 dB")));
    CHECK(viewModel.commandPreview().contains(QStringLiteral("--normalize")));

    // A preset fixes the sample format and rate, and the two exclude each other.
    using Preset = MainViewModel::OutputPreset;
    viewModel.setOutputPreset(Preset::cd);
    CHECK(viewModel.request()->encoding == Encoding::pcm16);
    CHECK(viewModel.request()->output_rate == 44100);
    CHECK(viewModel.encoding() == Encoding::pcm24);
    viewModel.setOutputPreset(Preset::hires);
    CHECK(viewModel.request()->encoding == Encoding::pcm24);
    CHECK(viewModel.request()->output_rate == 96000);
    CHECK(viewModel.planSummary().contains(QStringLiteral("Output 96 kHz")));
    CHECK(viewModel.commandPreview().contains(QStringLiteral("--rate 96000")));

    REQUIRE(viewModel.canExport());
    viewModel.exportAudio(false);
    CHECK(viewModel.busy());
    REQUIRE(waitFor([&] { return !viewModel.busy(); }));
    INFO(viewModel.resultText().toStdString());
    REQUIRE(viewModel.jobState() == MainViewModel::JobState::completed);
    CHECK(viewModel.hasReceipt());
    CHECK(QFile::exists(viewModel.outputPath()));
    CHECK(viewModel.log().contains(QStringLiteral("Completed")));
    const auto rendered = probe(viewModel.outputPath().toStdWString());
    REQUIRE(rendered);
    CHECK(rendered->sample_rate == 96000);
    CHECK(rendered->bit_depth == 24);
    CHECK(std::fabs(rendered->duration - 1.6) < 0.01);
    // At -16 LUFS the output is close to that level.
    CHECK(std::fabs(rendered->loudness + 16) < 0.5);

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
    CHECK(reopened.outputPreset() == Preset::hires);
    CHECK(reopened.normalize());
    CHECK(reopened.plan());
}

TEST_CASE("output names are the title in lowercase words and the tempo change")
{
    CHECK(outputStem(QStringLiteral("The Unforgettable Fire"), {}, 7) == QStringLiteral("unforgettable-fire-7"));
    CHECK(outputStem(QStringLiteral("A Sort of Homecoming"), {}, 7.000000000006) == QStringLiteral("sort-of-homecoming-7"));
    CHECK(outputStem(QStringLiteral("Don’t Stop Me Now"), {}, -5) == QStringLiteral("dont-stop-me-now--5"));
    CHECK(outputStem(QStringLiteral("  Café del Mar (Energy 52 Remix) "), {}, 2.5) == QStringLiteral("cafe-del-mar-energy-52-remix-2.5"));
    CHECK(outputStem(QStringLiteral("AC/DC — Back in Black"), {}, 12.346) == QStringLiteral("ac-dc-back-in-black-12.35"));
    CHECK(outputStem(QStringLiteral("The"), {}, 0) == QStringLiteral("the-0"));
    CHECK(outputStem(QStringLiteral("東京事変"), {}, 5) == QStringLiteral("東京事変-5"));
    CHECK(outputStem(QStringLiteral("봄날"), {}, 5) == QStringLiteral("봄날-5"));
    // Without a title: the file name, less a track number.
    CHECK(outputStem({}, QStringLiteral("D:/all/05 - Smells Like Teen Spirit.flac"), 5) == QStringLiteral("smells-like-teen-spirit-5"));
    CHECK(outputStem({}, QStringLiteral("D:/all/1-07. Bad.flac"), 5) == QStringLiteral("bad-5"));
    CHECK(outputStem({}, QStringLiteral("D:/all/1979.flac"), 5) == QStringLiteral("1979-5"));
    CHECK(outputStem({}, QStringLiteral("D:/all/2 Become 1.flac"), 5) == QStringLiteral("2-become-1-5"));
    CHECK(outputStem({}, QStringLiteral("D:/all/!!!.wav"), 5) == QStringLiteral("audio-5"));
    const QString longest = outputStem(QString(40, QLatin1Char('x')) + QStringLiteral(" ") + QString(40, QLatin1Char('y')), {}, 5);
    CHECK(longest == QString(40, QLatin1Char('x')) + QStringLiteral("-5"));
}

TEST_CASE("the output name follows the title and the tempo until one is entered")
{
    QTemporaryDir folder;
    REQUIRE(folder.isValid());
    const QString source = writeTone(folder, 2, QStringLiteral("05 - track.wav"));
    tagTitle(source, "The Unforgettable Fire");
    const auto at = [&](const QString& name) { return QDir::toNativeSeparators(folder.filePath(name)); };

    MainViewModel viewModel;
    viewModel.openSource(source);
    CHECK(viewModel.outputPath().isEmpty());
    REQUIRE(waitFor([&] { return viewModel.sourceState() == MainViewModel::SourceState::ready; }));
    CHECK(viewModel.sourceInfo()->title == "The Unforgettable Fire");
    viewModel.setTimeValue(QStringLiteral("7"));
    CHECK(viewModel.outputPath() == at(QStringLiteral("unforgettable-fire-7.wav")));
    viewModel.setTimeValue(QStringLiteral("-12.5"));
    CHECK(viewModel.outputPath() == at(QStringLiteral("unforgettable-fire--12.5.wav")));
    // Every way of setting the time gives the tempo change.
    viewModel.setTimeMode(TimeMode::tempo_multiplier);
    CHECK(viewModel.timeValue() == QStringLiteral("0.875"));
    CHECK(viewModel.outputPath() == at(QStringLiteral("unforgettable-fire--12.5.wav")));
    viewModel.setTimeValue(QStringLiteral("1.1"));
    CHECK(viewModel.outputPath() == at(QStringLiteral("unforgettable-fire-10.wav")));
    viewModel.setTimeMode(TimeMode::tempo_change);
    // An invalid value keeps the last name.
    viewModel.setTimeValue(QStringLiteral("x"));
    CHECK(viewModel.outputPath() == at(QStringLiteral("unforgettable-fire-10.wav")));

    // The same name in another folder keeps following the tempo there.
    QDir(folder.path()).mkdir(QStringLiteral("out"));
    viewModel.setOutputPath(at(QStringLiteral("out/unforgettable-fire-10.wav")));
    CHECK(viewModel.outputSuggested());
    viewModel.setTimeValue(QStringLiteral("7"));
    CHECK(viewModel.outputPath() == at(QStringLiteral("out/unforgettable-fire-7.wav")));
    viewModel.setContainer(Container::flac);
    CHECK(viewModel.outputPath() == at(QStringLiteral("out/unforgettable-fire-7.flac")));
    viewModel.setContainer(Container::wav);

    // A name of one's own is kept, including while it is being typed.
    viewModel.setOutputPath(QString());
    CHECK(viewModel.outputPath().isEmpty());
    viewModel.setOutputPath(at(QStringLiteral("my mix.wav")));
    CHECK_FALSE(viewModel.outputSuggested());
    viewModel.setTimeValue(QStringLiteral("3"));
    CHECK(viewModel.outputPath() == at(QStringLiteral("my mix.wav")));

    // Choosing a source again starts over in its folder.
    viewModel.openSource(source);
    REQUIRE(waitFor([&] { return viewModel.sourceState() == MainViewModel::SourceState::ready; }));
    CHECK(viewModel.outputPath() == at(QStringLiteral("unforgettable-fire-3.wav")));
}

TEST_CASE("render jobs with maps are refused")
{
    QTemporaryDir folder;
    REQUIRE(folder.isValid());
    const QString source = writeTone(folder);
    const auto info = probe(source.toStdWString());
    REQUIRE(info);
    RenderRequest request;
    request.input = source.toStdWString();
    request.output = folder.filePath(QStringLiteral("out.wav")).toStdWString();
    request.maps = bind_maps(*info);
    request.maps.pitch_kind = MapKind::pitch;
    request.maps.pitch_points = { { 0, 0 }, { 44100, 12 } };
    const QString job = folder.filePath(QStringLiteral("mapped.json"));
    QFile file(job);
    REQUIRE(file.open(QIODevice::WriteOnly));
    file.write(QByteArray::fromStdString(job_json(request)));
    file.close();

    MainViewModel viewModel;
    QString message;
    bool failed = false;
    QObject::connect(&viewModel, &MainViewModel::artifactFinished, [&](const QString& text, bool error) {
        message = text;
        failed = error;
    });
    viewModel.openJob(job);
    REQUIRE(waitFor([&] { return !message.isEmpty(); }));
    CHECK(failed);
    CHECK(message.contains(QStringLiteral("maps")));
    CHECK(viewModel.sourceState() == MainViewModel::SourceState::empty);
}

TEST_CASE("the log grows by appended text")
{
    MainViewModel viewModel;
    QStringList appended;
    QObject::connect(&viewModel, &MainViewModel::logAppended, [&](const QString& text) { appended << text; });
    QTemporaryDir folder;
    REQUIRE(folder.isValid());
    viewModel.openSource(writeTone(folder, 0.5));
    REQUIRE(waitFor([&] { return viewModel.sourceState() == MainViewModel::SourceState::ready; }));
    viewModel.setDebugLevel(1);
    REQUIRE(viewModel.canExport());
    viewModel.exportAudio(false);
    REQUIRE(waitFor([&] { return !viewModel.busy(); }));
    REQUIRE_FALSE(appended.isEmpty());
    CHECK(appended.join(QString()) == viewModel.log());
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
    // Diagnostics are not carried over; normalization starts on.
    CHECK(restored.debugLevel() == 0);
    CHECK(restored.normalize());
    QSettings().clear();
    MainViewModel fresh;
    fresh.loadSettings();
    CHECK(fresh.normalize());
    CHECK(fresh.clamp());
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
