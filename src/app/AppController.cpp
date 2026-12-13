#include "app/AppController.h"

#include "platform/mac/AggregateIO.h"
#include "platform/mac/DriverInstaller.h"
#include "platform/mac/LoginItem.h"
#include "platform/mac/PreviewOutput.h"
#include "ui/SetupModel.h"
#include "ui/StatusModel.h"
#include "ui/VoiceEditor.h"
#include "voice/Preview.h"
#include "voice/VoiceChain.h"

#include <stdexcept>

namespace fixomic {

namespace {

double nowMs() { return juce::Time::getMillisecondCounterHiRes(); }

Config loadConfig(const ConfigStore& store, bool& onboardingFlagStored) {
    auto loaded = store.loadParsed();
    onboardingFlagStored = loaded.onboardingFlagStored;
    return std::move(loaded.config);
}

AudioObjectPropertyAddress systemProperty(AudioObjectPropertySelector selector) {
    return {selector, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
}

// The preview's output: the Mac's, unless a test gave another.
using PreviewSinkFactory = std::function<std::unique_ptr<voice::PreviewSink>()>;

std::unique_ptr<voice::PreviewSink> makePreviewSink(const PreviewSinkFactory& factory) {
    if (factory) return factory();
    return std::make_unique<mac::PreviewOutput>();
}

} // namespace

AppController::AppController() : AppController(Options{}) {}

AppController::AppController(Options options)
    : store_(options.configFile),
      config_(loadConfig(store_, onboardingFlagStored_)),
      catalog_(options.pluginCacheFile, options.catalog),
      restoreFactory_(std::move(options.restoreFactory)),
      graph_(aec_, chain_),
      backend_(graph_, aec_, chain_, [this] { return config_; }),
      engine_(backend_, [] { return nowMs() / 1000.0; }),
      previewSilenceProbe_(std::move(options.previewSilenceProbe)),
      preview_(makePreviewSink(options.previewSink), previewHooks()),
      demand_([this](bool inUse) {
          post([inUse](AppController& c) {
              c.appDemand_ = inUse;
              c.updateDemand();
          });
      }),
      wake_([this] { post([](AppController& c) { c.engine_.onSystemWake(); }); }),
      devicesWatcher_(kAudioObjectSystemObject, systemProperty(kAudioHardwarePropertyDevices),
                      [this] {
                          post([](AppController& c) {
                              c.engine_.onMicListChanged();
                              c.rememberInputName();
                              c.findInputVolume();   // the configured microphone came or went
                              c.updateVoiceMicrophones();
                              c.notify();   // the list of selectable microphones changed
                          });
                      }),
      defaultOutputWatcher_(kAudioObjectSystemObject, systemProperty(kAudioHardwarePropertyDefaultOutputDevice),
                            [this] { post([](AppController& c) { c.engine_.onDefaultOutputChanged(); }); }),
      serviceWatcher_(kAudioObjectSystemObject, systemProperty(kAudioHardwarePropertyServiceRestarted),
                      [this] { post([](AppController& c) { c.handleServiceRestart(); }); }),
      activation_([this](bool active) { preview_.appActiveChanged(active); }) {
    // fixomic Voce's editor and its preview are the app's (the UI is not part of fixomic_core).
    voice::VoiceProcessor::setEditorFactory(&ui::createVoiceEditor);
    voice::setPreview(&preview_);
    // Prepare before restoring, so the factory and the plugins see the real rate and block size.
    // The AEC is prepared too, for the latency estimate while the IO is closed (the backend
    // prepares both again on its first open).
    chain_.prepare(kSampleRate, config_.bufferSize);
    aec_.prepare(kSampleRate, config_.bufferSize);
    restoreChain();

    chain_.onChanged = [this] { post([](AppController& c) { c.changed(); }); };
    // The row shows fixomic Voce's preset: a change of its state is a change of the model too.
    chain_.onPluginStateChanged = [this] {
        post([](AppController& c) {
            c.scheduleSave();
            c.notify();
        });
    };
    windows_.onClosed = [this](juce::AudioPluginInstance& plugin) {
        scheduleSave();
        // The window was where the user listened to the playback and watched the recording: with it
        // gone, the playback ends and the recording stops (what it had is kept).
        if (auto* voice = dynamic_cast<voice::VoiceProcessor*>(&plugin)) {
            if (preview_.state(*voice).playing) preview_.stop();
            if (voice->isRecording()) voice->stopRecording();
        }
    };
    // The backend holds the current warning (each open attempt starts without one): notify only.
    backend_.onWarning = [this](mac::WarningKind, juce::String) { post([](AppController& c) { c.notify(); }); };
    backend_.onWarningCleared = [this] { post([](AppController& c) { c.notify(); }); };
    backend_.onDeviceLost = [this] { post([](AppController& c) { c.engine_.onDeviceLost(); }); };
    // Answer to the microphone prompt raised by openIO(): re-evaluate (opens on demand if granted,
    // reports the denial otherwise).
    backend_.onMicrophonePermission = [this](bool) {
        post([](AppController& c) {
            c.engine_.onMicListChanged();
            c.notify();
        });
    };
    // The system audio prompt raised by openIO() was answered: retry at once.
    backend_.onSystemAudioPermission = [this] {
        post([](AppController& c) {
            c.engine_.onMicListChanged();
            c.notify();
        });
    };
    engine_.onStateChanged = [this](EngineState) { post([](AppController& c) { c.notify(); }); };

    if (config_.launchAtLogin && !mac::launchAtLoginEnabled() && !mac::launchAtLoginRequiresApproval()) {
        juce::String error;
        if (!mac::setLaunchAtLogin(true, error)) startupWarnings_.push_back(error);
    }

    engine_.setConfig(config_);
    rememberInputName();
    findInputVolume();
    updateVoiceMicrophones();   // the chain was restored above
    // Stated soon, not only at quit: the next launch tells a first launch (the guide opens by itself)
    // from a guide closed early (only the panel's reminder row), see ui::launchGuide.
    if (!onboardingFlagStored_) scheduleSave();
    demand_.start();
    startTimer(kTimerMs);
    scanPlugins();
}

AppController::~AppController() {
    stopTimer();
    demand_.stop();
    // Nobody is told of a model that is going away: the owner may be mid-way through destroying what
    // the handler reaches (and ~PreviewController lifts the silence, which notifies).
    onModelChanged = nullptr;
    // The preview first of all: nothing may find it from the editors, and nothing plays while the
    // windows close and the plugins go. stop() only fades the output out; preview_ is destroyed before
    // the chain (declaration order) and stops the output for good then, still before any plugin goes.
    if (voice::preview() == &preview_) voice::setPreview(nullptr);   // not another controller's
    preview_.stop();
    saveNow();             // while every plugin is alive
    windows_.closeAll();   // editors before plugins
    voice::VoiceProcessor::setEditorFactory(nullptr);
    // Members then go in reverse order: activation observer, watchers, wake, demand, the preview (its
    // output stopped, the silence lifted), engine and backend (IO closed), graph, windows, chain
    // (plugins destroyed), AEC, catalog (scan stopped), config.
    engine_.onStateChanged = nullptr;
    chain_.onChanged = nullptr;
    chain_.onPluginStateChanged = nullptr;
}

juce::String AppController::interruptedRestoreWarning() {
    return juce::String::fromUTF8("L\u2019ultimo avvio si \u00e8 interrotto caricando i plugin: la catena \u00e8 "
                                  "stata caricata senza plugin. Togli quello che d\u00e0 problemi: al prossimo "
                                  "avvio fixomic prover\u00e0 di nuovo a caricarli.");
}

PreviewController::Hooks AppController::previewHooks() {
    PreviewController::Hooks hooks;
    // The silence is the preview's to give and to take back: the graph stops sending the voice to
    // fixomic Mic, and the backend does not take fixomic's own playback for a system audio tap that
    // went quiet. The panel says it (EngineSnapshot::previewing).
    hooks.mute = [this](bool muted) {
        graph_.setPreviewMute(muted);
        backend_.setOwnPlaybackActive(muted);
        notify();
        if (previewSilenceProbe_)
            previewSilenceProbe_(muted, graph_.previewMuteRequestedForTesting(), backend_.ownPlaybackActiveForTesting());
    };
    hooks.callListening = [this] { return appDemand_; };   // an app reads fixomic Mic: it hears the silence
    // A Learn or a recording listens to the microphone, and fixomic Mic is silent while the preview plays.
    hooks.anyCapturing = [this] { return voice::anyVoiceCapturing(voice::voiceProcessors(chain_)); };
    return hooks;
}

void AppController::restoreChain() {
    // Restoring replaces the whole chain: no processor of the old one may be left to a player. (It runs
    // once, from the constructor, on an empty chain.)
    for (auto* voice : voice::voiceProcessors(chain_)) preview_.forget(*voice);
    // A plugin that crashes while loading would kill every launch (silently, with launch at login).
    // The marker exists only while the plugins load: found at launch, the last one died there.
    const auto marker = store_.file().getSiblingFile(kRestoreMarkerName);
    if (marker.existsAsFile()) {
        // Every slot missing: shown as "Plugin non trovato", removable, its saved description and state
        // kept, so the next launch tries again.
        const PluginFactory none = [](const juce::PluginDescription&, double, int, juce::String& error) {
            error = "not loaded: the last launch was interrupted while loading the plugins";
            return std::unique_ptr<juce::AudioPluginInstance>();
        };
        chain_.restore(config_.chain, none);
        startupWarnings_ = {interruptedRestoreWarning()};
        if (!marker.deleteFile()) juce::Logger::writeToLog("cannot remove " + marker.getFullPathName());
        return;
    }
    if (config_.chain.empty()) return;   // nothing to load, nothing to guard
    // Written before the first plugin loads; if it cannot be written the chain loads unguarded.
    if (!marker.getParentDirectory().createDirectory() || !marker.create())
        juce::Logger::writeToLog("cannot write " + marker.getFullPathName() + ": restoring the chain unguarded");
    startupWarnings_ = chain_.restore(config_.chain, restoreFactory_ ? restoreFactory_ : catalog_.factory());
    marker.deleteFile();
}

// ---- callbacks --------------------------------------------------------------------------------

void AppController::post(std::function<void(AppController&)> action) {
    juce::MessageManager::callAsync([weak = juce::WeakReference<AppController>(this), fn = std::move(action)] {
        if (auto* self = weak.get()) fn(*self);
    });
}

void AppController::rememberInputName() {
    // A microphone chosen before names were stored: shown by name once it is unplugged.
    if (const auto learned = ui::inputNameToRemember(inputDevices(), config_.inputDeviceUid, config_.inputDeviceName))
        updateConfig([name = *learned](Config& c) { c.inputDeviceName = name; });
}

void AppController::handleServiceRestart() {
    ++serviceRestarts_;
    // The preview's output died with the old coreaudiod and may never render or say so again: end it,
    // so that fixomic Mic is not left silent (the controller forces a stop the output does not finish).
    preview_.stop();
    // The watchers are left alone: the HAL client registers them again with the new coreaudiod by
    // itself (measured, docs/notes/aggregate.md); removing and adding them here raced with that and
    // once left this process with a device list that no longer changed.
    engine_.onServiceRestarted();   // the IO died with the old coreaudiod: closed, re-evaluated
    findInputVolume();              // device ids may have changed
    notify();                       // the device list is being rebuilt
}

void AppController::updateDemand() { engine_.onDemandChanged(appDemand_ || captureDemand_); }

void AppController::updateVoiceMicrophones() { updateVoiceMicrophones(voice::voiceProcessors(chain_)); }

void AppController::updateVoiceMicrophones(const std::vector<voice::VoiceProcessor*>& voices) {
    if (voices.empty()) return;   // no HAL reads for a volume nobody uses
    const auto volume = inputVolume();
    const auto key = voice::micKeyFor(config_.inputDeviceUid, config_.inputChannel);
    const std::optional<float> volumeDb = volume ? volume->decibels : std::nullopt;
    for (auto* voice : voices) voice->setMicrophone(key, config_.inputDeviceName, volumeDb);
}

void AppController::timerCallback() {
    engine_.tick();
    chain_.collectGarbage();
    // One pass over the chain for the Voce checks below (the lists are not kept past this call).
    const auto slots = voice::voiceSlots(chain_);
    std::vector<voice::VoiceProcessor*> voices;
    voices.reserve(slots.size());
    for (const auto& slot : slots) voices.push_back(slot.voice);
    // "Impara" and a recording need the microphone open before anything reads fixomic Mic. Asked only
    // on a change; the request falls when the capture ends or its slot goes away.
    const bool capturing = voice::anyVoiceCapturing(voices);
    if (capturing != captureDemand_) {
        captureDemand_ = capturing;
        updateDemand();
    }
    if (capturing) {
        // What a Voce captures is the microphone's: the voice playing on the output would be heard by it
        // (and the silence it keeps on fixomic Mic is no time to record).
        preview_.stop();
        // A Voce that captures hears why no audio can come, if the engine knows (it says it on giving
        // up). After the demand above: the engine has evaluated it.
        const auto reason = ui::voiceNoAudioReason(engineSnapshot());
        for (auto* voice : voices)
            if (voice->isCapturing()) voice->setNoAudioReason(reason);
    }
    // Every Voce, capturing or not, knows whether the chain gives it audio: its window says so instead
    // of offering to record.
    for (const auto& slot : slots)
        slot.voice->setInactiveReason(ui::voiceInactiveReason(slot.bypassed, config_.globalBypass));
    updateVoiceMicrophones(voices);   // the volume may have changed elsewhere
    // The open IO's latency counts the AEC only once it processes (from the first blocks after the
    // open, or never without a reference): a model change for the panel's latency row.
    if (const bool aecActive = backend_.ioOpen() && graph_.aecActive(); aecActive != aecActive_) {
        aecActive_ = aecActive;
        notify();
    }
    if (clipWatch_.update(graph_.inputMeter.clippedBlocks(), engine_.state() == EngineState::Running,
                          nowMs() / 1000.0)) {
        juce::Logger::writeToLog(clipWatch_.clipping() ? "input clipping: on" : "input clipping: off");
        notify();
    }
    if (firstUnsavedChange_ >= 0.0) {
        const double now = nowMs();
        if (now - lastChange_ >= kSaveDebounceMs || now - firstUnsavedChange_ >= kSaveMaxDelayMs) saveNow();
    }
}

void AppController::scheduleSave() {
    lastChange_ = nowMs();
    if (firstUnsavedChange_ < 0.0) firstUnsavedChange_ = lastChange_;
}

void AppController::changed() {
    scheduleSave();
    notify();
}

void AppController::notify() {
    if (onModelChanged) onModelChanged();
}

// ---- engine -----------------------------------------------------------------------------------

EngineState AppController::engineState() const { return engine_.state(); }
juce::String AppController::lastError() const { return engine_.lastError(); }
PendingPermission AppController::pendingPermission() const { return backend_.pendingPermission(); }
juce::String AppController::lastWarning() const { return backend_.warning(); }

std::optional<mac::WarningKind> AppController::lastWarningKind() const { return backend_.warningKind(); }

ui::EngineSnapshot AppController::engineSnapshot() const {
    ui::EngineSnapshot s;
    s.state = engine_.state();
    s.pendingPermission = backend_.pendingPermission();
    s.lastError = engine_.lastError();
    s.globalBypass = config_.globalBypass;
    s.micSelected = config_.inputDeviceUid.isNotEmpty();
    s.previewing = preview_.previewing();
    return s;
}

bool AppController::engineDemand() const { return engine_.demand(); }

std::optional<mac::PrivacyPane> AppController::lastWarningPane() const {
    const auto kind = backend_.warningKind();
    if (!kind) return std::nullopt;
    return ui::warningPane(*kind);
}

// ---- config -----------------------------------------------------------------------------------

const Config& AppController::config() const { return config_; }
bool AppController::onboardingFlagStored() const { return onboardingFlagStored_; }

void AppController::updateConfig(std::function<void(Config&)> edit) {
    Config next = config_;
    edit(next);
    next.chain = config_.chain;   // owned by the controller
    config_ = std::move(next);
    engine_.setConfig(config_);
    findInputVolume();
    updateVoiceMicrophones();   // another microphone, or none
    changed();
}

bool AppController::saveNow() {
    // VST3 edits reach the plugin only inside a process call. With the IO closed nothing processes:
    // flush here. With it open, the audio thread flushes the slots it skips (bypassed slots, every
    // slot under global bypass); the wait is bounded so a stalled IO cannot hang the UI.
    if (backend_.ioOpen())
        chain_.flushPluginParametersOnAudioThread(kFlushWaitMs);
    else
        chain_.flushPluginParameters();
    config_.chain = chain_.saveState();
    const bool hadError = lastSaveError_.isNotEmpty();
    if (store_.saveIfChanged(config_) == ConfigStore::SaveResult::Failed) {
        // Keep the change pending: retried kSaveDebounceMs later by the timer.
        lastSaveError_ = "Impossibile salvare la configurazione in " + store_.file().getFullPathName();
        firstUnsavedChange_ = lastChange_ = nowMs();
        if (!hadError) notify();
        return false;
    }
    lastSaveError_.clear();
    firstUnsavedChange_ = -1.0;
    if (hadError) notify();
    return true;
}

juce::String AppController::lastSaveError() const { return lastSaveError_; }

// ---- plugin chain -----------------------------------------------------------------------------

juce::String AppController::pluginLoadFailedText(const juce::String& pluginName) {
    if (pluginName.isEmpty()) return "Impossibile caricare il plugin.";
    return juce::String::fromUTF8("Impossibile caricare \u00ab") + pluginName + juce::String::fromUTF8("\u00bb.");
}

juce::String AppController::addPlugin(const juce::PluginDescription& description) {
    // The user reads one Italian sentence; why (the plugin format's own message, often English and
    // technical) goes to the log.
    const auto failure = [&](const juce::String& why) {
        juce::Logger::writeToLog("cannot load plugin \"" + description.name + "\" (" + description.pluginFormatName + " "
                                 + description.fileOrIdentifier + "): " + (why.isEmpty() ? "no reason given" : why));
        return pluginLoadFailedText(description.name);
    };
    juce::String error;
    auto instance = catalog_.factory()(description, kSampleRate, config_.bufferSize, error);
    if (instance == nullptr) return failure(error);
    try {
        // fixomic Voce cleans the voice before anything else touches it.
        chain_.add(std::move(instance), voice::VoiceProcessor::isVoice(description) ? 0 : -1);
    } catch (const std::exception& e) {
        return failure(e.what());
    }
    updateVoiceMicrophones();
    return {};
}

void AppController::removePlugin(int index) {
    if (auto* plugin = chain_.pluginAt(index)) {
        // A player reads its processor from the output's thread: the output stops before the processor goes.
        if (auto* voice = dynamic_cast<voice::VoiceProcessor*>(plugin)) preview_.forget(*voice);
        windows_.close(*plugin);
    }
    chain_.remove(index);
}

void AppController::movePlugin(int from, int to) { chain_.move(from, to); }

void AppController::setPluginBypassed(int index, bool bypassed) { chain_.setBypassed(index, bypassed); }

bool AppController::openEditor(int index) {
    auto* plugin = chain_.pluginAt(index);
    if (plugin == nullptr) return false;
    windows_.open(*plugin);
    return true;
}

void AppController::setEditorHooks(PluginWindows::Placement placement, std::function<void()> onClosing) {
    windows_.placement = std::move(placement);
    windows_.onClosing = std::move(onClosing);
}

juce::AudioPluginInstance* AppController::plugin(int index) const { return chain_.pluginAt(index); }

std::vector<PluginChain::SlotInfo> AppController::slots() const {
    auto slots = chain_.slots();
    for (size_t i = 0; i < slots.size(); ++i)
        if (auto* voice = dynamic_cast<voice::VoiceProcessor*>(chain_.pluginAt(static_cast<int>(i))))
            slots[i].summary = voice->chainSummary();
    return slots;
}
std::vector<juce::String> AppController::startupWarnings() const { return startupWarnings_; }

// ---- catalog ----------------------------------------------------------------------------------

std::vector<juce::PluginDescription> AppController::effects() const { return catalog_.effects(); }

void AppController::scanPlugins() {
    catalog_.scanAsync([this] { post([](AppController& c) { c.notify(); }); });
}

bool AppController::isScanning() const { return catalog_.isScanning(); }
PluginCatalog& AppController::catalog() { return catalog_; }

// ---- meters / diagnostics ---------------------------------------------------------------------

float AppController::inputPeakDb() const { return graph_.inputMeter.peakDb(); }
float AppController::outputPeakDb() const { return graph_.outputMeter.peakDb(); }
float AppController::erleDb() const { return aec_.erleDb(); }

LatencyBreakdown AppController::latency() const {
    if (auto open = backend_.latency()) return *open;
    // Same conventions as the backend: no AEC or plugin frames while globally bypassed.
    const bool processing = !config_.globalBypass;
    return {kSampleRate,
            0,
            0,
            2 * config_.bufferSize,
            processing && config_.aecEnabled ? aec_.latencySamples() : 0,
            processing ? chain_.totalLatencySamples() : 0};
}

std::vector<mac::AudioDeviceInfo> AppController::inputDevices() const { return mac::listInputDevices(); }

juce::String AppController::ioDiagnostics() const {
    juce::String text;
    if (const auto* io = backend_.io()) {
        const auto stats = io->stats();
        text << "io aggregate " << static_cast<int>(io->deviceId()) << ", "
             << juce::String(static_cast<juce::int64>(stats.callbacks)) << " callbacks, "
             << juce::String(static_cast<juce::int64>(stats.frames)) << " frames, tap "
             << (backend_.tapActive() ? "on" : "off");
    } else {
        text << "io closed";
    }
    return text << ", Core Audio restarts handled " << serviceRestarts_;
}

bool AppController::inputClipping() const { return clipWatch_.clipping(); }

// ---- microphone volume ------------------------------------------------------------------------

std::optional<mac::InputVolume> AppController::inputVolume() const {
    if (!volumeTarget_) return std::nullopt;
    return mac::inputVolume(volumeTarget_->device, volumeTarget_->element);
}

bool AppController::setInputVolume(float scalar) {
    if (!volumeTarget_ || !mac::setInputVolume(volumeTarget_->device, volumeTarget_->element, scalar)) return false;
    const bool wasClipping = clipWatch_.clipping();
    clipWatch_.reset();
    if (wasClipping) {
        juce::Logger::writeToLog("input clipping: off (volume changed)");
        notify();
    }
    return true;
}

void AppController::findInputVolume() {
    volumeTarget_.reset();
    if (config_.inputDeviceUid.isEmpty()) return;
    const auto device = mac::findDeviceByUid(config_.inputDeviceUid);
    if (!device) return;
    if (const auto element = mac::inputVolumeElement(*device, config_.inputChannel))
        volumeTarget_ = VolumeTarget{*device, *element};
}

// ---- platform services ------------------------------------------------------------------------

mac::Permission AppController::microphonePermission() const { return mac::microphonePermission(); }
mac::Permission AppController::systemAudioPermission() const { return mac::systemAudioPermission(); }

void AppController::requestMicrophone(std::function<void(bool granted)> done) {
    // The backend answers at once when there is nothing to ask: deferred either way, so the caller
    // never hears back from inside its own call, and never after destruction.
    backend_.requestMicrophone([weak = juce::WeakReference<AppController>(this), done](bool granted) {
        juce::MessageManager::callAsync([weak, done, granted] {
            if (weak.get() != nullptr && done) done(granted);
        });
    });
    post([](AppController& c) { c.notify(); });   // the prompt is up: microphoneRequestPending()
}

void AppController::requestSystemAudio(std::function<void(bool ok)> done) {
    backend_.requestSystemAudio([weak = juce::WeakReference<AppController>(this), done](bool ok) {
        juce::MessageManager::callAsync([weak, done, ok] {
            if (weak.get() != nullptr && done) done(ok);
        });
    });
    post([](AppController& c) { c.notify(); });
}

bool AppController::microphoneRequestPending() const { return backend_.microphoneRequestPending(); }
bool AppController::systemAudioRequestPending() const { return backend_.systemAudioRequestPending(); }
bool AppController::systemAudioAnswered() const { return backend_.systemAudioAnswered(); }
void AppController::openPrivacySettings(mac::PrivacyPane pane) const { mac::openPrivacySettings(pane); }
bool AppController::driverInstalled() const { return mac::driverInstalled(); }
juce::String AppController::bundledDriverVersion() const { return mac::bundledDriverVersion(); }
juce::String AppController::installedDriverVersion() const { return mac::installedDriverVersion(); }

bool AppController::driverUpdateAvailable() const {
    return mac::isDriverUpdate(bundledDriverVersion(), installedDriverVersion());
}

bool AppController::driverOperationInProgress() const { return mac::driverOperationInProgress(); }

void AppController::installDriver(DriverCompletion done) {
    // mac:: completions already run on the main queue; the weak reference keeps them out after
    // destruction.
    mac::installDriverAsync([weak = juce::WeakReference<AppController>(this), done,
                             restarts = serviceRestarts_](bool ok, juce::String error) {
        if (auto* self = weak.get()) self->driverOperationDone(ok, error, restarts, done);
    });
}

void AppController::uninstallDriver(DriverCompletion done) {
    mac::uninstallDriverAsync([weak = juce::WeakReference<AppController>(this), done,
                               restarts = serviceRestarts_](bool ok, juce::String error) {
        if (auto* self = weak.get()) self->driverOperationDone(ok, error, restarts, done);
    });
}

void AppController::driverOperationDone(bool ok, const juce::String& error, int restartsBefore,
                                        const DriverCompletion& done) {
    // A successful operation restarted coreaudiod (an uninstall with nothing installed did not, and
    // then no IO is open). Its notification normally arrived seconds ago: the old daemon dies at
    // the end of the script, the completion waits for fixomic Mic to (dis)appear. If it has not
    // been handled, handle the restart here rather than trust the open IO.
    if (ok && serviceRestarts_ == restartsBefore)
        handleServiceRestart();
    else
        engine_.onMicListChanged();   // DriverMissing <-> Idle / Running
    if (done) done(ok, error);
    notify();
}

bool AppController::launchAtLogin() const { return mac::launchAtLoginEnabled(); }

bool AppController::setLaunchAtLogin(bool enabled, juce::String& error) {
    if (!mac::setLaunchAtLogin(enabled, error)) return false;
    if (config_.launchAtLogin != enabled)
        updateConfig([enabled](Config& c) { c.launchAtLogin = enabled; });
    else
        notify();
    return true;
}

} // namespace fixomic
