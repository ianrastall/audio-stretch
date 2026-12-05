#include <audiostretch/main_view_model.hpp>

#include <audiostretch/job.hpp>
#include <audiostretch/media.hpp>
#include <audiostretch/player.hpp>
#include <audiostretch/render.hpp>
#include <audiostretch/stream.hpp>
#include <audiostretch/tempo.hpp>
#include <audiostretch/transform.hpp>
#include <audiostretch/version.hpp>

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocale>
#include <QSaveFile>
#include <QSettings>

#include <cmath>
#include <format>

namespace audiostretch {

namespace {

constexpr qsizetype log_limit = 65536;

std::filesystem::path toPath(const QString& text)
{
    return std::filesystem::path(text.toStdWString());
}

QString fromPath(const std::filesystem::path& path)
{
    return QString::fromStdWString(path.wstring());
}

QString fromUtf8(std::string_view text)
{
    return QString::fromUtf8(text.data(), static_cast<qsizetype>(text.size()));
}

// Up to `decimals` places, without trailing zeros, in the C locale.
QString displayNumber(double value, int decimals = 6)
{
    if (!std::isfinite(value)) {
        return {};
    }
    std::string text = std::format("{:.{}f}", value, decimals);
    if (text.find('.') != std::string::npos) {
        while (text.back() == '0') {
            text.pop_back();
        }
        if (text.back() == '.') {
            text.pop_back();
        }
    }
    if (text == "-0") {
        text = "0";
    }
    return QString::fromStdString(text);
}

QString formatDuration(double seconds)
{
    if (!std::isfinite(seconds) || seconds < 0) {
        return {};
    }
    const auto millis = static_cast<long long>(std::llround(seconds * 1000));
    const long long hours = millis / 3'600'000;
    const long long minutes = millis / 60'000 % 60;
    const double rest = static_cast<double>(millis % 60'000) / 1000.0;
    if (hours > 0) {
        return QString::fromStdString(std::format("{}:{:02}:{:06.3f}", hours, minutes, rest));
    }
    return QString::fromStdString(std::format("{}:{:06.3f}", minutes, rest));
}

// Seconds, or m:ss.fff, or h:mm:ss.fff.
std::optional<double> parseDuration(const QString& text)
{
    const QStringList parts = text.trimmed().split(QLatin1Char(':'));
    if (parts.isEmpty() || parts.size() > 3) {
        return std::nullopt;
    }
    double total = 0;
    for (qsizetype i = 0; i < parts.size(); ++i) {
        const auto value = parse_number(parts[i].trimmed().toStdString());
        if (!value || *value < 0 || (i > 0 && *value >= 60)) {
            return std::nullopt;
        }
        total = total * 60 + *value;
    }
    return total;
}

QString codecText(const AudioInfo& info)
{
    QString codec = fromUtf8(info.codec);
    if (info.bit_depth > 0) {
        codec += QStringLiteral(" %1-bit").arg(info.bit_depth);
    }
    return codec;
}

QString channelText(std::uint32_t channels)
{
    switch (channels) {
    case 1:
        return QStringLiteral("mono");
    case 2:
        return QStringLiteral("stereo");
    default:
        return QStringLiteral("%1 channels").arg(channels);
    }
}

std::optional<TimeMode> timeModeFrom(const QJsonValue& value)
{
    if (value.isDouble()) {
        const int mode = value.toInt();
        return mode >= 0 && mode <= 4 ? std::optional(static_cast<TimeMode>(mode)) : std::nullopt;
    }
    static const std::pair<const char*, TimeMode> names[] = { { "TEMPO_CHANGE", TimeMode::tempo_change },
        { "TEMPO_MULTIPLIER", TimeMode::tempo_multiplier }, { "BPM", TimeMode::bpm }, { "TIME_RATIO", TimeMode::time_ratio },
        { "DURATION", TimeMode::duration } };
    for (const auto& [name, mode] : names) {
        if (value.toString() == QLatin1String(name)) {
            return mode;
        }
    }
    return std::nullopt;
}

std::optional<PitchMode> pitchModeFrom(const QJsonValue& value)
{
    if (value.isDouble()) {
        const int mode = value.toInt();
        return mode >= 0 && mode <= 3 ? std::optional(static_cast<PitchMode>(mode)) : std::nullopt;
    }
    static const std::pair<const char*, PitchMode> names[] = { { "UNCHANGED", PitchMode::unchanged }, { "SEMITONES", PitchMode::semitones },
        { "CENTS", PitchMode::cents }, { "FREQUENCY", PitchMode::frequency } };
    for (const auto& [name, mode] : names) {
        if (value.toString() == QLatin1String(name)) {
            return mode;
        }
    }
    return std::nullopt;
}

QString cliPath()
{
    return QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("audio-stretch-cli.exe"));
}

}

MainViewModel::MainViewModel(QObject* parent)
    : QObject(parent)
    , status_(QStringLiteral("Ready"))
    , player_(new Player(this))
{
    connect(player_, &Player::positionChanged, this, [this](double seconds) {
        playbackPosition_ = seconds;
        updatePlaybackText();
    });
    connect(player_, &Player::underrunsChanged, this, [this](int count) {
        underruns_ = count;
        updatePlaybackText();
    });
    connect(player_, &Player::stopped, this, [this] {
        if (!stopping_) {
            // Reached the end: the next playback starts from the beginning.
            playbackPosition_ = 0;
        }
        stopping_ = false;
        playing_ = Playing::none;
        updatePlaybackText();
    });
    connect(player_, &Player::failed, this, [this](const QString& message) {
        playing_ = Playing::none;
        playbackText_ = QStringLiteral("Playback failed: %1").arg(message);
        emit playbackChanged();
    });
}

MainViewModel::~MainViewModel()
{
    tempoWorker_.request_stop();
    source_.request_stop();
    render_.request_stop();
    io_.request_stop();
}

QString MainViewModel::applicationVersion()
{
    return fromUtf8(audiostretch::version());
}

QString MainViewModel::version() const
{
    return applicationVersion();
}

QString MainViewModel::status() const
{
    return status_;
}

void MainViewModel::setStatus(const QString& status)
{
    if (status_ != status) {
        status_ = status;
        emit statusChanged();
    }
}

QString MainViewModel::sourceSummary() const
{
    if (!sourceInfo_) {
        return {};
    }
    const AudioInfo& info = *sourceInfo_;
    return QStringLiteral("%1 kHz · %2 · %3 · %4 · %5 frames%6")
        .arg(displayNumber(info.sample_rate / 1000.0, 3), channelText(info.channels), codecText(info), formatDuration(info.duration))
        .arg(QLocale::c().toString(static_cast<qulonglong>(info.frame_count)))
        .arg(info.lossy ? QStringLiteral(" · lossy source") : QString());
}

void MainViewModel::openSource(const QString& path)
{
    if (busy()) {
        return;
    }
    if (playing_ == Playing::original || playing_ == Playing::stretched) {
        stopPlayback();
    }
    if (!positionInOutput_) {
        playbackPosition_ = 0;
        updatePlaybackText();
    }
    const std::uint64_t generation = ++sourceGeneration_;
    tempoWorker_ = {};
    tempo_.reset();
    tempoState_ = TempoState::none;
    tempoError_.clear();
    emit tempoChanged();
    sourcePath_ = QDir::toNativeSeparators(path);
    sourceState_ = SourceState::checking;
    sourceInfo_.reset();
    sourceError_.clear();
    sourceProgress_ = 0;
    lastFolder_ = QFileInfo(path).absolutePath();
    if (!maps_.empty()) {
        maps_ = {};
        emit mapsChanged();
    }
    suggestOutput();
    emit sourceChanged();
    replan();
    setStatus(QStringLiteral("Checking the source…"));

    source_ = std::jthread([this, generation, file = toPath(path)](std::stop_token stop) {
        int lastPercent = -1;
        auto info = probe(file, stop, [&](double fraction) {
            const int percent = static_cast<int>(fraction * 100);
            if (percent != lastPercent) {
                lastPercent = percent;
                QMetaObject::invokeMethod(this, [this, generation, fraction] {
                    if (generation == sourceGeneration_ && sourceState_ == SourceState::checking) {
                        sourceProgress_ = fraction;
                        emit sourceChanged();
                    }
                }, Qt::QueuedConnection);
            }
        });
        if (stop.stop_requested()) {
            return;
        }
        QMetaObject::invokeMethod(this, [this, generation, info = std::move(info)] {
            if (generation != sourceGeneration_) {
                return;
            }
            sourceProgress_ = -1;
            if (info) {
                sourceInfo_ = *info;
                sourceState_ = SourceState::ready;
                setStatus(QStringLiteral("Ready"));
                analyzeTempo(generation);
            } else {
                sourceState_ = SourceState::failed;
                sourceError_ = fromUtf8(info.error());
                setStatus(QStringLiteral("The source could not be opened"));
            }
            emit sourceChanged();
            replan();
        }, Qt::QueuedConnection);
    });
}

void MainViewModel::suggestOutput()
{
    if (!outputSuggested_ || sourcePath_.isEmpty()) {
        return;
    }
    const QFileInfo source(sourcePath_);
    const QString extension = container_ == Container::flac ? QStringLiteral("flac") : QStringLiteral("wav");
    outputPath_ = QDir::toNativeSeparators(source.dir().filePath(QStringLiteral("%1_stretched.%2").arg(source.completeBaseName(), extension)));
    emit outputChanged();
}

void MainViewModel::setTimeMode(TimeMode mode)
{
    if (mode == timeMode_) {
        return;
    }
    // Re-express the current ratio in the new mode when the fields are valid.
    if (const auto current = request(); current && sourceInfo_) {
        if (const auto converted = convert_time(*current, *sourceInfo_, mode)) {
            timeValue_ = mode == TimeMode::duration ? formatDuration(converted->time_value) : displayNumber(converted->time_value);
            sourceBpm_ = displayNumber(converted->source_bpm);
            targetBpm_ = displayNumber(converted->target_bpm);
            timeMode_ = mode;
            emit transformChanged();
            replan();
            return;
        }
    }
    timeMode_ = mode;
    switch (mode) {
    case TimeMode::tempo_change:
        timeValue_ = QStringLiteral("0");
        break;
    case TimeMode::tempo_multiplier:
    case TimeMode::time_ratio:
        timeValue_ = QStringLiteral("1");
        break;
    case TimeMode::duration:
        timeValue_ = sourceInfo_ ? formatDuration(sourceInfo_->duration) : QString();
        break;
    case TimeMode::bpm:
        break;
    }
    emit transformChanged();
    replan();
}

void MainViewModel::setTimeValue(const QString& text)
{
    if (timeValue_ != text) {
        timeValue_ = text;
        replan();
    }
}

void MainViewModel::setSourceBpm(const QString& text)
{
    if (sourceBpm_ != text) {
        sourceBpm_ = text;
        replan();
    }
}

void MainViewModel::setTargetBpm(const QString& text)
{
    if (targetBpm_ != text) {
        targetBpm_ = text;
        replan();
    }
}

void MainViewModel::setPitchMode(PitchMode mode)
{
    if (mode == pitchMode_) {
        return;
    }
    if (const auto current = request(); current && sourceInfo_) {
        if (const auto converted = convert_pitch(*current, *sourceInfo_, mode)) {
            pitchValue_ = displayNumber(converted->pitch_value);
            transform_.preserve_formants = converted->preserve_formants;
            pitchMode_ = mode;
            emit transformChanged();
            replan();
            return;
        }
    }
    pitchMode_ = mode;
    pitchValue_ = mode == PitchMode::frequency ? QStringLiteral("1") : QStringLiteral("0");
    if (mode == PitchMode::unchanged && maps_.pitch_points.empty()) {
        transform_.preserve_formants = false;
    }
    emit transformChanged();
    replan();
}

void MainViewModel::setPitchValue(const QString& text)
{
    if (pitchValue_ != text) {
        pitchValue_ = text;
        replan();
    }
}

#define AUDIOSTRETCH_FLAG_SETTER(name, field)  \
    void MainViewModel::name(bool on)          \
    {                                          \
        if (field != on) {                     \
            field = on;                        \
            emit transformChanged();           \
            replan();                          \
        }                                      \
    }
AUDIOSTRETCH_FLAG_SETTER(setPreserveFormants, transform_.preserve_formants)
AUDIOSTRETCH_FLAG_SETTER(setRealtime, transform_.realtime)
AUDIOSTRETCH_FLAG_SETTER(setShortWindow, transform_.short_window)
AUDIOSTRETCH_FLAG_SETTER(setPitchHq, transform_.pitch_hq)
AUDIOSTRETCH_FLAG_SETTER(setClamp, transform_.clamp)
AUDIOSTRETCH_FLAG_SETTER(setCentreFocus, centreFocus_)
AUDIOSTRETCH_FLAG_SETTER(setDiagnosticTicks, transform_.diagnostic_ticks)
#undef AUDIOSTRETCH_FLAG_SETTER

void MainViewModel::setDebugLevel(int level)
{
    const auto value = static_cast<std::uint32_t>(std::clamp(level, 0, 3));
    if (transform_.debug != value) {
        transform_.debug = value;
        if (value < 3) {
            transform_.diagnostic_ticks = false;
        }
        emit transformChanged();
        replan();
    }
}

void MainViewModel::setContainer(Container container)
{
    if (container_ == container) {
        return;
    }
    container_ = container;
    if (!supports(container_, encoding_)) {
        encoding_ = Encoding::pcm24;
    }
    if (!outputPath_.isEmpty()) {
        QFileInfo file(outputPath_);
        const QString extension = container == Container::flac ? QStringLiteral("flac") : QStringLiteral("wav");
        outputPath_ = QDir::toNativeSeparators(file.dir().filePath(QStringLiteral("%1.%2").arg(file.completeBaseName(), extension)));
    }
    emit outputChanged();
    replan();
}

void MainViewModel::setEncoding(Encoding encoding)
{
    if (encoding_ != encoding && supports(container_, encoding)) {
        encoding_ = encoding;
        emit outputChanged();
        replan();
    }
}

void MainViewModel::setOutputPath(const QString& path)
{
    const QString native = QDir::toNativeSeparators(path.trimmed());
    if (native == outputPath_) {
        return;
    }
    outputPath_ = native;
    outputSuggested_ = native.isEmpty();
    if (const auto container = container_for(toPath(native)); container && *container != container_) {
        container_ = *container;
        if (!supports(container_, encoding_)) {
            encoding_ = Encoding::pcm24;
        }
    }
    emit outputChanged();
    replan();
}

void MainViewModel::setMaps(const Maps& maps)
{
    maps_ = maps;
    emit mapsChanged();
    replan();
}

void MainViewModel::clearMaps()
{
    if (!maps_.empty()) {
        maps_ = {};
        emit mapsChanged();
        replan();
    }
}

QString MainViewModel::mapsSummary() const
{
    QStringList parts;
    if (!maps_.time_points.empty()) {
        parts << QStringLiteral("a time map with %1 anchor(s)").arg(maps_.time_points.size());
    }
    if (!maps_.pitch_points.empty()) {
        const QString kind = maps_.pitch_kind == MapKind::frequency ? QStringLiteral("a frequency map") : QStringLiteral("a pitch map");
        parts << QStringLiteral("%1 with %2 point(s)").arg(kind).arg(maps_.pitch_points.size());
    }
    if (parts.isEmpty()) {
        return {};
    }
    return QStringLiteral("The render job brought %1.").arg(parts.join(QStringLiteral(" and ")));
}

void MainViewModel::analyzeTempo(std::uint64_t generation)
{
    tempoState_ = TempoState::detecting;
    tempo_.reset();
    tempoError_.clear();
    emit tempoChanged();
    replan();
    tempoWorker_ = std::jthread([this, generation, file = toPath(sourcePath_)](std::stop_token stop) {
        auto analysis = analyze_tempo(file, stop);
        if (stop.stop_requested()) {
            return;
        }
        QMetaObject::invokeMethod(this, [this, generation, analysis = std::move(analysis)] {
            if (generation != sourceGeneration_) {
                return;
            }
            if (analysis) {
                tempo_ = *analysis;
                tempoState_ = TempoState::ready;
                if (tempo_->reliable) {
                    // The source's tempo is a fact about the source: the BPM fields start from it.
                    sourceBpm_ = displayNumber(tempo_->bpm, 1);
                    emit transformChanged();
                }
            } else {
                tempoState_ = TempoState::failed;
                tempoError_ = fromUtf8(analysis.error());
            }
            emit tempoChanged();
            replan();
        }, Qt::QueuedConnection);
    });
}

QString MainViewModel::tempoSummary() const
{
    switch (tempoState_) {
    case TempoState::detecting:
        return QStringLiteral("Finding the beat…");
    case TempoState::ready:
        return fromUtf8(tempo_->summary);
    case TempoState::failed:
        return QStringLiteral("The beat could not be found: %1").arg(tempoError_);
    case TempoState::none:
        break;
    }
    return {};
}

void MainViewModel::setSteadyTempo(bool on)
{
    if (steadyTempo_ != on) {
        steadyTempo_ = on;
        emit tempoChanged();
        replan();
    }
}

bool MainViewModel::steadyTempoAvailable() const
{
    return tempoState_ == TempoState::ready && tempo_ && tempo_->reliable && maps_.empty();
}

QString MainViewModel::steadyTempoNote() const
{
    if (tempoState_ == TempoState::detecting) {
        return QStringLiteral("Available once the beat is found.");
    }
    if (tempoState_ != TempoState::ready) {
        return sourceInfo_ ? QStringLiteral("Needs a source with a steady beat.") : QString();
    }
    if (!tempo_->reliable) {
        return QStringLiteral("No steady beat was found in this source.");
    }
    if (!maps_.empty()) {
        return QStringLiteral("The render job's maps are used instead.");
    }
    return {};
}

std::optional<double> MainViewModel::parsedTime(QString* error) const
{
    if (timeMode_ == TimeMode::duration) {
        const auto seconds = parseDuration(timeValue_);
        if (!seconds) {
            *error = QStringLiteral("Enter seconds, or minutes and seconds such as 3:25.5.");
        }
        return seconds;
    }
    const auto value = parse_number(timeValue_.trimmed().toStdString());
    if (!value) {
        *error = QStringLiteral("Enter a number, using a decimal point.");
    }
    return value;
}

std::optional<RenderRequest> MainViewModel::request() const
{
    return buildRequest(nullptr);
}

std::optional<RenderRequest> MainViewModel::buildRequest(QString* steadyError) const
{
    RenderRequest request;
    request.input = toPath(sourcePath_);
    request.output = toPath(outputPath_);
    request.encoding = encoding_;
    request.centre_focus = centreFocus_;
    request.maps = maps_;
    request.source_info = sourceInfo_;
    Transform& t = request.transform;
    t = transform_;
    t.time_mode = timeMode_;
    t.pitch_mode = pitchMode_;
    QString error;
    if (timeMode_ == TimeMode::bpm) {
        const auto from = parse_number(sourceBpm_.trimmed().toStdString());
        const auto to = parse_number(targetBpm_.trimmed().toStdString());
        if (!from || !to) {
            return std::nullopt;
        }
        t.source_bpm = *from;
        t.target_bpm = *to;
    } else {
        const auto value = parsedTime(&error);
        if (!value) {
            return std::nullopt;
        }
        t.time_value = *value;
    }
    if (pitchMode_ != PitchMode::unchanged) {
        const auto value = parse_number(pitchValue_.trimmed().toStdString());
        if (!value) {
            return std::nullopt;
        }
        t.pitch_value = *value;
    }
    if (steadyTempo_ && tempo_ && sourceInfo_ && steadyTempoAvailable()) {
        if (auto applied = apply_steady_tempo(request, *sourceInfo_, *tempo_); !applied) {
            if (steadyError) {
                *steadyError = fromUtf8(applied.error());
            }
            return std::nullopt;
        }
    }
    return request;
}

void MainViewModel::replan()
{
    timeError_.clear();
    pitchError_.clear();
    planError_.clear();
    plan_.reset();
    if (timeMode_ == TimeMode::bpm) {
        if (!parse_number(sourceBpm_.trimmed().toStdString()) || !parse_number(targetBpm_.trimmed().toStdString())) {
            timeError_ = QStringLiteral("Enter both tempos as numbers, such as 120.");
        }
    } else {
        static_cast<void>(parsedTime(&timeError_));
    }
    if (pitchMode_ != PitchMode::unchanged && !parse_number(pitchValue_.trimmed().toStdString())) {
        pitchError_ = QStringLiteral("Enter a number, using a decimal point.");
    }
    if (timeError_.isEmpty() && pitchError_.isEmpty() && sourceInfo_) {
        QString steadyError;
        if (const auto current = buildRequest(&steadyError)) {
            auto resolved = audiostretch::plan(*current, *sourceInfo_);
            if (resolved) {
                plan_ = std::move(*resolved);
            } else {
                planError_ = fromUtf8(resolved.error());
            }
        } else if (!steadyError.isEmpty()) {
            planError_ = steadyError;
        }
    }
    emit planChanged();
    // A playing preview follows the new settings. Invalid fields leave it as it was.
    if (playing_ == Playing::original || playing_ == Playing::stretched) {
        if (const auto settings = previewSettings(playing_ == Playing::original); settings && *settings != player_->settings()) {
            player_->setSettings(*settings);
        }
    }
}

QString MainViewModel::planSummary() const
{
    return plan_ ? fromUtf8(plan_->summary) : QString();
}

QStringList MainViewModel::planWarnings() const
{
    QStringList warnings;
    if (plan_ && transform_.realtime && !plan_->realtime && steadyTempo_ && steadyTempoAvailable()) {
        warnings << QStringLiteral("Evening out the tempo renders with the offline engine, so the real-time engine setting does not apply.");
    }
    if (plan_) {
        for (const std::string& warning : plan_->warnings) {
            warnings << fromUtf8(warning);
        }
    }
    return warnings;
}

QString MainViewModel::outputDurationText() const
{
    if (!plan_) {
        return {};
    }
    return QStringLiteral("Output %1 · time ×%2 · frequency ×%3")
        .arg(formatDuration(plan_->expected_duration), displayNumber(plan_->time_ratio, 6), displayNumber(plan_->frequency_ratio, 6));
}

QString MainViewModel::commandPreview() const
{
    const auto current = request();
    if (!current || !plan_) {
        return {};
    }
    QString text = fromUtf8(cli_command(*current, toPath(cliPath())));
    if (!maps_.empty()) {
        text += QStringLiteral("\n\nThe maps travel in the render job: export a job and run it with --job.");
    }
    text += QStringLiteral("\n\nRubber Band options: ") + fromUtf8([this] {
        std::string joined;
        for (const std::string& option : plan_->options) {
            joined += (joined.empty() ? "" : " ") + option;
        }
        return joined;
    }());
    return text;
}

bool MainViewModel::busy() const
{
    return jobState_ == JobState::running || jobState_ == JobState::cancelling;
}

bool MainViewModel::canExport() const
{
    const bool waitingForBeat = steadyTempo_ && tempoState_ == TempoState::detecting;
    return sourceState_ == SourceState::ready && plan_ && !outputPath_.isEmpty() && !busy() && !waitingForBeat;
}

QString MainViewModel::jobStateText() const
{
    switch (jobState_) {
    case JobState::running:
        return QStringLiteral("Running");
    case JobState::cancelling:
        return QStringLiteral("Cancelling");
    case JobState::completed:
        return QStringLiteral("Completed");
    case JobState::cancelled:
        return QStringLiteral("Cancelled");
    case JobState::failed:
        return QStringLiteral("Failed");
    case JobState::idle:
        break;
    }
    return {};
}

void MainViewModel::setJobState(JobState state)
{
    jobState_ = state;
    emit jobChanged();
}

void MainViewModel::appendLog(const QString& text)
{
    log_ += text;
    if (log_.size() > log_limit) {
        log_.remove(0, log_.size() - log_limit);
    }
    emit logChanged();
}

void MainViewModel::flushProgress()
{
    QString phase;
    double progress = -1;
    QString lines;
    {
        const std::scoped_lock lock(pendingMutex_);
        phase = pendingPhase_;
        progress = pendingProgress_;
        lines.swap(pendingLog_);
        flushPosted_ = false;
    }
    if (!busy()) {
        return;
    }
    if (!lines.isEmpty()) {
        appendLog(lines);
    }
    if (phase != phase_ || progress != progress_) {
        phase_ = phase;
        progress_ = progress;
        setStatus(QStringLiteral("Rendering: %1 %2%").arg(phase_).arg(static_cast<int>(progress_ * 100)));
        emit jobChanged();
    }
}

void MainViewModel::exportAudio(bool replace)
{
    if (!canExport()) {
        return;
    }
    auto current = request();
    if (!current) {
        return;
    }
    current->overwrite = replace;
    lastRequest_ = current;
    receipt_.clear();
    log_.clear();
    emit logChanged();
    resultText_.clear();
    phase_ = QStringLiteral("Starting");
    progress_ = 0;
    {
        const std::scoped_lock lock(pendingMutex_);
        pendingPhase_ = phase_;
        pendingProgress_ = 0;
        pendingLog_.clear();
        flushPosted_ = false;
    }
    setJobState(JobState::running);
    setStatus(QStringLiteral("Rendering"));

    render_ = std::jthread([this, job = *current](std::stop_token stop) {
        const auto post = [this] {
            // Coalesce: one queued flush carries every update made before it runs.
            if (!flushPosted_) {
                flushPosted_ = true;
                QMetaObject::invokeMethod(this, &MainViewModel::flushProgress, Qt::QueuedConnection);
            }
        };
        RenderCallbacks callbacks;
        int lastPermille = -1;
        callbacks.progress = [&](std::string_view phase, double fraction) {
            const int permille = static_cast<int>(fraction * 1000);
            const std::scoped_lock lock(pendingMutex_);
            const QString text = fromUtf8(phase);
            if (text == pendingPhase_ && permille == lastPermille) {
                return;
            }
            lastPermille = permille;
            pendingPhase_ = text;
            pendingProgress_ = fraction;
            post();
        };
        callbacks.log = [&](std::string_view line) {
            const std::scoped_lock lock(pendingMutex_);
            pendingLog_ += fromUtf8(line) + QLatin1Char('\n');
            if (pendingLog_.size() > log_limit) {
                pendingLog_.remove(0, pendingLog_.size() - log_limit);
            }
            post();
        };
        auto outcome = render(job, stop, callbacks);
        QMetaObject::invokeMethod(this, [this, outcome = std::move(outcome), output = fromPath(job.output)] {
            flushProgress();
            if (outcome) {
                receipt_ = fromUtf8(outcome->receipt_json);
                lastOutput_ = output;
                lastOutputDuration_ = outcome->actual_duration;
                QString text = QStringLiteral("Completed: %1 · %2 · duration error %3 s")
                                   .arg(QFileInfo(output).fileName(), formatDuration(outcome->actual_duration),
                                       displayNumber(outcome->duration_error, 4));
                if (outcome->gain < 1.0f) {
                    text += QStringLiteral(" · gain reduced to %1 after clipping").arg(displayNumber(outcome->gain, 3));
                }
                resultText_ = text;
                phase_.clear();
                progress_ = -1;
                setJobState(JobState::completed);
                setStatus(QStringLiteral("Completed: %1").arg(QFileInfo(output).fileName()));
            } else if (is_cancelled(outcome.error())) {
                resultText_ = QStringLiteral("Cancelled. The destination was not changed.");
                phase_.clear();
                progress_ = -1;
                setJobState(JobState::cancelled);
                setStatus(QStringLiteral("Cancelled"));
            } else {
                resultText_ = fromUtf8(outcome.error());
                appendLog(QStringLiteral("Failed: %1\n").arg(resultText_));
                phase_.clear();
                progress_ = -1;
                setJobState(JobState::failed);
                setStatus(QStringLiteral("Render failed"));
            }
        }, Qt::QueuedConnection);
    });
}

void MainViewModel::cancel()
{
    if (jobState_ == JobState::running) {
        render_.request_stop();
        setJobState(JobState::cancelling);
        setStatus(QStringLiteral("Cancelling"));
    }
}

void MainViewModel::writeArtifact(const QString& path, std::string text, const QString& done)
{
    RenderRequest reference = lastRequest_.value_or(request().value_or(RenderRequest {}));
    io_ = std::jthread([this, path, text = std::move(text), done, reference = std::move(reference)] {
        QString failure;
        if (const auto valid = validate_artifact_path(toPath(path), reference); !valid) {
            failure = fromUtf8(valid.error());
        } else {
            QSaveFile file(path);
            if (!file.open(QIODevice::WriteOnly) || file.write(text.data(), static_cast<qint64>(text.size())) != static_cast<qint64>(text.size())
                || !file.commit()) {
                failure = QStringLiteral("Cannot save %1: %2").arg(QFileInfo(path).fileName(), file.errorString());
            }
        }
        QMetaObject::invokeMethod(this, [this, failure, done] {
            if (failure.isEmpty()) {
                setStatus(done);
                emit artifactFinished(done, false);
            } else {
                emit artifactFinished(failure, true);
            }
        }, Qt::QueuedConnection);
    });
}

void MainViewModel::exportJob(const QString& path)
{
    auto current = request();
    if (!current || !plan_) {
        emit artifactFinished(QStringLiteral("Correct the settings before exporting a render job."), true);
        return;
    }
    writeArtifact(path, job_json(*current), QStringLiteral("Saved the render job %1").arg(QFileInfo(path).fileName()));
}

void MainViewModel::saveReceipt(const QString& path)
{
    if (receipt_.isEmpty()) {
        emit artifactFinished(QStringLiteral("Render the audio before saving a receipt."), true);
        return;
    }
    writeArtifact(path, receipt_.toStdString(), QStringLiteral("Saved the render receipt %1").arg(QFileInfo(path).fileName()));
}

void MainViewModel::saveReplayScript(const QString& path)
{
    auto current = request();
    if (!current || !plan_) {
        emit artifactFinished(QStringLiteral("Correct the settings before saving a replay script."), true);
        return;
    }
    writeArtifact(path, replay_script(*current, toPath(cliPath())), QStringLiteral("Saved the replay script %1").arg(QFileInfo(path).fileName()));
}

void MainViewModel::openJob(const QString& path)
{
    if (busy()) {
        return;
    }
    const std::uint64_t generation = ++sourceGeneration_;
    sourceState_ = SourceState::checking;
    sourceProgress_ = -1;
    emit sourceChanged();
    setStatus(QStringLiteral("Opening the render job…"));
    source_ = std::jthread([this, generation, file = toPath(path), name = QFileInfo(path).fileName()](std::stop_token stop) {
        std::string error;
        std::optional<RenderRequest> job;
        std::optional<AudioInfo> info;
        QFile input(QString::fromStdWString(file.wstring()));
        if (!input.open(QIODevice::ReadOnly)) {
            error = "Cannot read the job file.";
        } else {
            auto parsed = parse_job(input.readAll().toStdString());
            if (!parsed) {
                error = parsed.error();
            } else {
                auto probed = probe(parsed->input, stop);
                if (!probed) {
                    error = probed.error();
                } else if (parsed->source_info && !parsed->source_info->sha256.empty()
                    && (parsed->source_info->sha256 != probed->sha256 || parsed->source_info->frame_count != probed->frame_count)) {
                    error = "The job's source has changed since the job was made. Open the source and make a new job deliberately.";
                } else if (auto planned = audiostretch::plan(*parsed, *probed); !planned) {
                    error = planned.error();
                } else {
                    job = std::move(*parsed);
                    info = std::move(*probed);
                }
            }
        }
        if (stop.stop_requested()) {
            return;
        }
        QMetaObject::invokeMethod(this, [this, generation, job = std::move(job), info = std::move(info), error, name] {
            if (generation != sourceGeneration_) {
                return;
            }
            if (!job) {
                sourceState_ = sourceInfo_ ? SourceState::ready : SourceState::empty;
                emit sourceChanged();
                setStatus(QStringLiteral("The render job could not be opened"));
                emit artifactFinished(QStringLiteral("Cannot open %1: %2").arg(name, fromUtf8(error)), true);
                return;
            }
            sourcePath_ = fromPath(job->input);
            sourceInfo_ = *info;
            sourceState_ = SourceState::ready;
            sourceError_.clear();
            outputPath_ = fromPath(job->output);
            outputSuggested_ = false;
            container_ = container_for(job->output).value_or(Container::wav);
            encoding_ = job->encoding;
            centreFocus_ = job->centre_focus;
            const Transform& t = job->transform;
            transform_ = t;
            timeMode_ = t.time_mode;
            timeValue_ = t.time_mode == TimeMode::duration ? formatDuration(t.time_value) : displayNumber(t.time_value, 9);
            sourceBpm_ = displayNumber(t.source_bpm > 0 ? t.source_bpm : 120, 9);
            targetBpm_ = displayNumber(t.target_bpm > 0 ? t.target_bpm : 120, 9);
            pitchMode_ = t.pitch_mode;
            pitchValue_ = displayNumber(t.pitch_value, 9);
            maps_ = job->maps;
            // A steady-tempo job carries the map made for its settings; it is made again from the
            // beat, so it follows any change to the settings.
            steadyTempo_ = t.steady_tempo;
            transform_.steady_tempo = false;
            if (t.steady_tempo) {
                maps_.time_points.clear();
            }
            if (playing_ == Playing::original || playing_ == Playing::stretched) {
                stopPlayback();
            }
            playbackPosition_ = positionInOutput_ ? playbackPosition_ : 0;
            emit sourceChanged();
            emit transformChanged();
            emit outputChanged();
            emit mapsChanged();
            analyzeTempo(generation);
            setStatus(QStringLiteral("Opened the render job %1").arg(name));
            emit artifactFinished(QStringLiteral("Opened %1. Replacing an existing output still asks first.").arg(name), false);
        }, Qt::QueuedConnection);
    });
}

std::optional<StreamSettings> MainViewModel::previewSettings(bool original) const
{
    StreamSettings settings;
    settings.original = original;
    if (original) {
        return settings;
    }
    if (!plan_) {
        return std::nullopt;
    }
    settings.segments = stream_segments(*plan_);
    settings.preserve_formants = transform_.preserve_formants;
    settings.pitch_hq = transform_.pitch_hq;
    settings.short_window = transform_.short_window;
    settings.centre_focus = centreFocus_;
    return settings;
}

bool MainViewModel::canPreview() const
{
    return sourceState_ == SourceState::ready && plan_.has_value();
}

void MainViewModel::startPreview(bool original)
{
    const auto settings = previewSettings(original);
    if (sourceState_ != SourceState::ready || !settings) {
        return;
    }
    const Playing wanted = original ? Playing::original : Playing::stretched;
    if (playing_ == Playing::original || playing_ == Playing::stretched) {
        // Already previewing: switch at the point being heard.
        playing_ = wanted;
        player_->setSettings(*settings);
        updatePlaybackText();
        return;
    }
    if (positionInOutput_) {
        playbackPosition_ = 0;
        positionInOutput_ = false;
    }
    if (sourceInfo_ && playbackPosition_ >= sourceInfo_->duration) {
        playbackPosition_ = 0;
    }
    playing_ = wanted;
    underruns_ = 0;
    player_->play(sourcePath_, *settings, playbackPosition_);
    updatePlaybackText();
}

void MainViewModel::previewStretched()
{
    startPreview(false);
}

void MainViewModel::previewOriginal()
{
    startPreview(true);
}

void MainViewModel::toggleComparison()
{
    startPreview(playing_ == Playing::stretched);
}

void MainViewModel::playOutput()
{
    if (lastOutput_.isEmpty()) {
        return;
    }
    if (!positionInOutput_ || playing_ != Playing::none) {
        playbackPosition_ = 0;
    }
    positionInOutput_ = true;
    if (lastOutputDuration_ > 0 && playbackPosition_ >= lastOutputDuration_) {
        playbackPosition_ = 0;
    }
    playing_ = Playing::output;
    underruns_ = 0;
    player_->play(lastOutput_, StreamSettings { .original = true }, playbackPosition_);
    updatePlaybackText();
}

void MainViewModel::stopPlayback()
{
    if (player_->playing()) {
        stopping_ = true;
        playbackPosition_ = player_->position();
        player_->stop();
    }
}

void MainViewModel::seekPlayback(double seconds)
{
    playbackPosition_ = std::clamp(seconds, 0.0, std::max(0.0, playbackDuration()));
    if (playing_ != Playing::none) {
        player_->seek(playbackPosition_);
    }
    updatePlaybackText();
}

double MainViewModel::playbackDuration() const
{
    if (positionInOutput_) {
        return lastOutputDuration_;
    }
    return sourceInfo_ ? sourceInfo_->duration : 0.0;
}

void MainViewModel::updatePlaybackText()
{
    QString text;
    switch (playing_) {
    case Playing::original:
        text = QStringLiteral("Original");
        break;
    case Playing::stretched:
        text = QStringLiteral("Stretched");
        break;
    case Playing::output:
        text = QStringLiteral("Output");
        break;
    case Playing::none:
        break;
    }
    if (!text.isEmpty()) {
        text += QStringLiteral(" · ") + formatDuration(playbackPosition_);
        if (underruns_ > 0) {
            text += QStringLiteral(" · %1 dropout(s)").arg(underruns_);
        }
    }
    playbackText_ = text;
    emit playbackChanged();
}

void MainViewModel::loadSettings()
{
    const QSettings settings;
    const auto text = [&](const char* key, const QString& fallback) { return settings.value(QLatin1String(key), fallback).toString(); };
    const auto flag = [&](const char* key) { return settings.value(QLatin1String(key), false).toBool(); };
    timeMode_ = static_cast<TimeMode>(std::clamp(settings.value(QStringLiteral("transform/timeMode"), 0).toInt(), 0, 4));
    timeValue_ = text("transform/timeValue", QStringLiteral("5"));
    sourceBpm_ = text("transform/sourceBpm", QStringLiteral("120"));
    targetBpm_ = text("transform/targetBpm", QStringLiteral("120"));
    pitchMode_ = static_cast<PitchMode>(std::clamp(settings.value(QStringLiteral("transform/pitchMode"), 0).toInt(), 0, 3));
    pitchValue_ = text("transform/pitchValue", QStringLiteral("0"));
    transform_.preserve_formants = flag("transform/preserveFormants");
    steadyTempo_ = flag("transform/steadyTempo");
    transform_.realtime = flag("processing/realtime");
    transform_.short_window = flag("processing/shortWindow");
    transform_.pitch_hq = flag("processing/pitchHq");
    transform_.clamp = flag("processing/clamp");
    transform_.debug = static_cast<std::uint32_t>(std::clamp(settings.value(QStringLiteral("processing/debug"), 0).toInt(), 0, 2));
    centreFocus_ = flag("processing/centreFocus");
    container_ = settings.value(QStringLiteral("output/format"), QStringLiteral("wav")).toString() == QLatin1String("flac") ? Container::flac : Container::wav;
    encoding_ = parse_encoding(text("output/encoding", QStringLiteral("float")).toStdString()).value_or(Encoding::float32);
    if (!supports(container_, encoding_)) {
        encoding_ = Encoding::pcm24;
    }
    lastFolder_ = text("files/lastFolder", {});
    emit transformChanged();
    emit outputChanged();
    replan();
}

void MainViewModel::saveSettings() const
{
    QSettings settings;
    settings.setValue(QStringLiteral("transform/timeMode"), static_cast<int>(timeMode_));
    settings.setValue(QStringLiteral("transform/timeValue"), timeValue_);
    settings.setValue(QStringLiteral("transform/sourceBpm"), sourceBpm_);
    settings.setValue(QStringLiteral("transform/targetBpm"), targetBpm_);
    settings.setValue(QStringLiteral("transform/pitchMode"), static_cast<int>(pitchMode_));
    settings.setValue(QStringLiteral("transform/pitchValue"), pitchValue_);
    settings.setValue(QStringLiteral("transform/preserveFormants"), transform_.preserve_formants);
    settings.setValue(QStringLiteral("transform/steadyTempo"), steadyTempo_);
    settings.setValue(QStringLiteral("processing/realtime"), transform_.realtime);
    settings.setValue(QStringLiteral("processing/shortWindow"), transform_.short_window);
    settings.setValue(QStringLiteral("processing/pitchHq"), transform_.pitch_hq);
    settings.setValue(QStringLiteral("processing/clamp"), transform_.clamp);
    // Level 3 adds audible ticks and is never remembered.
    settings.setValue(QStringLiteral("processing/debug"), static_cast<int>(std::min<std::uint32_t>(transform_.debug, 2)));
    settings.setValue(QStringLiteral("processing/centreFocus"), centreFocus_);
    settings.setValue(QStringLiteral("output/format"), container_ == Container::flac ? QStringLiteral("flac") : QStringLiteral("wav"));
    settings.setValue(QStringLiteral("output/encoding"), fromUtf8(to_string(encoding_)));
    settings.setValue(QStringLiteral("files/lastFolder"), lastFolder_);
}

bool MainViewModel::importJupiterSettings(const QString& path)
{
    QSettings settings;
    if (settings.contains(QStringLiteral("transform/timeMode")) || settings.value(QStringLiteral("legacy/jupiterImported")).toBool()) {
        return false;
    }
    settings.setValue(QStringLiteral("legacy/jupiterImported"), true);
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        return false;
    }
    const QJsonObject old = QJsonDocument::fromJson(file.readAll()).object();
    if (old.isEmpty()) {
        return false;
    }
    timeMode_ = TimeMode::tempo_change;
    timeValue_ = displayNumber(old.value(QStringLiteral("TempoChange")).toDouble(5));
    const QJsonObject last = QJsonDocument::fromJson(old.value(QStringLiteral("LastTransformJson")).toString().toUtf8()).object();
    if (!last.isEmpty()) {
        timeMode_ = timeModeFrom(last.value(QStringLiteral("timeMode"))).value_or(TimeMode::tempo_change);
        const double value = last.value(QStringLiteral("timeValue")).toDouble(0);
        timeValue_ = timeMode_ == TimeMode::duration ? formatDuration(value) : displayNumber(value, 9);
        sourceBpm_ = displayNumber(last.value(QStringLiteral("sourceBpm")).toDouble(120), 9);
        targetBpm_ = displayNumber(last.value(QStringLiteral("targetBpm")).toDouble(120), 9);
        pitchMode_ = pitchModeFrom(last.value(QStringLiteral("pitchMode"))).value_or(PitchMode::unchanged);
        pitchValue_ = displayNumber(last.value(QStringLiteral("pitchValue")).toDouble(0), 9);
        transform_.preserve_formants = last.value(QStringLiteral("preserveFormants")).toBool();
        transform_.realtime = last.value(QStringLiteral("realtime")).toBool();
        transform_.short_window = last.value(QStringLiteral("shortWindow")).toBool();
        transform_.pitch_hq = last.value(QStringLiteral("pitchHq")).toBool();
        transform_.clamp = last.value(QStringLiteral("clamp")).toBool();
        transform_.debug = static_cast<std::uint32_t>(std::clamp(last.value(QStringLiteral("debug")).toInt(0), 0, 2));
    }
    container_ = old.value(QStringLiteral("Format")).toString() == QLatin1String("flac") ? Container::flac : Container::wav;
    encoding_ = parse_encoding(old.value(QStringLiteral("Encoding")).toString().toStdString()).value_or(Encoding::float32);
    if (!supports(container_, encoding_)) {
        encoding_ = Encoding::pcm24;
    }
    centreFocus_ = old.value(QStringLiteral("CentreFocus")).toBool();
    lastFolder_ = old.value(QStringLiteral("LastFolder")).toString();
    saveSettings();
    return true;
}

}
