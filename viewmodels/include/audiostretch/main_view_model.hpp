#pragma once

#include <audiostretch/model.hpp>
#include <audiostretch/stream.hpp>
#include <audiostretch/tempo.hpp>

#include <QObject>
#include <QString>
#include <QStringList>

#include <memory>
#include <mutex>
#include <optional>
#include <thread>

namespace audiostretch {

class Player;

// State and commands for the main window. Links Qt Core and Gui only; widgets bind to it.
// Field texts keep exactly what was typed; the plan is recomputed by the core on every change.
class MainViewModel final : public QObject {
    Q_OBJECT

public:
    enum class SourceState { empty, checking, ready, failed };
    enum class JobState { idle, running, cancelling, completed, cancelled, failed };
    enum class TempoState { none, detecting, ready, failed };
    // What is playing: the source unchanged or stretched with the current settings, or the last output.
    enum class Playing { none, original, stretched, output };

    explicit MainViewModel(QObject* parent = nullptr);
    ~MainViewModel() override;

    // The release version, available before any QApplication exists.
    [[nodiscard]] static QString applicationVersion();
    [[nodiscard]] QString version() const;
    [[nodiscard]] QString status() const;

    // Source
    void openSource(const QString& path);
    [[nodiscard]] QString sourcePath() const { return sourcePath_; }
    [[nodiscard]] SourceState sourceState() const { return sourceState_; }
    [[nodiscard]] QString sourceSummary() const;
    [[nodiscard]] QString sourceError() const { return sourceError_; }
    [[nodiscard]] const std::optional<AudioInfo>& sourceInfo() const { return sourceInfo_; }
    [[nodiscard]] double sourceProgress() const { return sourceProgress_; }

    // Time
    [[nodiscard]] TimeMode timeMode() const { return timeMode_; }
    void setTimeMode(TimeMode mode);
    [[nodiscard]] QString timeValue() const { return timeValue_; }
    void setTimeValue(const QString& text);
    [[nodiscard]] QString sourceBpm() const { return sourceBpm_; }
    void setSourceBpm(const QString& text);
    [[nodiscard]] QString targetBpm() const { return targetBpm_; }
    void setTargetBpm(const QString& text);
    [[nodiscard]] QString timeError() const { return timeError_; }

    // Pitch
    [[nodiscard]] PitchMode pitchMode() const { return pitchMode_; }
    void setPitchMode(PitchMode mode);
    [[nodiscard]] QString pitchValue() const { return pitchValue_; }
    void setPitchValue(const QString& text);
    [[nodiscard]] QString pitchError() const { return pitchError_; }
    [[nodiscard]] bool preserveFormants() const { return transform_.preserve_formants; }
    void setPreserveFormants(bool on);

    // Processing
    [[nodiscard]] bool realtime() const { return transform_.realtime; }
    void setRealtime(bool on);
    [[nodiscard]] bool shortWindow() const { return transform_.short_window; }
    void setShortWindow(bool on);
    [[nodiscard]] bool pitchHq() const { return transform_.pitch_hq; }
    void setPitchHq(bool on);
    [[nodiscard]] bool clamp() const { return transform_.clamp; }
    void setClamp(bool on);
    [[nodiscard]] bool centreFocus() const { return centreFocus_; }
    void setCentreFocus(bool on);
    [[nodiscard]] int debugLevel() const { return static_cast<int>(transform_.debug); }
    void setDebugLevel(int level);
    [[nodiscard]] bool diagnosticTicks() const { return transform_.diagnostic_ticks; }
    void setDiagnosticTicks(bool on);

    // Output
    [[nodiscard]] Container container() const { return container_; }
    void setContainer(Container container);
    [[nodiscard]] Encoding encoding() const { return encoding_; }
    void setEncoding(Encoding encoding);
    [[nodiscard]] QString outputPath() const { return outputPath_; }
    void setOutputPath(const QString& path);
    [[nodiscard]] QString lastFolder() const { return lastFolder_; }

    // Tempo: the beat is found after the source is checked. Evening out the tempo builds a time map
    // that moves the beat onto an even grid. It needs a steady beat, and renders with the offline
    // engine whatever the real-time setting says.
    [[nodiscard]] TempoState tempoState() const { return tempoState_; }
    [[nodiscard]] const std::optional<TempoAnalysis>& tempo() const { return tempo_; }
    [[nodiscard]] QString tempoSummary() const;
    [[nodiscard]] bool steadyTempo() const { return steadyTempo_; }
    void setSteadyTempo(bool on);
    [[nodiscard]] bool steadyTempoAvailable() const;
    // Why evening out the tempo does not apply, or empty when it does.
    [[nodiscard]] QString steadyTempoNote() const;

    // Maps that came with an opened render job. They are kept and rendered as they are.
    [[nodiscard]] const Maps& maps() const { return maps_; }
    [[nodiscard]] bool hasMaps() const { return !maps_.empty(); }
    void setMaps(const Maps& maps);
    void clearMaps();
    [[nodiscard]] QString mapsSummary() const;

    // Plan
    [[nodiscard]] const std::optional<RenderPlan>& plan() const { return plan_; }
    [[nodiscard]] QString planError() const { return planError_; }
    [[nodiscard]] QString planSummary() const;
    [[nodiscard]] QStringList planWarnings() const;
    [[nodiscard]] QString outputDurationText() const;
    [[nodiscard]] QString commandPreview() const;
    // The request the current fields describe, with the source identity, or nothing if a field is invalid.
    [[nodiscard]] std::optional<RenderRequest> request() const;

    // Rendering
    [[nodiscard]] bool canExport() const;
    // Starts the render. Set replace only after the person approved replacing an existing output.
    void exportAudio(bool replace);
    void cancel();
    [[nodiscard]] bool busy() const;
    [[nodiscard]] JobState jobState() const { return jobState_; }
    [[nodiscard]] QString jobStateText() const;
    [[nodiscard]] QString phase() const { return phase_; }
    [[nodiscard]] double progress() const { return progress_; }
    [[nodiscard]] QString resultText() const { return resultText_; }
    [[nodiscard]] QString log() const { return log_; }
    [[nodiscard]] bool hasReceipt() const { return !receipt_.isEmpty(); }
    [[nodiscard]] QString lastOutput() const { return lastOutput_; }

    // Jobs, receipts and scripts. Results arrive through artifactFinished().
    void exportJob(const QString& path);
    void saveReceipt(const QString& path);
    void saveReplayScript(const QString& path);
    void openJob(const QString& path);

    // Playback. Previews play the source through the real-time engine and follow every change to the
    // settings while they play; the comparison switches between the original and the stretched sound
    // at the same point of the source.
    [[nodiscard]] bool canPreview() const;
    void previewStretched();
    void previewOriginal();
    void toggleComparison();
    void playOutput();
    void stopPlayback();
    // Moves playback, or the point the next preview starts from, to `seconds` of the playing timeline:
    // the source for previews, the output when it plays.
    void seekPlayback(double seconds);
    [[nodiscard]] Playing playing() const { return playing_; }
    [[nodiscard]] double playbackPosition() const { return playbackPosition_; }
    [[nodiscard]] double playbackDuration() const;
    [[nodiscard]] QString playbackText() const { return playbackText_; }
    // Settings for the preview stream: the current plan, or the source unchanged.
    [[nodiscard]] std::optional<StreamSettings> previewSettings(bool original) const;

    // Settings
    void loadSettings();
    void saveSettings() const;
    // One-time copy of the Jupiter AudioStretch preferences, when the Titania settings are empty.
    bool importJupiterSettings(const QString& path);

signals:
    void statusChanged();
    void sourceChanged();
    void transformChanged();
    void outputChanged();
    void mapsChanged();
    void planChanged();
    void jobChanged();
    void logChanged();
    void playbackChanged();
    void tempoChanged();
    void artifactFinished(const QString& message, bool failed);

private:
    void replan();
    void setStatus(const QString& status);
    void setJobState(JobState state);
    void appendLog(const QString& text);
    void flushProgress();
    void suggestOutput();
    [[nodiscard]] std::optional<double> parsedTime(QString* error) const;
    void writeArtifact(const QString& path, std::string text, const QString& done);
    [[nodiscard]] std::optional<RenderRequest> buildRequest(QString* steadyError) const;
    void analyzeTempo(std::uint64_t generation);
    void startPreview(bool original);
    void updatePlaybackText();

    QString status_;
    QString sourcePath_;
    SourceState sourceState_ = SourceState::empty;
    QString sourceError_;
    double sourceProgress_ = -1;
    std::optional<AudioInfo> sourceInfo_;
    std::uint64_t sourceGeneration_ = 0;

    TimeMode timeMode_ = TimeMode::tempo_change;
    QString timeValue_ = QStringLiteral("5");
    QString sourceBpm_ = QStringLiteral("120");
    QString targetBpm_ = QStringLiteral("120");
    QString timeError_;
    PitchMode pitchMode_ = PitchMode::unchanged;
    QString pitchValue_ = QStringLiteral("0");
    QString pitchError_;
    Transform transform_;
    bool centreFocus_ = false;

    Container container_ = Container::wav;
    Encoding encoding_ = Encoding::float32;
    QString outputPath_;
    bool outputSuggested_ = true;
    QString lastFolder_;

    TempoState tempoState_ = TempoState::none;
    std::optional<TempoAnalysis> tempo_;
    QString tempoError_;
    bool steadyTempo_ = false;

    Maps maps_;
    std::optional<RenderPlan> plan_;
    QString planError_;

    JobState jobState_ = JobState::idle;
    QString phase_;
    double progress_ = -1;
    QString resultText_;
    QString log_;
    QString receipt_;
    QString lastOutput_;
    std::optional<RenderRequest> lastRequest_;

    std::mutex pendingMutex_;
    QString pendingPhase_;
    double pendingProgress_ = -1;
    QString pendingLog_;
    bool flushPosted_ = false;

    Player* player_ = nullptr;
    Playing playing_ = Playing::none;
    QString playbackText_;
    double playbackPosition_ = 0;
    bool positionInOutput_ = false;  // the position is in the output's timeline
    bool stopping_ = false;
    int underruns_ = 0;
    double lastOutputDuration_ = 0;

    std::jthread source_;
    std::jthread tempoWorker_;
    std::jthread render_;
    std::jthread io_;
};

}
