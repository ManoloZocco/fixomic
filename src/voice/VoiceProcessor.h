#pragma once

#include <juce_audio_processors/juce_audio_processors.h>

#include <atomic>
#include <functional>
#include <memory>
#include <optional>
#include <thread>
#include <vector>

#include "voice/Dynamics.h"
#include "voice/Tone.h"
#include "voice/VoiceAnalysis.h"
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
    // recomputes the parameters. A setMicrophone() with another key before the result is applied
    // fails it; changing preset meanwhile is fine. Loading a state (setStateInformation) ends it.
    void startLearn();
    // Stops a Learn in progress (nothing is stored), or dismisses a finished one's result (the
    // measures stay, undoLearn() is no longer possible). Back to idle either way.
    void cancelLearn();
    // After a successful Learn: puts back the preset, offsets and measures it replaced and, unless
    // setMicrophone() has changed them since, the microphone and volume the parameters were computed
    // for, so the parameters are exactly the ones from before. Back to idle.
    void undoLearn();
    LearnStatus learnStatus() const;
    // From waitingForAudio to analyzing: the engine must keep the microphone open.
    bool isLearning() const;
    // Why no audio may reach this plugin, as the app knows it (the engine's state, in the panel's
    // Italian words; "" for nothing known). If Learn gives up waiting for audio, its message says it
    // (learnNoAudioMessage). The app sets it while a Learn runs; startLearn() clears it.
    void setNoAudioReason(const juce::String& reason);

    // Tests: the clock the timeouts use (seconds, monotonic); the timer's work done on demand (with
    // waitForAnalysis, a running analysis is waited for and applied in the same call); shorter
    // parts for the next startLearn() (a small buffer is freed fast enough under AddressSanitizer
    // for a write after the free to be caught); whether the timer runs.
    void setClockForTesting(std::function<double()> nowSeconds);
    void pumpLearnForTesting(bool waitForAnalysis = true);
    void setLearnSecondsForTesting(double silenceSeconds, double speechSeconds);
    bool isLearnTimerRunningForTesting() const { return learnTimer_.isTimerRunning(); }
    // Tests, on the thread that calls processBlock(): how many times it has handed a module its
    // parameters (each time recomputes that module's coefficients).
    int moduleParameterUpdatesForTesting() const { return moduleParameterUpdates_; }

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
    void resetNonFiniteModules() noexcept; // audio thread, at the end of every block
    // Recomputes the settings from the preset, measures and volume, and writes the parameters.
    void recompute();
    void notifyStateChanged(); // to the host: a change of state that is not a parameter
    const Measures* measuresFor(const MicKey&) const; // stateLock_ held

    void captureInput(const float* input, int n) noexcept; // audio thread
    std::unique_ptr<Capture> withdrawCapture();           // the audio thread no longer sees it
    void stopAnalysis();                                  // joins, discards the outcome
    void stopLearn(LearnPhase phase, const juce::String& message);
    void updateLearn(bool waitForAnalysis);
    void startAnalysis();
    void applyLearn(const LearnOutcome& outcome);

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
    Gate gate_;
    Equalizer eq_;
    Compressor comp_;
    DeEsser ess_;
    PeakLimiter lim_;
    // The plugin input's level per sample, as the gate's detector hears it: the de-esser's activity
    // (it does not de-ess what is under the gate's close threshold). Sized by prepareModules() to
    // the announced block; a longer block is processed in pieces of this size.
    std::vector<float> inputLevelDb_;
    // What each module was last handed (valid once settingsApplied_); prepareModules() clears the flag.
    VoiceSettings appliedSettings_;
    bool settingsApplied_ = false;
    int moduleParameterUpdates_ = 0;
    std::atomic<float> inputDb_{-200.0f};
    std::atomic<float> outputDb_{-200.0f};
    std::atomic<double> sampleRate_{48000.0};

    // "Impara". The audio thread sees only the atomics; everything else is the message thread's.
    std::atomic<Capture*> capture_{nullptr};      // published by startLearn()
    std::atomic<Capture*> captureInUse_{nullptr}; // hazard pointer set by processBlock()
    std::atomic<float> learnLevelDb_{-200.0f};
    std::unique_ptr<Capture> captureOwner_;       // owns what capture_ points to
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
    int learnLastWritten_ = 0;
    double learnLastProgress_ = 0.0; // clock time of the last new audio (or of the start)
    std::function<double()> clock_;
    juce::TimedCallback learnTimer_{[this] { updateLearn(false); }};

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(VoiceProcessor)
};

} // namespace fixomic::voice
