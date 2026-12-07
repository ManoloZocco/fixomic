#pragma once

#include <juce_audio_processors/juce_audio_processors.h>

#include <atomic>
#include <optional>
#include <vector>

#include "voice/Dynamics.h"
#include "voice/Tone.h"
#include "voice/VoiceSettings.h"

namespace fixomic::voice {

// Identifies a microphone input: the device UID and the channel of it that is used.
struct MicKey {
    juce::String uid;
    int channel = 0;
    bool operator==(const MicKey&) const = default;
};

// "fixomic Voce": gate, equalizer, compressor, de-esser and peak limiter in one mono plugin the
// PluginChain hosts like any other. The user-facing parameters are the ones of paramSpecs(); a
// preset and the measures learned for the current microphone decide their values, and whatever the
// user then moves is kept as an offset from those (see VoiceSettings.h).
//
// Threading
//  - processBlock() is the audio thread: it reads the parameters (atomics), never allocates,
//    locks, logs or throws.
//  - Everything else is the message thread's, except the parameter listener, which only records
//    offsets (under a lock) and so tolerates being called from any thread. It is not real-time
//    safe (it locks and may allocate): a host that changed parameters from inside its audio
//    callback would lock there. fixomic's writers are the editor and state loads.
//  - The reference returned by parameters() lives as long as the processor.
//
// Latency: the gate's look-ahead (2 ms) plus the limiter's (1 ms), whether the modules are on or off.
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

    static BusesProperties monoBuses();
    void parameterChanged(const juce::String& parameterId, float newValue) override;
    void prepareModules(double sampleRate);
    // Recomputes the settings from the preset, measures and volume, and writes the parameters.
    void recompute();
    const Measures* measuresFor(const MicKey&) const; // stateLock_ held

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
    std::atomic<bool> applying_{false}; // recompute() is writing the parameters: no offsets then

    // Audio thread.
    Gate gate_;
    Equalizer eq_;
    Compressor comp_;
    DeEsser ess_;
    PeakLimiter lim_;
    std::atomic<float> inputDb_{-200.0f};
    std::atomic<float> outputDb_{-200.0f};

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(VoiceProcessor)
};

} // namespace fixomic::voice
