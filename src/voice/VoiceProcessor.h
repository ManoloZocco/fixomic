#pragma once

#include <juce_audio_processors/juce_audio_processors.h>

#include <atomic>
#include <functional>
#include <memory>
#include <optional>
#include <thread>
#include <vector>

#include "voice/VoiceAnalysis.h"
#include "voice/VoiceCore.h"
#include "voice/VoiceSettings.h"

namespace fixomic::voice {

// Identifies a microphone input: the device UID and the channel of it that is used.
struct MicKey {
    juce::String uid;
    int channel = 0;
    bool operator==(const MicKey&) const = default;
};

// "Impara": how long each part lasts, and how long Learn waits for audio before giving up.
inline constexpr double kLearnSilenceSeconds = 3.0, kLearnSpeechSeconds = 10.0, kLearnAudioTimeoutSeconds = 5.0;

enum class LearnPhase { idle, waitingForAudio, silence, speech, analyzing, done, failed };

struct LearnStatus {
    LearnPhase phase = LearnPhase::idle;
    float progress = 0.0f;           // 0..1 within the current phase (1 once done)
    float levelDb = -200.0f;         // input level of the latest block while capturing, dBFS RMS
    juce::String message;            // why it failed, in Italian, for the user
    std::vector<juce::String> notes; // what it found, once done
};

// "Prova la tua voce": the longest recording (the buffer is full then and it stops by itself) and the
// shortest one that is kept.
inline constexpr double kMaxRecordingSeconds = 30.0, kMinRecordingSeconds = 1.0;

// What the user recorded: this plugin's input before any processing, mono. Held in memory only.
struct Recording {
    std::vector<float> samples;
    double sampleRate = 48000.0;
};

enum class RecordPhase { idle, waitingForAudio, recording, failed };

struct RecordStatus {
    RecordPhase phase = RecordPhase::idle;
    double seconds = 0.0;    // recorded so far, as of the last tick of the timer
    float levelDb = -200.0f; // input level of the latest block while recording, dBFS RMS
    juce::String message;    // why it failed, in Italian, for the user
};

// "fixomic Voce": gate, equalizer, compressor, de-esser and peak limiter in one mono plugin the
// PluginChain hosts like any other. The user-facing parameters are the ones of paramSpecs(); a
// preset and the measures learned for the current microphone decide their values, and whatever the
// user then moves is kept as an offset from those (see VoiceSettings.h).
//
// Threading
//  - processBlock() is the audio thread: it reads the parameters (atomics), never allocates,
//    locks, logs or throws. It takes non-finite input samples as silence and limits the others to
//    +-kMaxSampleMagnitude; a module whose state still went non-finite is reset at the end of the
//    block.
//  - Everything else is the message thread's, except the parameter listener, which only records
//    offsets (under a lock) and so tolerates being called from any thread. It is not real-time
//    safe (it locks and may allocate): a host that changed parameters from inside its audio
//    callback would lock there. fixomic's writers are the editor and state loads.
//  - The reference returned by parameters() lives as long as the processor.
//  - "Impara" (Learn) is the message thread's too. processBlock() copies its input into a buffer
//    that startLearn() allocates and publishes through an atomic pointer; the audio thread announces
//    the buffer it is writing with a hazard pointer (as PluginChain does with its snapshots), and the
//    buffer is freed only once that hazard no longer points to it. A juce::TimedCallback (50 ms,
//    only while learning) moves the phases on, gives up after kLearnAudioTimeoutSeconds without new
//    audio and, once the buffer is full, runs analyzeLearn() on a std::thread; the result is applied
//    on the message thread. The destructor joins that thread (the analysis is bounded: ~0.1 s of
//    CPU for 13 s of audio).
//  - "Prova la tua voce" (the free recording) uses the same machinery: startRecording() publishes a
//    buffer of kMaxRecordingSeconds the same way, under the same hazard pointer, and the same timer
//    moves it on (progress, level, stop when the buffer is full, give up after
//    kLearnAudioTimeoutSeconds without new audio). There is one buffer, so a Learn and a recording
//    never run together. When it ends, the samples written are copied (on the message thread) into a
//    new Recording that recording() returns, if there are enough of them and they are not digital
//    silence. A successful Learn leaves its reading as the recording the same way. A recording lives
//    in memory only: never on disk, never in the saved state.
//  - A change of state that is not a parameter (setPreset(), a recompute in setMicrophone(), a Learn
//    applied or undone) calls updateHostDisplay() with nonParameterStateChanged, on the message
//    thread: PluginChain saves the configuration on it.
//
// Latency: the gate's look-ahead (2 ms) plus the limiter's (1 ms), whether the modules are on or off.
//
// The de-esser's activity floor is the gate's close threshold, a level at the plugin's input: it is
// compared with the gate detector's level of the same input, not with the de-esser's own input,
// which the gate, equalizer and compressor makeup have already changed.
class VoiceProcessor final : public juce::AudioPluginInstance, private juce::AudioProcessorValueTreeState::Listener {
public:
    VoiceProcessor();
    ~VoiceProcessor() override;

    // ---- identity ----------------------------------------------------------------------------

    static juce::PluginDescription description();
    static bool isVoice(const juce::PluginDescription&);

    // The editor the app provides (the UI is not part of fixomic_core). Without one, createEditor()
    // returns a juce::GenericAudioProcessorEditor. Pass nullptr to remove the factory.
    using EditorFactory = juce::AudioProcessorEditor* (*)(VoiceProcessor&);
    static void setEditorFactory(EditorFactory);

    // ---- microphone and measures (message thread) --------------------------------------------

    // Tells the processor which microphone it listens to and, if the device reports one, the input
    // volume in dB. Idempotent: settings are recomputed only when the key changes or the volume
    // appears, disappears or moves by more than 0.5 dB from the one the settings were computed for.
    void setMicrophone(const MicKey& key, const juce::String& name, std::optional<float> volumeDb);
    // A copy of the measures learned for the current microphone, if there are any.
    std::optional<Measures> currentMeasures() const;
    juce::String currentMicName() const;

    // ---- preset and offsets (message thread) -------------------------------------------------

    PresetId preset() const;
    // Chooses a preset and drops every user offset.
    void setPreset(PresetId);
    // True while the user has moved a parameter away from what the preset and measures compute.
    bool isModified() const;
    // "Chiara in chiamata" or "Chiara in chiamata (modificato)".
    juce::String chainSummary() const;

    juce::AudioProcessorValueTreeState& parameters() { return parameters_; }

    // ---- "Impara" (message thread) -----------------------------------------------------------

    // Starts listening: kLearnSilenceSeconds of room noise, then kLearnSpeechSeconds of reading,
    // taken from this plugin's input before any processing. Starts over if a Learn is already
    // running, and forgets the undo of an earlier one. The result is stored for the microphone in
    // use now (if none was named yet, for the unnamed MicKey{}) with the input volume last given to
    // setMicrophone(); it replaces that microphone's measures, clears the user's offsets and
    // recomputes the parameters. Its reading (the samples after the room noise, at Learn's sample
    // rate) becomes recording(). A setMicrophone() with another key before the result is applied
    // fails it; changing preset meanwhile is fine. Loading a state (setStateInformation) ends it.
    // A recording in progress is dropped (nothing of it is kept); the earlier one stays.
    void startLearn();
    // Stops a Learn in progress (nothing is stored), or dismisses a finished one's result (the
    // measures stay, undoLearn() is no longer possible). Back to idle either way.
    void cancelLearn();
    // After a successful Learn: puts back the preset, offsets and measures it replaced and, unless
    // setMicrophone() has changed them since, the microphone and volume the parameters were computed
    // for, so the parameters are exactly the ones from before. Back to idle. The recording stays.
    void undoLearn();
    LearnStatus learnStatus() const;
    // From waitingForAudio to analyzing: the engine must keep the microphone open.
    bool isLearning() const;
    // Why no audio may reach this plugin, as the app knows it (the engine's state, in the panel's
    // Italian words; "" for nothing known). If Learn or a recording gives up waiting for audio, its
    // message says it (learnNoAudioMessage). The app sets it while one runs; startLearn() and
    // startRecording() clear it.
    void setNoAudioReason(const juce::String& reason);
    // Whether a Learn or a recording holds the capture: the engine must keep the microphone open.
    bool isCapturing() const { return isLearning() || isRecording(); }

    // ---- "Prova la tua voce" (message thread) ------------------------------------------------

    // Starts recording this plugin's input, before any processing, for at most kMaxRecordingSeconds.
    // No effect while a Learn captures or analyses; a recording already running starts over (what it
    // had is dropped, the recording kept before stays). The recording ends by itself when the buffer
    // is full, or when no new audio has come for kLearnAudioTimeoutSeconds (what it had is kept if it
    // is enough, see below).
    void startRecording();
    // Ends a recording in progress. It is kept (replacing the earlier one) if it lasts at least
    // kMinRecordingSeconds and is not all under -120 dBFS; otherwise it fails with a message in
    // recordStatus() and the earlier recording stays. Nothing for a recording not in progress.
    void stopRecording();
    RecordStatus recordStatus() const;
    // From waitingForAudio to recording: the engine must keep the microphone open.
    bool isRecording() const;
    // The last recording kept, or nullptr. Whoever holds the pointer keeps those samples, whatever
    // happens to the processor's recording meanwhile. Message thread.
    std::shared_ptr<const Recording> recording() const;
    // Why this plugin gets no audio from the chain (bypassed in it, or with the whole panel), as the
    // app knows it, in the panel's Italian words; "" while it does. The app sets it at every tick and
    // the window says it instead of offering to record. The processor does not use it. Message thread.
    void setInactiveReason(const juce::String& reason);
    juce::String inactiveReason() const;

    // Tests: the clock the timeouts use (seconds, monotonic); the timer's work done on demand (with
    // waitForAnalysis, a running analysis is waited for and applied in the same call); shorter
    // parts for the next startLearn() (a small buffer is freed fast enough under AddressSanitizer
    // for a write after the free to be caught); whether the timer runs.
    void setClockForTesting(std::function<double()> nowSeconds);
    void pumpLearnForTesting(bool waitForAnalysis = true);
    void setLearnSecondsForTesting(double silenceSeconds, double speechSeconds);
    // Likewise for the next startRecording(): a shorter longest recording.
    void setRecordingSecondsForTesting(double maxSeconds) { recordMaxSeconds_ = maxSeconds; }
    bool isLearnTimerRunningForTesting() const { return learnTimer_.isTimerRunning(); }
    // Tests, on the thread that calls processBlock(): how many times it has handed a module its
    // parameters (each time recomputes that module's coefficients).
    int moduleParameterUpdatesForTesting() const { return core_.parameterUpdates(); }

    // ---- settings (any thread) ---------------------------------------------------------------

    // The parameters as processBlock() reads them now, from the atomics. A VoiceCore given them
    // processes a block the way processBlock() does.
    VoiceSettings currentSettings() const noexcept;

    // ---- meters (any thread) -----------------------------------------------------------------

    struct Meters {
        float gateDb;   // gain the gate applies now, <= 0
        bool gateOpen;
        float compDb;   // gain reduction of the last block, <= 0
        float essDb;
        float limDb;
        float inputDb;  // peak of the last block, dBFS (-200 for silence)
        float outputDb;
    };
    Meters meters() const noexcept;

    // ---- juce::AudioPluginInstance -----------------------------------------------------------

    void fillInPluginDescription(juce::PluginDescription&) const override;
    const juce::String getName() const override;
    void prepareToPlay(double sampleRate, int maximumExpectedSamplesPerBlock) override;
    void releaseResources() override {}
    void processBlock(juce::AudioBuffer<float>&, juce::MidiBuffer&) override;
    using juce::AudioPluginInstance::processBlock;
    double getTailLengthSeconds() const override { return 0.0; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram(int) override {}
    const juce::String getProgramName(int) override;
    void changeProgramName(int, const juce::String&) override {}
    void getStateInformation(juce::MemoryBlock&) override;
    void setStateInformation(const void* data, int sizeInBytes) override;

protected:
    bool isBusesLayoutSupported(const BusesLayout&) const override;

private:
    struct MicMeasures {
        MicKey key;
        juce::String name;
        Measures measures;
    };

    // Input captured for Learn. Only the audio thread writes samples and `written`, until the
    // buffer is full or withdrawn.
    struct Capture {
        explicit Capture(int count) : samples(static_cast<size_t>(count), 0.0f) {}
        std::vector<float> samples;
        std::atomic<int> written{0};
    };
    // An analysis running on its own thread; `outcome` is read after join().
    struct Analysis {
        std::unique_ptr<Capture> capture;
        int silenceSamples = 0;
        double sampleRate = 48000.0;
        LearnOutcome outcome;
        std::atomic<bool> finished{false};
        std::thread thread;
    };
    // What a successful Learn replaced, and the microphone and volume the settings were computed for
    // before and after it.
    struct Undo {
        PresetId preset;
        Overrides overrides;
        std::vector<MicMeasures> measures;
        std::optional<MicKey> keyBefore;
        std::optional<float> volumeDbBefore;
        std::optional<MicKey> keyAfter;
        std::optional<float> volumeDbAfter;
    };

    static BusesProperties monoBuses();
    void parameterChanged(const juce::String& parameterId, float newValue) override;
    void prepareModules(double sampleRate, int maxBlock);
    // Recomputes the settings from the preset, measures and volume, and writes the parameters.
    void recompute();
    void notifyStateChanged(); // to the host: a change of state that is not a parameter
    const Measures* measuresFor(const MicKey&) const; // stateLock_ held

    void captureInput(const float* input, int n) noexcept; // audio thread
    std::unique_ptr<Capture> withdrawCapture();           // the audio thread no longer sees it
    // Learn's and a recording's way in: a buffer of `total` samples is published to the audio thread
    // (any one still owned is withdrawn first), the level and progress start over, the timer runs.
    void beginCapture(int total);
    // The timer's look at the buffer, with `written` samples in it: remembers when new audio last
    // came, and says whether none has for kLearnAudioTimeoutSeconds.
    bool captureStalled(int written, double now);
    void stopAnalysis();                                  // joins, discards the outcome
    void stopLearn(LearnPhase phase, const juce::String& message);
    void updateLearn(bool waitForAnalysis);
    void startAnalysis();
    void applyLearn(const LearnOutcome& outcome, std::shared_ptr<const Recording> reading);

    void cancelRecording();                  // drops one in progress and any failure: keeps nothing
    void updateRecording();                  // the timer's work while recording
    void finishRecording(bool audioStopped); // keeps what was heard if it is enough, or fails

    // Parameters: one per paramSpecs() entry, in that order.
    juce::AudioProcessorValueTreeState parameters_;
    std::vector<juce::String> ids_;
    std::vector<juce::RangedAudioParameter*> parameterObjects_;
    std::vector<std::atomic<float>*> rawValues_;

    // Message-thread model, guarded by stateLock_ (the parameter listener may run anywhere).
    mutable juce::CriticalSection stateLock_;
    PresetId preset_ = PresetId::clearCall;
    Overrides overrides_;
    VoiceSettings computed_;
    std::vector<MicMeasures> measures_;
    std::optional<MicKey> currentKey_;
    juce::String currentName_;
    std::optional<float> currentVolumeDb_;
    std::optional<float> receivedVolumeDb_; // the last volume setMicrophone() was given
    std::atomic<bool> applying_{false}; // recompute() is writing the parameters: no offsets then

    // Audio thread.
    VoiceCore core_;
    std::atomic<float> inputDb_{-200.0f};
    std::atomic<float> outputDb_{-200.0f};
    std::atomic<double> sampleRate_{48000.0};

    // "Impara" and "Prova la tua voce". The audio thread sees only the atomics; everything else is
    // the message thread's.
    std::atomic<Capture*> capture_{nullptr};      // published by startLearn() or startRecording()
    std::atomic<Capture*> captureInUse_{nullptr}; // hazard pointer set by processBlock()
    std::atomic<float> learnLevelDb_{-200.0f};
    std::unique_ptr<Capture> captureOwner_;       // owns what capture_ points to: a recording's while isRecording()
    std::unique_ptr<Analysis> analysis_;
    std::optional<Undo> undo_;
    LearnStatus learn_;
    MicKey learnKey_;
    juce::String learnName_;
    std::optional<float> learnVolumeDb_;
    juce::String noAudioReason_;
    double learnSilenceSeconds_ = kLearnSilenceSeconds;
    double learnSpeechSeconds_ = kLearnSpeechSeconds;
    double learnSampleRate_ = 48000.0;
    int learnSilenceSamples_ = 0;
    int learnLastWritten_ = 0;       // samples written when the timer last looked (Learn's or a recording's)
    double learnLastProgress_ = 0.0; // clock time of the last new audio (or of the start)
    std::function<double()> clock_;
    juce::TimedCallback learnTimer_{[this] { updateLearn(false); }}; // while a Learn or a recording captures

    // The recording.
    RecordStatus record_;
    std::shared_ptr<const Recording> recording_;
    double recordSampleRate_ = 48000.0;
    double recordMaxSeconds_ = kMaxRecordingSeconds;
    juce::String inactiveReason_;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(VoiceProcessor)
};

} // namespace fixomic::voice
