#include "voice/VoiceProcessor.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <system_error>

namespace fixomic::voice {

namespace {

constexpr double kDefaultSampleRate = 48000.0;
constexpr int kDefaultBlock = 512; // before prepareToPlay(), or for a host that announces none
constexpr int kStateVersion = 1;
constexpr float kVolumeChangeDb = 0.5f; // a smaller input volume change does not recompute
constexpr double kMaxTimeMs = 9.0e18;    // a saved time beyond this does not fit juce::Time's int64
constexpr int kLearnTimerMs = 50;

juce::String micChangedMessage() {
    return juce::String::fromUTF8("Il microfono è cambiato durante «Impara»: riprova.");
}

juce::String recordingTooShortMessage() {
    return juce::String::fromUTF8("Registrazione troppo breve: almeno 1 secondo");
}

double steadyClockSeconds() {
    return juce::Time::getMillisecondCounterHiRes() * 0.001;
}

std::atomic<VoiceProcessor::EditorFactory>& editorFactory() {
    static std::atomic<VoiceProcessor::EditorFactory> factory{nullptr};
    return factory;
}

juce::AudioProcessorValueTreeState::ParameterLayout makeLayout() {
    juce::AudioProcessorValueTreeState::ParameterLayout layout;
    const VoiceSettings defaults = computeSettings(PresetId::clearCall, nullptr, std::nullopt);
    for (const auto& spec : paramSpecs()) {
        const juce::ParameterID id{spec.id, 1};
        const float value = getValue(defaults, spec.id);
        if (spec.isBool) {
            layout.add(std::make_unique<juce::AudioParameterBool>(id, spec.name, value >= 0.5f));
        } else {
            layout.add(std::make_unique<juce::AudioParameterFloat>(
                id, spec.name, juce::NormalisableRange<float>(spec.min, spec.max, spec.step), value));
        }
    }
    return layout;
}

// ---- state parsing ---------------------------------------------------------------------------------

// A finite number in the attribute, or nothing: "nan", "inf", text and a missing attribute all fail
// (juce::String::getDoubleValue would turn some of them into 0 or into a non-finite value).
std::optional<double> numberAttribute(const juce::XmlElement& element, const char* name) {
    if (!element.hasAttribute(name)) return std::nullopt;
    const juce::String text = element.getStringAttribute(name).trim();
    if (text.isEmpty() || !text.containsOnly("0123456789+-.eE") || !text.containsAnyOf("0123456789")) {
        return std::nullopt;
    }
    const double value = text.getDoubleValue();
    if (!std::isfinite(value)) return std::nullopt;
    return value;
}

std::optional<float> floatAttribute(const juce::XmlElement& element, const char* name) {
    const auto value = numberAttribute(element, name);
    if (!value.has_value()) return std::nullopt;
    const auto narrowed = static_cast<float>(*value);
    if (!std::isfinite(narrowed)) return std::nullopt;
    return narrowed;
}

// One <Mic> entry, or nothing if any of its numbers is missing or not finite.
template <typename Entry>
std::optional<Entry> parseMic(const juce::XmlElement& e) {
    if (!e.hasAttribute("uid")) return std::nullopt;
    Entry entry;
    entry.key.uid = e.getStringAttribute("uid");
    entry.name = e.getStringAttribute("name");

    const auto channel = numberAttribute(e, "channel");
    const auto time = numberAttribute(e, "time");
    if (!channel || !time || std::floor(*channel) != *channel || std::abs(*channel) > 1.0e6) return std::nullopt;
    if (std::abs(*time) > kMaxTimeMs) return std::nullopt; // would not fit the int64 milliseconds
    entry.key.channel = static_cast<int>(*channel);
    entry.measures.when = juce::Time(static_cast<juce::int64>(*time));

    struct Field {
        const char* name;
        float Measures::*member;
    };
    for (const Field field : {Field{"noise", &Measures::noiseDb}, Field{"speech", &Measures::speechDb},
                              Field{"peak", &Measures::peakDb}, Field{"sib", &Measures::sibilanceDb},
                              Field{"sibFrac", &Measures::sibilantFraction}, Field{"body", &Measures::bodyDevDb},
                              Field{"mud", &Measures::mudDevDb}, Field{"presence", &Measures::presenceDevDb},
                              Field{"air", &Measures::airDevDb}, Field{"speechSeconds", &Measures::speechSeconds}}) {
        const auto value = floatAttribute(e, field.name);
        if (!value) return std::nullopt;
        entry.measures.*field.member = *value;
    }
    if (e.hasAttribute("volumeDb")) {
        const auto volume = floatAttribute(e, "volumeDb");
        if (!volume) return std::nullopt;
        entry.measures.inputVolumeDb = *volume;
    }
    return entry;
}

} // namespace

// ---- identity ------------------------------------------------------------------------------------

juce::PluginDescription VoiceProcessor::description() {
    juce::PluginDescription d;
    d.name = d.descriptiveName = "fixomic Voce";
    d.pluginFormatName = "fixomic";
    d.category = "Fx";
    d.manufacturerName = "fixomic";
    d.version = "1.0";
    d.fileOrIdentifier = "fixomic:voce";
    d.uniqueId = d.deprecatedUid = 0x66786d76;
    d.isInstrument = false;
    d.numInputChannels = 1;
    d.numOutputChannels = 1;
    return d;
}

bool VoiceProcessor::isVoice(const juce::PluginDescription& d) {
    return d.pluginFormatName == "fixomic" && d.fileOrIdentifier == "fixomic:voce";
}

void VoiceProcessor::setEditorFactory(EditorFactory factory) {
    editorFactory().store(factory);
}

void VoiceProcessor::fillInPluginDescription(juce::PluginDescription& d) const {
    d = description();
}

const juce::String VoiceProcessor::getName() const {
    return "fixomic Voce";
}

const juce::String VoiceProcessor::getProgramName(int) {
    return getName();
}

juce::AudioProcessorEditor* VoiceProcessor::createEditor() {
    if (const auto factory = editorFactory().load()) return factory(*this);
    return new juce::GenericAudioProcessorEditor(*this);
}

bool VoiceProcessor::isBusesLayoutSupported(const BusesLayout& layout) const {
    return layout.getMainInputChannelSet() == juce::AudioChannelSet::mono() &&
           layout.getMainOutputChannelSet() == juce::AudioChannelSet::mono();
}

// ---- construction --------------------------------------------------------------------------------

VoiceProcessor::BusesProperties VoiceProcessor::monoBuses() {
    return BusesProperties()
        .withInput("Input", juce::AudioChannelSet::mono())
        .withOutput("Output", juce::AudioChannelSet::mono());
}

VoiceProcessor::VoiceProcessor()
    : juce::AudioPluginInstance(monoBuses()),
      parameters_(*this, nullptr, "FixomicVoce", makeLayout()),
      clock_(steadyClockSeconds) {
    for (const auto& spec : paramSpecs()) {
        ids_.emplace_back(spec.id);
        parameterObjects_.push_back(parameters_.getParameter(spec.id));
        rawValues_.push_back(parameters_.getRawParameterValue(spec.id));
        jassert(parameterObjects_.back() != nullptr && rawValues_.back() != nullptr);
    }
    computed_ = computeSettings(preset_, nullptr, std::nullopt);

    // Usable before prepareToPlay() (and at 48 kHz, the only rate in production).
    prepareModules(kDefaultSampleRate, kDefaultBlock);
    for (const auto& id : ids_) parameters_.addParameterListener(id, this);
}

VoiceProcessor::~VoiceProcessor() {
    // The host no longer calls processBlock(): the capture buffer is free to go. The analysis is
    // bounded, so joining it is a short wait at worst.
    learnTimer_.stopTimer();
    withdrawCapture().reset();
    stopAnalysis();
    for (const auto& id : ids_) parameters_.removeParameterListener(id, this);
}

void VoiceProcessor::prepareModules(double sampleRate, int maxBlock) {
    setLatencySamples(core_.prepare(sampleRate, maxBlock > 0 ? maxBlock : kDefaultBlock));
    sampleRate_.store(sampleRate);
}

void VoiceProcessor::prepareToPlay(double sampleRate, int maximumExpectedSamplesPerBlock) {
    prepareModules(sampleRate > 0.0 ? sampleRate : kDefaultSampleRate, maximumExpectedSamplesPerBlock);
}

// ---- audio ---------------------------------------------------------------------------------------

namespace {

float peakOf(const float* samples, int n) noexcept {
    float peak = 0.0f;
    for (int i = 0; i < n; ++i) {
        const float magnitude = std::abs(samples[i]);
        if (magnitude > peak) peak = magnitude; // NaN never wins
    }
    return std::min(peak, 1.0e6f);              // keeps an infinite input a finite meter value
}

} // namespace

VoiceSettings VoiceProcessor::currentSettings() const noexcept {
    VoiceSettings settings;
    for (size_t i = 0; i < rawValues_.size(); ++i) setValueAt(settings, i, rawValues_[i]->load(std::memory_order_relaxed));
    return settings;
}

void VoiceProcessor::processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) {
    juce::ScopedNoDenormals noDenormals;

    const int n = buffer.getNumSamples();
    const int channels = buffer.getNumChannels();
    if (n <= 0 || channels <= 0) return;

    float* io = buffer.getWritePointer(0);
    inputDb_.store(gainToDb(peakOf(io, n)), std::memory_order_relaxed);
    if (capture_.load(std::memory_order_relaxed) != nullptr) captureInput(io, n); // raw: analyzeLearn cleans it
    core_.process(io, n, currentSettings());
    outputDb_.store(gainToDb(peakOf(io, n)), std::memory_order_relaxed);

    for (int channel = 1; channel < channels; ++channel) {
        std::memcpy(buffer.getWritePointer(channel), io, static_cast<size_t>(n) * sizeof(float));
    }
}

VoiceProcessor::Meters VoiceProcessor::meters() const noexcept {
    return Meters{core_.gateDb(),
                  core_.gateOpen(),
                  core_.compDb(),
                  core_.essDb(),
                  core_.limDb(),
                  inputDb_.load(std::memory_order_relaxed),
                  outputDb_.load(std::memory_order_relaxed)};
}

// ---- preset, microphone, offsets -----------------------------------------------------------------

PresetId VoiceProcessor::preset() const {
    const juce::ScopedLock lock(stateLock_);
    return preset_;
}

void VoiceProcessor::setPreset(PresetId id) {
    {
        const juce::ScopedLock lock(stateLock_);
        preset_ = id;
        overrides_.clear();
    }
    recompute();
    notifyStateChanged();
}

bool VoiceProcessor::isModified() const {
    const juce::ScopedLock lock(stateLock_);
    return !overrides_.empty();
}

juce::String VoiceProcessor::chainSummary() const {
    const juce::ScopedLock lock(stateLock_);
    auto summary = presetName(preset_);
    if (!overrides_.empty()) summary += juce::String::fromUTF8(" (modificato)");
    return summary;
}

const Measures* VoiceProcessor::measuresFor(const MicKey& key) const {
    for (const auto& entry : measures_) {
        if (entry.key == key) return &entry.measures;
    }
    return nullptr;
}

std::optional<Measures> VoiceProcessor::currentMeasures() const {
    const juce::ScopedLock lock(stateLock_);
    const Measures* measures = currentKey_.has_value() ? measuresFor(*currentKey_) : nullptr;
    if (measures == nullptr) return std::nullopt;
    return *measures;
}

juce::String VoiceProcessor::currentMicName() const {
    const juce::ScopedLock lock(stateLock_);
    return currentName_;
}

void VoiceProcessor::setMicrophone(const MicKey& key, const juce::String& name, std::optional<float> volumeDb) {
    if (volumeDb.has_value() && !std::isfinite(*volumeDb)) volumeDb.reset();

    // What Learn has heard so far came from another microphone: its measures would be wrong here.
    if (isLearning() && !(key == learnKey_)) stopLearn(LearnPhase::failed, micChangedMessage());

    bool changed = false;
    {
        const juce::ScopedLock lock(stateLock_);
        currentName_ = name;
        receivedVolumeDb_ = volumeDb;
        const bool keyChanged = !currentKey_.has_value() || !(*currentKey_ == key);
        const bool volumeChanged =
            volumeDb.has_value() != currentVolumeDb_.has_value() ||
            (volumeDb.has_value() && std::abs(*volumeDb - *currentVolumeDb_) > kVolumeChangeDb);
        changed = keyChanged || volumeChanged;
        if (changed) {
            currentKey_ = key;
            currentVolumeDb_ = volumeDb; // the volume the settings are computed for
        }
    }
    if (changed) {
        recompute();
        notifyStateChanged();
    }
}

void VoiceProcessor::notifyStateChanged() {
    updateHostDisplay(ChangeDetails().withNonParameterStateChanged(true));
}

void VoiceProcessor::recompute() {
    VoiceSettings target;
    {
        const juce::ScopedLock lock(stateLock_);
        computed_ = computeSettings(preset_, currentKey_.has_value() ? measuresFor(*currentKey_) : nullptr,
                                    currentVolumeDb_);
        target = applyOverrides(computed_, overrides_);
    }

    applying_.store(true);
    for (size_t i = 0; i < ids_.size(); ++i) {
        auto* parameter = parameterObjects_[i];
        // The value the parameter will really hold (its step snaps it); skip what is already there.
        const float wanted = parameter->convertTo0to1(parameter->convertFrom0to1(
            parameter->convertTo0to1(getValueAt(target, i))));
        if (std::abs(parameter->getValue() - wanted) > 1.0e-7f) parameter->setValueNotifyingHost(wanted);
    }
    applying_.store(false);
}

void VoiceProcessor::parameterChanged(const juce::String& parameterId, float newValue) {
    if (applying_.load()) return; // our own write: it is the computed value, not an edit
    const ParamSpec* spec = findParamSpec(parameterId);
    if (spec == nullptr || !std::isfinite(newValue)) return;

    const juce::ScopedLock lock(stateLock_);
    const float offset = newValue - getValue(computed_, parameterId);
    // Within half a step of the computed value the edit is no different from it (a step snaps the
    // parameter): no offset.
    if (std::abs(offset) <= 0.5f * spec->step + 1.0e-4f) {
        overrides_.erase(parameterId);
    } else {
        overrides_[parameterId] = offset;
    }
}

// ---- state ---------------------------------------------------------------------------------------

void VoiceProcessor::getStateInformation(juce::MemoryBlock& destination) {
    juce::XmlElement root("FixomicVoce");
    {
        const juce::ScopedLock lock(stateLock_);
        root.setAttribute("version", kStateVersion);
        root.setAttribute("preset", presetKey(preset_));

        auto* overrides = root.createNewChildElement("Overrides");
        for (const auto& [id, offset] : overrides_) {
            auto* o = overrides->createNewChildElement("O");
            o->setAttribute("id", id);
            o->setAttribute("d", static_cast<double>(offset));
        }

        auto* measures = root.createNewChildElement("Measures");
        for (const auto& entry : measures_) {
            const Measures& m = entry.measures;
            auto* mic = measures->createNewChildElement("Mic");
            mic->setAttribute("uid", entry.key.uid);
            mic->setAttribute("channel", entry.key.channel);
            mic->setAttribute("name", entry.name);
            mic->setAttribute("time", juce::String(m.when.toMilliseconds()));
            mic->setAttribute("noise", static_cast<double>(m.noiseDb));
            mic->setAttribute("speech", static_cast<double>(m.speechDb));
            mic->setAttribute("peak", static_cast<double>(m.peakDb));
            mic->setAttribute("sib", static_cast<double>(m.sibilanceDb));
            mic->setAttribute("sibFrac", static_cast<double>(m.sibilantFraction));
            mic->setAttribute("body", static_cast<double>(m.bodyDevDb));
            mic->setAttribute("mud", static_cast<double>(m.mudDevDb));
            mic->setAttribute("presence", static_cast<double>(m.presenceDevDb));
            mic->setAttribute("air", static_cast<double>(m.airDevDb));
            mic->setAttribute("speechSeconds", static_cast<double>(m.speechSeconds));
            if (m.inputVolumeDb.has_value()) mic->setAttribute("volumeDb", static_cast<double>(*m.inputVolumeDb));
        }
    }
    const juce::String text = root.toString(juce::XmlElement::TextFormat().singleLine());
    destination.replaceAll(text.toRawUTF8(), text.getNumBytesAsUTF8());
}

void VoiceProcessor::setStateInformation(const void* data, int sizeInBytes) {
    PresetId preset = PresetId::clearCall;
    Overrides overrides;
    std::vector<MicMeasures> measures;

    try {
        if (data != nullptr && sizeInBytes > 0) {
            auto xml = juce::AudioProcessor::getXmlFromBinary(data, sizeInBytes);
            // (String::fromUTF8 asserts on invalid UTF-8, which a corrupt file can be.)
            if (xml == nullptr && juce::CharPointer_UTF8::isValidString(static_cast<const char*>(data), sizeInBytes)) {
                xml = juce::parseXML(juce::String::fromUTF8(static_cast<const char*>(data), sizeInBytes));
            }

            // A version above ours may add what it likes: read the parts this version knows and
            // ignore the rest.
            if (xml != nullptr && xml->hasTagName("FixomicVoce")) {
                preset = presetFromKey(xml->getStringAttribute("preset")).value_or(PresetId::clearCall);

                if (const auto* list = xml->getChildByName("Overrides")) {
                    for (const auto* o : list->getChildWithTagNameIterator("O")) {
                        const juce::String id = o->getStringAttribute("id");
                        const auto offset = floatAttribute(*o, "d");
                        if (offset.has_value() && findParamSpec(id) != nullptr) overrides[id] = *offset;
                    }
                }
                if (const auto* list = xml->getChildByName("Measures")) {
                    for (const auto* mic : list->getChildWithTagNameIterator("Mic")) {
                        auto entry = parseMic<MicMeasures>(*mic);
                        if (!entry.has_value()) continue;
                        const auto same = std::find_if(measures.begin(), measures.end(),
                                                       [&](const MicMeasures& m) { return m.key == entry->key; });
                        if (same != measures.end()) *same = *entry; else measures.push_back(*entry);
                    }
                }
            }
        }
    } catch (...) {
        // Never throw out of a state load: whatever was read so far is kept.
    }

    // A Learn would apply to the state it started from, and its undo would bring that state back:
    // a new state ends it, and forgets the result of a finished one.
    stopLearn(LearnPhase::idle, {});
    undo_.reset();
    {
        const juce::ScopedLock lock(stateLock_);
        preset_ = preset;
        overrides_ = std::move(overrides);
        measures_ = std::move(measures);
    }
    recompute();
}

} // namespace fixomic::voice

// ---- "Impara" ------------------------------------------------------------------------------------

namespace fixomic::voice {

void VoiceProcessor::captureInput(const float* input, int n) noexcept {
    // Announce the buffer before writing to it, and check it is still the published one (see
    // PluginChain::acquire()): withdrawCapture() frees a buffer only once no hazard points to it.
    Capture* capture;
    do {
        capture = capture_.load();
        captureInUse_.store(capture);
    } while (capture_.load() != capture);

    if (capture != nullptr) {
        const int written = capture->written.load(std::memory_order_relaxed);
        const int count = std::min(n, static_cast<int>(capture->samples.size()) - written);
        float* destination = capture->samples.data() + written;
        double sum = 0.0;
        for (int i = 0; i < n; ++i) {
            const float x = std::isfinite(input[i]) ? input[i] : 0.0f;
            sum += static_cast<double>(x) * x;
            if (i < count) destination[i] = x;
        }
        if (count > 0) capture->written.store(written + count, std::memory_order_release);
        const double meanSquare = sum / n;
        learnLevelDb_.store(meanSquare > 1e-20 ? static_cast<float>(10.0 * std::log10(meanSquare)) : -200.0f,
                            std::memory_order_relaxed);
    }
    captureInUse_.store(nullptr);
}

std::unique_ptr<VoiceProcessor::Capture> VoiceProcessor::withdrawCapture() {
    if (captureOwner_ == nullptr) return nullptr;
    capture_.store(nullptr);
    // A block that took the buffer before it was withdrawn finishes its copy first (microseconds).
    while (captureInUse_.load() == captureOwner_.get()) std::this_thread::yield();
    return std::move(captureOwner_);
}

void VoiceProcessor::beginCapture(int total) {
    withdrawCapture().reset(); // a buffer still owned is never replaced under the audio thread
    captureOwner_ = std::make_unique<Capture>(total); // allocated here, not on the audio thread
    learnLevelDb_.store(-200.0f, std::memory_order_relaxed);
    learnLastWritten_ = 0;
    learnLastProgress_ = clock_();
    capture_.store(captureOwner_.get());
    learnTimer_.startTimer(kLearnTimerMs);
}

bool VoiceProcessor::captureStalled(int written, double now) {
    if (written != learnLastWritten_) {
        learnLastWritten_ = written;
        learnLastProgress_ = now;
        return false;
    }
    return now - learnLastProgress_ >= kLearnAudioTimeoutSeconds;
}

void VoiceProcessor::stopAnalysis() {
    if (analysis_ == nullptr) return;
    if (analysis_->thread.joinable()) analysis_->thread.join();
    analysis_.reset();
}

void VoiceProcessor::stopLearn(LearnPhase phase, const juce::String& message) {
    // The capture and the timer are a recording's while one is in progress (a Learn cannot be then):
    // ending a Learn, or a state load, leaves them be.
    if (!isRecording()) {
        learnTimer_.stopTimer();
        withdrawCapture().reset();
    }
    stopAnalysis();
    learn_ = LearnStatus{};
    learn_.phase = phase;
    learn_.message = message;
}

void VoiceProcessor::startLearn() {
    cancelRecording(); // one capture at a time: Learn takes it over
    stopLearn(LearnPhase::idle, {});
    undo_.reset();
    noAudioReason_.clear(); // the app tells this Learn's own

    {
        const juce::ScopedLock lock(stateLock_);
        learnKey_ = currentKey_.value_or(MicKey{}); // no microphone named yet: the unnamed one
        learnName_ = currentName_;
        learnVolumeDb_ = receivedVolumeDb_;
    }
    learnSampleRate_ = sampleRate_.load();
    learnSilenceSamples_ = std::max(1, static_cast<int>(std::lround(learnSilenceSeconds_ * learnSampleRate_)));
    const int total = learnSilenceSamples_ + std::max(1, static_cast<int>(std::lround(learnSpeechSeconds_ * learnSampleRate_)));

    learn_ = LearnStatus{};
    learn_.phase = LearnPhase::waitingForAudio;
    beginCapture(total);
}

void VoiceProcessor::cancelLearn() {
    if (learn_.phase == LearnPhase::done) undo_.reset(); // the result is accepted
    stopLearn(LearnPhase::idle, {});
}

void VoiceProcessor::undoLearn() {
    if (!undo_.has_value()) return;
    {
        const juce::ScopedLock lock(stateLock_);
        preset_ = undo_->preset;
        overrides_ = std::move(undo_->overrides);
        measures_ = std::move(undo_->measures);
        // The volume (and, if none was named, the microphone) the parameters were computed for, so
        // they come back exactly and setMicrophone() compares with the right one, unless it has moved
        // on since: then the current ones describe the device in use.
        if (currentKey_ == undo_->keyAfter && currentVolumeDb_ == undo_->volumeDbAfter) {
            currentKey_ = undo_->keyBefore;
            currentVolumeDb_ = undo_->volumeDbBefore;
        }
    }
    undo_.reset();
    stopLearn(LearnPhase::idle, {});
    recompute();
    notifyStateChanged();
}

LearnStatus VoiceProcessor::learnStatus() const {
    LearnStatus status = learn_;
    const bool capturing = status.phase == LearnPhase::waitingForAudio || status.phase == LearnPhase::silence ||
                           status.phase == LearnPhase::speech;
    status.levelDb = capturing ? learnLevelDb_.load(std::memory_order_relaxed) : -200.0f;
    return status;
}

void VoiceProcessor::setNoAudioReason(const juce::String& reason) {
    noAudioReason_ = reason;
}

bool VoiceProcessor::isLearning() const {
    switch (learn_.phase) {
        case LearnPhase::waitingForAudio:
        case LearnPhase::silence:
        case LearnPhase::speech:
        case LearnPhase::analyzing: return true;
        case LearnPhase::idle:
        case LearnPhase::done:
        case LearnPhase::failed: return false;
    }
    return false;
}

void VoiceProcessor::setClockForTesting(std::function<double()> nowSeconds) {
    clock_ = nowSeconds ? std::move(nowSeconds) : std::function<double()>(steadyClockSeconds);
}

void VoiceProcessor::pumpLearnForTesting(bool waitForAnalysis) {
    updateLearn(waitForAnalysis);
}

void VoiceProcessor::setLearnSecondsForTesting(double silenceSeconds, double speechSeconds) {
    learnSilenceSeconds_ = silenceSeconds;
    learnSpeechSeconds_ = speechSeconds;
}

void VoiceProcessor::updateLearn(bool waitForAnalysis) {
    if (isRecording()) { // the same timer serves a recording; no Learn is running then
        updateRecording();
        return;
    }
    if (captureOwner_ != nullptr) {
        const double now = clock_();
        const int written = captureOwner_->written.load(std::memory_order_acquire);
        if (captureStalled(written, now)) {
            // No audio since the start, or the audio stopped (bypass, engine stopped, device gone).
            stopLearn(LearnPhase::failed, learnNoAudioMessage(noAudioReason_));
            return;
        }

        const int total = static_cast<int>(captureOwner_->samples.size());
        const int speechSamples = total - learnSilenceSamples_;
        if (written >= total) {
            startAnalysis();
        } else if (written == 0) {
            learn_.phase = LearnPhase::waitingForAudio;
            learn_.progress = 0.0f;
        } else if (written < learnSilenceSamples_) {
            learn_.phase = LearnPhase::silence;
            learn_.progress = static_cast<float>(written) / static_cast<float>(learnSilenceSamples_);
        } else {
            learn_.phase = LearnPhase::speech;
            learn_.progress = static_cast<float>(written - learnSilenceSamples_) / static_cast<float>(speechSamples);
        }
    }

    if (analysis_ != nullptr && (waitForAnalysis || analysis_->finished.load(std::memory_order_acquire))) {
        if (analysis_->thread.joinable()) analysis_->thread.join();
        const LearnOutcome outcome = std::move(analysis_->outcome);
        const std::unique_ptr<Capture> capture = std::move(analysis_->capture);
        const int silenceSamples = analysis_->silenceSamples;
        const double sampleRate = analysis_->sampleRate;
        analysis_.reset();
        if (outcome.ok) {
            // The reading is what came after the room noise, copied here on the message thread.
            auto reading = std::make_shared<Recording>();
            reading->samples.assign(capture->samples.begin() + silenceSamples, capture->samples.end());
            reading->sampleRate = sampleRate;
            applyLearn(outcome, std::move(reading));
        } else {
            stopLearn(LearnPhase::failed, outcome.failure);
        }
    }
}

void VoiceProcessor::startAnalysis() {
    auto job = std::make_unique<Analysis>();
    job->capture = withdrawCapture();
    job->silenceSamples = learnSilenceSamples_;
    job->sampleRate = learnSampleRate_;
    learn_.phase = LearnPhase::analyzing;
    learn_.progress = 0.0f;

    Analysis* const raw = job.get();
    const auto run = [raw] {
        const auto& samples = raw->capture->samples;
        raw->outcome = analyzeLearn(samples.data(), raw->silenceSamples, samples.data() + raw->silenceSamples,
                                    static_cast<int>(samples.size()) - raw->silenceSamples, raw->sampleRate);
        raw->finished.store(true, std::memory_order_release);
    };
    try {
        job->thread = std::thread(run);
    } catch (const std::system_error&) {
        run(); // no thread to be had: analyse here (about 0.1 s)
    }
    analysis_ = std::move(job);
}

void VoiceProcessor::applyLearn(const LearnOutcome& outcome, std::shared_ptr<const Recording> reading) {
    Measures measures = outcome.measures;
    measures.inputVolumeDb = learnVolumeDb_;
    measures.when = juce::Time::getCurrentTime();
    {
        const juce::ScopedLock lock(stateLock_);
        undo_ = Undo{preset_, overrides_, measures_, currentKey_, currentVolumeDb_, {}, {}};
        const auto same = std::find_if(measures_.begin(), measures_.end(),
                                       [this](const MicMeasures& m) { return m.key == learnKey_; });
        if (same != measures_.end()) {
            same->name = learnName_;
            same->measures = measures;
        } else {
            measures_.push_back(MicMeasures{learnKey_, learnName_, measures});
        }
        overrides_.clear();
        if (!currentKey_.has_value()) currentKey_ = learnKey_;
        currentVolumeDb_ = receivedVolumeDb_; // recompute for exactly the volume in use now
        undo_->keyAfter = currentKey_;
        undo_->volumeDbAfter = currentVolumeDb_;
    }
    recording_ = std::move(reading); // the reading is the recording now: message thread, as finishRecording()
    learnTimer_.stopTimer();
    learn_ = LearnStatus{};
    learn_.phase = LearnPhase::done;
    learn_.progress = 1.0f;
    learn_.notes = outcome.notes;
    recompute();
    {
        // How much the preset was adapted (spec section 4.3): the overrides are gone, so the
        // parameters are now exactly the computed settings.
        const juce::ScopedLock lock(stateLock_);
        learn_.notes.push_back(adaptationNote(preset_, computed_));
    }
    notifyStateChanged();
}

// ---- "Prova la tua voce" -------------------------------------------------------------------------

namespace {

constexpr float kDigitalSilence = 1.0e-6f; // -120 dBFS: a recording that never goes over it has no audio

bool goesOverDigitalSilence(const float* samples, int n) noexcept {
    for (int i = 0; i < n; ++i) {
        if (std::abs(samples[i]) > kDigitalSilence) return true;
    }
    return false;
}

} // namespace

void VoiceProcessor::startRecording() {
    if (isLearning()) return; // Learn holds the capture: one at a time
    cancelRecording();        // one already running starts over
    noAudioReason_.clear();   // the app tells this recording's own

    recordSampleRate_ = sampleRate_.load();
    const int total = std::max(1, static_cast<int>(std::lround(recordMaxSeconds_ * recordSampleRate_)));

    record_ = RecordStatus{};
    record_.phase = RecordPhase::waitingForAudio;
    beginCapture(total);
}

void VoiceProcessor::stopRecording() {
    if (isRecording()) finishRecording(false);
}

void VoiceProcessor::cancelRecording() {
    if (isRecording()) {
        learnTimer_.stopTimer();
        withdrawCapture().reset();
    }
    record_ = RecordStatus{};
}

RecordStatus VoiceProcessor::recordStatus() const {
    RecordStatus status = record_;
    status.levelDb = isRecording() ? learnLevelDb_.load(std::memory_order_relaxed) : -200.0f;
    return status;
}

bool VoiceProcessor::isRecording() const {
    return record_.phase == RecordPhase::waitingForAudio || record_.phase == RecordPhase::recording;
}

std::shared_ptr<const Recording> VoiceProcessor::recording() const {
    return recording_;
}

void VoiceProcessor::setInactiveReason(const juce::String& reason) {
    inactiveReason_ = reason;
}

juce::String VoiceProcessor::inactiveReason() const {
    return inactiveReason_;
}

void VoiceProcessor::updateRecording() {
    const double now = clock_();
    const int written = captureOwner_->written.load(std::memory_order_acquire);
    if (written >= static_cast<int>(captureOwner_->samples.size())) {
        finishRecording(false); // full: kMaxRecordingSeconds
        return;
    }
    if (captureStalled(written, now)) {
        finishRecording(true); // no audio since the start, or the audio stopped
        return;
    }
    record_.phase = written == 0 ? RecordPhase::waitingForAudio : RecordPhase::recording;
    record_.seconds = static_cast<double>(written) / recordSampleRate_;
}

void VoiceProcessor::finishRecording(bool audioStopped) {
    learnTimer_.stopTimer();
    // The audio thread no longer writes: what was written is all there will be.
    const std::unique_ptr<Capture> capture = withdrawCapture();
    const int written = capture->written.load(std::memory_order_acquire);

    const auto fail = [this](const juce::String& message) {
        record_ = RecordStatus{};
        record_.phase = RecordPhase::failed;
        record_.message = message;
    };

    // Nothing came, or only digital silence (zeros from a device warming up, a plugin upstream):
    // that is no audio. The app's reason applies if audio did not come or stopped; silence that
    // kept arriving has none to give (as in Learn).
    if (written == 0 || !goesOverDigitalSilence(capture->samples.data(), written)) {
        fail(learnNoAudioMessage(written == 0 || audioStopped ? noAudioReason_ : juce::String()));
        return;
    }
    const int shortest = static_cast<int>(std::lround(kMinRecordingSeconds * recordSampleRate_));
    if (written < shortest) {
        // If the audio stopped on its own, that is what to tell, not that the user was too quick.
        fail(audioStopped ? learnNoAudioMessage(noAudioReason_) : recordingTooShortMessage());
        return;
    }

    auto kept = std::make_shared<Recording>();
    kept->samples.assign(capture->samples.begin(), capture->samples.begin() + written);
    kept->sampleRate = recordSampleRate_;
    recording_ = std::move(kept);
    record_ = RecordStatus{};
}

} // namespace fixomic::voice
