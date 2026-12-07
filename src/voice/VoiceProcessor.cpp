#include "voice/VoiceProcessor.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace fixomic::voice {

namespace {

constexpr double kDefaultSampleRate = 48000.0;
constexpr int kStateVersion = 1;
constexpr float kVolumeChangeDb = 0.5f; // a smaller input volume change does not recompute
constexpr double kMaxTimeMs = 9.0e18;    // a saved time beyond this does not fit juce::Time's int64

int gateLookaheadFor(double sampleRate) {
    return static_cast<int>(std::lround(0.002 * sampleRate));
}
int limiterLookaheadFor(double sampleRate) {
    return static_cast<int>(std::lround(0.001 * sampleRate));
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
      parameters_(*this, nullptr, "FixomicVoce", makeLayout()) {
    for (const auto& spec : paramSpecs()) {
        ids_.emplace_back(spec.id);
        parameterObjects_.push_back(parameters_.getParameter(spec.id));
        rawValues_.push_back(parameters_.getRawParameterValue(spec.id));
        jassert(parameterObjects_.back() != nullptr && rawValues_.back() != nullptr);
    }
    computed_ = computeSettings(preset_, nullptr, std::nullopt);

    // Usable before prepareToPlay() (and at 48 kHz, the only rate in production).
    prepareModules(kDefaultSampleRate);
    for (const auto& id : ids_) parameters_.addParameterListener(id, this);
}

VoiceProcessor::~VoiceProcessor() {
    for (const auto& id : ids_) parameters_.removeParameterListener(id, this);
}

void VoiceProcessor::prepareModules(double sampleRate) {
    const int gateLookahead = gateLookaheadFor(sampleRate);
    const int limiterLookahead = limiterLookaheadFor(sampleRate);
    gate_.prepare(sampleRate, gateLookahead);
    eq_.prepare(sampleRate);
    comp_.prepare(sampleRate);
    ess_.prepare(sampleRate);
    lim_.prepare(sampleRate, limiterLookahead);
    setLatencySamples(gateLookahead + limiterLookahead);
}

void VoiceProcessor::prepareToPlay(double sampleRate, int) {
    prepareModules(sampleRate > 0.0 ? sampleRate : kDefaultSampleRate);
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

void VoiceProcessor::processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) {
    juce::ScopedNoDenormals noDenormals;

    const int n = buffer.getNumSamples();
    const int channels = buffer.getNumChannels();
    if (n <= 0 || channels <= 0) return;

    // Parameters -> settings -> modules, every block (the modules smooth what has changed).
    VoiceSettings settings;
    for (size_t i = 0; i < rawValues_.size(); ++i) setValueAt(settings, i, rawValues_[i]->load(std::memory_order_relaxed));
    gate_.setParams(settings.gate);
    eq_.setParams(settings.eq);
    comp_.setParams(settings.comp);
    ess_.setParams(settings.ess);
    lim_.setParams(settings.lim);

    float* io = buffer.getWritePointer(0);
    inputDb_.store(gainToDb(peakOf(io, n)), std::memory_order_relaxed);

    gate_.process(io, n);
    eq_.process(io, n);
    comp_.process(io, n);
    ess_.setActivityFloorDb(gate_.closeDb());
    ess_.process(io, n);
    lim_.process(io, n);

    outputDb_.store(gainToDb(peakOf(io, n)), std::memory_order_relaxed);

    for (int channel = 1; channel < channels; ++channel) {
        std::memcpy(buffer.getWritePointer(channel), io, static_cast<size_t>(n) * sizeof(float));
    }
}

VoiceProcessor::Meters VoiceProcessor::meters() const noexcept {
    return Meters{gate_.gainDb(),
                  gate_.isOpen(),
                  comp_.gainReductionDb(),
                  ess_.gainReductionDb(),
                  lim_.gainReductionDb(),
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

    bool changed = false;
    {
        const juce::ScopedLock lock(stateLock_);
        currentName_ = name;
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
    if (changed) recompute();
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

    {
        const juce::ScopedLock lock(stateLock_);
        preset_ = preset;
        overrides_ = std::move(overrides);
        measures_ = std::move(measures);
    }
    recompute();
}

} // namespace fixomic::voice
