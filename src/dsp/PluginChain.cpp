#include "dsp/PluginChain.h"

#include <algorithm>
#include <chrono>
#include <thread>
#include <stdexcept>

namespace fixomic {

struct PluginChain::Slot {
    // Live slot. The listener stays registered until the slot is destroyed in collectGarbage().
    Slot(std::unique_ptr<juce::AudioPluginInstance> p, juce::AudioProcessorListener& l, bool isMono)
        : plugin(std::move(p)), listener(&l), mono(isMono), vst3(plugin->getVST3Client() != nullptr),
          channels(std::max(plugin->getTotalNumInputChannels(), plugin->getTotalNumOutputChannels())),
          name(plugin->getName()) {
        plugin->addListener(listener);
    }

    int mainChannels() const noexcept { return mono ? 1 : 2; }
    // More channels than the main bus: an auxiliary bus (a sidechain input) is enabled, and the
    // plugin processes the slot's own buffer.
    bool needsWork() const noexcept { return plugin != nullptr && channels > mainChannels(); }

    // The slot's buffer for maxBlock samples (message thread, while process() cannot run on it: before
    // the slot is published, or with the IO closed).
    void prepareWork(int maxBlock) {
        if (needsWork() && maxBlock > 0) work.setSize(channels, maxBlock, false, true, false);
    }

    // Missing slot: keeps what was saved so saveState() can return it verbatim.
    Slot(juce::String missingName, PluginSlot original) : name(std::move(missingName)), saved(std::move(original)) {}

    ~Slot() {
        if (plugin != nullptr) plugin->removeListener(listener);
    }

    Slot(const Slot&) = delete;
    Slot& operator=(const Slot&) = delete;

    const std::unique_ptr<juce::AudioPluginInstance> plugin; // nullptr = missing
    juce::AudioProcessorListener* const listener = nullptr;
    const bool mono = false;                                 // processes channel 0 only
    const bool vst3 = false;                                 // gets zero-length flush blocks
    const int channels = 0;                                  // of every enabled bus (main + auxiliary)
    const juce::String name;
    const PluginSlot saved;                                  // missing slots only
    std::atomic<bool> bypassed{false};                       // shared by every snapshot holding the slot
    // needsWork() only: main channels copied in, auxiliary inputs silent, main outputs copied out.
    // Written by the audio thread only, once published.
    juce::AudioBuffer<float> work;
};

struct PluginChain::Snapshot {
    std::vector<std::shared_ptr<Slot>> slots;
};

namespace {

// Main buses set to `set`; every other bus left as the plugin has it (`keepAuxiliary`) or disabled.
// False if the plugin refuses the layout.
bool trySetMainLayout(juce::AudioPluginInstance& plugin, const juce::AudioChannelSet& set, bool keepAuxiliary) {
    if (plugin.getBusCount(true) < 1 || plugin.getBusCount(false) < 1) return false;
    auto layout = plugin.getBusesLayout();
    if (!keepAuxiliary) {
        for (auto& bus : layout.inputBuses) bus = juce::AudioChannelSet::disabled();
        for (auto& bus : layout.outputBuses) bus = juce::AudioChannelSet::disabled();
    }
    layout.inputBuses.getReference(0) = set;
    layout.outputBuses.getReference(0) = set;
    return plugin.setBusesLayout(layout);
}

} // namespace

PluginChain::PluginChain() : current_(new Snapshot) {}

PluginChain::~PluginChain() {
    retired_.clear();
    delete current_.exchange(nullptr);
}

const PluginChain::Snapshot& PluginChain::snapshot() const noexcept { return *current_.load(); }

void PluginChain::publish(std::unique_ptr<Snapshot> next) {
    retired_.reserve(retired_.size() + 1); // so nothing can throw once the swap has happened
    retired_.emplace_back(current_.exchange(next.release()));
}

void PluginChain::notifyChanged() const {
    if (onChanged) onChanged();
}

void PluginChain::preparePlugin(juce::AudioPluginInstance& plugin) const {
    const int blockSize = maxBlockSize_.load();
    if (blockSize <= 0) return;
    plugin.setRateAndBufferSizeDetails(sampleRate_, blockSize);
    plugin.prepareToPlay(sampleRate_, blockSize);
}

void PluginChain::prepare(double sampleRate, int maxBlockSize) {
    const bool valid = sampleRate > 0.0 && maxBlockSize > 0;
    sampleRate_ = valid ? sampleRate : 0.0;
    maxBlockSize_ = valid ? maxBlockSize : 0;
    emptyMidi_.ensureSize(4096); // room for MIDI a plugin emits into a later chunk
    for (const auto& slot : snapshot().slots)
        if (slot->plugin != nullptr) {
            preparePlugin(*slot->plugin);
            slot->prepareWork(maxBlockSize_.load());
        }
}

std::shared_ptr<PluginChain::Slot> PluginChain::makeSlot(std::unique_ptr<juce::AudioPluginInstance> plugin) {
    if (plugin == nullptr) throw std::invalid_argument("PluginChain: null plugin");

    // Bus layouts may only change while the plugin is inactive (a factory may hand it over prepared).
    plugin->releaseResources();
    // Auxiliary buses (a sidechain input) stay as the plugin has them, fed with silence, as DAWs do:
    // Nectar 4's AU accepts its sidechain disabled and then crashes in its first render. Disabled
    // only for a plugin that refuses its main buses otherwise.
    bool mono = false;
    if (!trySetMainLayout(*plugin, juce::AudioChannelSet::stereo(), true)
        && !trySetMainLayout(*plugin, juce::AudioChannelSet::stereo(), false)) {
        if (!trySetMainLayout(*plugin, juce::AudioChannelSet::mono(), true)
            && !trySetMainLayout(*plugin, juce::AudioChannelSet::mono(), false))
            throw std::runtime_error("Plugin '" + plugin->getName().toStdString()
                                     + "' supports neither stereo nor mono input and output");
        mono = true;
    }
    preparePlugin(*plugin);
    juce::AudioProcessorListener& listener = *this; // private base: convert here, not in make_shared
    auto slot = std::make_shared<Slot>(std::move(plugin), listener, mono);
    slot->prepareWork(maxBlockSize_.load());
    return slot;
}

int PluginChain::add(std::unique_ptr<juce::AudioPluginInstance> plugin, int index) {
    auto slot = makeSlot(std::move(plugin));
    auto next = std::make_unique<Snapshot>(snapshot());
    const int size = static_cast<int>(next->slots.size());
    if (index < 0 || index > size) index = size;
    next->slots.insert(next->slots.begin() + index, std::move(slot));
    publish(std::move(next));
    notifyChanged();
    return index;
}

void PluginChain::remove(int index) {
    const auto& slots = snapshot().slots;
    if (index < 0 || index >= static_cast<int>(slots.size())) return;
    auto next = std::make_unique<Snapshot>(snapshot());
    next->slots.erase(next->slots.begin() + index);
    publish(std::move(next)); // the slot lives on in the retired snapshot until collectGarbage()
    notifyChanged();
}

void PluginChain::move(int from, int to) {
    const int size = static_cast<int>(snapshot().slots.size());
    if (from < 0 || from >= size) return;
    to = std::clamp(to, 0, size - 1);
    if (from == to) return;
    auto next = std::make_unique<Snapshot>(snapshot());
    auto slot = std::move(next->slots[static_cast<size_t>(from)]);
    next->slots.erase(next->slots.begin() + from);
    next->slots.insert(next->slots.begin() + to, std::move(slot));
    publish(std::move(next));
    notifyChanged();
}

void PluginChain::setBypassed(int index, bool bypassed) noexcept {
    const auto& slots = snapshot().slots;
    if (index < 0 || index >= static_cast<int>(slots.size())) return;
    slots[static_cast<size_t>(index)]->bypassed = bypassed;
    notifyChanged();
}

juce::AudioPluginInstance* PluginChain::pluginAt(int index) const {
    const auto& slots = snapshot().slots;
    if (index < 0 || index >= static_cast<int>(slots.size())) return nullptr;
    return slots[static_cast<size_t>(index)]->plugin.get();
}

std::vector<PluginChain::SlotInfo> PluginChain::slots() const {
    std::vector<SlotInfo> out;
    for (const auto& slot : snapshot().slots) {
        const bool missing = slot->plugin == nullptr;
        out.push_back({slot->name, slot->bypassed.load(), missing, missing ? 0 : slot->plugin->getLatencySamples(), {}});
    }
    return out;
}

int PluginChain::totalLatencySamples() const {
    int total = 0;
    for (const auto& slot : snapshot().slots)
        if (slot->plugin != nullptr && !slot->bypassed.load()) total += slot->plugin->getLatencySamples();
    return total;
}

std::vector<PluginSlot> PluginChain::saveState() const {
    std::vector<PluginSlot> out;
    for (const auto& slot : snapshot().slots) {
        PluginSlot saved = slot->saved;
        if (slot->plugin != nullptr) {
            const auto format = juce::XmlElement::TextFormat().singleLine().withoutHeader();
            saved.descriptionXml = slot->plugin->getPluginDescription().createXml()->toString(format);
            slot->plugin->getStateInformation(saved.state);
        }
        saved.bypassed = slot->bypassed.load();
        out.push_back(std::move(saved));
    }
    return out;
}

void PluginChain::flushPluginParameters() {
    if (maxBlockSize_.load() <= 0) return;
    const juce::ScopedNoDenormals noDenormals;   // as on the audio thread; restored on return
    juce::MidiBuffer midi;
    for (const auto& slot : snapshot().slots) {
        auto* plugin = slot->plugin.get();
        if (plugin == nullptr || plugin->getVST3Client() == nullptr) continue;
        const int channels = std::max(plugin->getTotalNumInputChannels(), plugin->getTotalNumOutputChannels());
        juce::AudioBuffer<float> empty(std::max(channels, 1), 0);
        plugin->processBlock(empty, midi);
        midi.clear();
    }
}

std::vector<juce::String> PluginChain::restore(const std::vector<PluginSlot>& saved, const PluginFactory& factory) {
    std::vector<juce::String> errors;
    auto next = std::make_unique<Snapshot>();

    for (size_t i = 0; i < saved.size(); ++i) {
        const PluginSlot& entry = saved[i];
        juce::PluginDescription description;
        juce::String problem;   // Italian, shown to the user as "<name>: <problem>"
        juce::String detail;    // technical, from the plugin host or an exception: goes last, in parentheses
        std::shared_ptr<Slot> slot;

        const auto xml = juce::parseXML(entry.descriptionXml);
        if (xml == nullptr || !description.loadFromXml(*xml)) {
            problem = juce::String::fromUTF8("descrizione del plugin non valida");
        } else if (auto instance = factory(description, sampleRate_, maxBlockSize_.load(), detail)) {
            // Same order as JUCE's AudioPluginHost: state, then bus layout, then prepare.
            if (!entry.state.isEmpty())
                instance->setStateInformation(entry.state.getData(), static_cast<int>(entry.state.getSize()));
            try {
                slot = makeSlot(std::move(instance));
            } catch (const std::exception& e) {
                problem = juce::String::fromUTF8("non \u00e8 stato possibile avviarlo");
                detail = e.what();
            }
        } else {
            problem = juce::String::fromUTF8("non \u00e8 stato possibile caricarlo");
        }

        if (slot == nullptr) {
            const juce::String name = description.name.isNotEmpty() ? description.name
                                                                    : "Plugin " + juce::String(static_cast<int>(i) + 1);
            errors.push_back(name + ": " + problem + (detail.isNotEmpty() ? " (" + detail.trim() + ")" : juce::String()));
            slot = std::make_shared<Slot>(name, entry);
        }
        slot->bypassed = entry.bypassed;
        next->slots.push_back(std::move(slot));
    }

    publish(std::move(next));
    notifyChanged();
    return errors;
}

void PluginChain::collectGarbage() {
    Snapshot* const busy = inUse_.load();
    std::erase_if(retired_, [busy](const std::unique_ptr<Snapshot>& s) { return s.get() != busy; });
    if (latencyChangedPending_.exchange(false)) notifyChanged();
    if (stateChangedPending_.exchange(false) && onPluginStateChanged) onPluginStateChanged();
}

void PluginChain::audioProcessorParameterChanged(juce::AudioProcessor*, int, float) {
    stateChangedPending_ = true;   // any thread: lock-free only
}

void PluginChain::audioProcessorChanged(juce::AudioProcessor*, const ChangeDetails& details) {
    // May run on any thread, the audio thread included: only lock-free work off the message thread.
    if (details.programChanged || details.nonParameterStateChanged) stateChangedPending_ = true;
    if (!details.latencyChanged) return;
    if (juce::MessageManager::existsAndIsCurrentThread())
        notifyChanged();
    else
        latencyChangedPending_ = true;
}

const PluginChain::Snapshot* PluginChain::acquire() noexcept {
    Snapshot* s;
    do {
        s = current_.load();
        inUse_.store(s);
    } while (current_.load() != s);
    return s;
}

void PluginChain::serviceFlushRequest(const Snapshot& s, bool everySlot) noexcept {
    const std::uint32_t requested = flushRequested_.load();
    if (requested == flushServed_.load(std::memory_order_relaxed)) return;
    // processSkipped() may be called outside ProcessingGraph::process(): its own guard (nested
    // guards just save and restore the same mode).
    const juce::ScopedNoDenormals noDenormals;
    // Zero-length views: no sample is touched, no allocation for <= 32 channels.
    float* const channels[2] = {flushScratch_, flushScratch_ + 1};
    for (const auto& slot : s.slots) {
        if (slot->plugin == nullptr || !slot->vst3) continue;
        if (!everySlot && !slot->bypassed.load()) continue;   // processed this block: already delivered
        // Every channel the plugin has (the slot's buffer when it has auxiliary buses).
        juce::AudioBuffer<float> empty(slot->needsWork() ? slot->work.getArrayOfWritePointers() : channels,
                                       slot->needsWork() ? slot->work.getNumChannels() : slot->mainChannels(), 0, 0);
        emptyMidi_.clear();
        slot->plugin->processBlock(empty, emptyMidi_);
    }
    flushServed_.store(requested);
}

void PluginChain::process(juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi) noexcept {
    const Snapshot* s = acquire();

    const int maxBlock = maxBlockSize_.load();
    const int total = buffer.getNumSamples();
    if (maxBlock > 0 && buffer.getNumChannels() >= 2) {
        float* const* channels = buffer.getArrayOfWritePointers();
        for (int start = 0; start < total; start += maxBlock) {
            const int n = std::min(maxBlock, total - start);
            // Incoming MIDI belongs to the first chunk; later chunks start from an empty buffer
            // (clear() keeps its storage).
            if (start > 0) emptyMidi_.clear();
            juce::MidiBuffer& chunkMidi = start == 0 ? midi : emptyMidi_;
            for (const auto& slot : s->slots) {
                if (slot->plugin == nullptr || slot->bypassed.load()) continue;
                const int main = slot->mainChannels();
                if (slot->needsWork()) {
                    // The slot's own buffer, n <= maxBlock samples: setSize keeps the storage.
                    auto& work = slot->work;
                    if (work.getNumChannels() != slot->channels) continue;   // never prepared
                    work.setSize(slot->channels, n, false, false, true);
                    for (int c = 0; c < main; ++c) work.copyFrom(c, 0, channels[c] + start, n);
                    for (int c = main; c < slot->channels; ++c) work.clear(c, 0, n);
                    slot->plugin->processBlock(work, chunkMidi);
                    for (int c = 0; c < main; ++c)
                        juce::FloatVectorOperations::copy(channels[c] + start, work.getReadPointer(c), n);
                } else {
                    // Views on the caller's channels: no allocation for <= 32 channels.
                    juce::AudioBuffer<float> view(channels, main, start, n);
                    slot->plugin->processBlock(view, chunkMidi);
                }
                if (slot->mono) juce::FloatVectorOperations::copy(channels[1] + start, channels[0] + start, n);
            }
        }
        serviceFlushRequest(*s, false);
    }

    inUse_.store(nullptr);
}

void PluginChain::processSkipped() noexcept {
    const Snapshot* s = acquire();
    if (maxBlockSize_.load() > 0) serviceFlushRequest(*s, true);
    inUse_.store(nullptr);
}

bool PluginChain::flushPluginParametersOnAudioThread(int timeoutMs) {
    const std::uint32_t request = flushRequested_.fetch_add(1) + 1;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    // Served counts are monotonic (wrap-safe difference).
    while (static_cast<std::int32_t>(flushServed_.load() - request) < 0) {
        if (std::chrono::steady_clock::now() >= deadline) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return true;
}

} // namespace fixomic
