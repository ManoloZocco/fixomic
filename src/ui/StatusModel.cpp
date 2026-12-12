#include "ui/StatusModel.h"

#include <algorithm>
#include <cmath>

namespace fixomic::ui {

namespace {

juce::String utf8(const char* text) { return juce::String::fromUTF8(text); }

StatusPresentation make(StatusKind kind, const juce::String& text, EngineState state) {
    return {kind, text, state};
}

juce::String italianDecimal(double value) {
    return juce::String(value, 1).replaceCharacter('.', ',');
}

EngineSnapshot starting() {
    EngineSnapshot snapshot;
    snapshot.state = EngineState::Starting;
    return snapshot;
}

double framesToMs(int frames, double sampleRate) {
    return sampleRate > 0.0 ? static_cast<double>(frames) / sampleRate * 1000.0 : 0.0;
}

} // namespace

StatusPresentation presentStatus(const EngineSnapshot& engine) {
    const auto state = engine.state;
    switch (state) {
    case EngineState::MicMissing:
        return make(StatusKind::Problem,
                    engine.micSelected ? utf8("Microfono non collegato \u2014 fixomic Mic \u00e8 in silenzio")
                                       : utf8("Nessun microfono scelto \u2014 fixomic Mic \u00e8 in silenzio"),
                    state);
    case EngineState::DriverMissing:
        return make(StatusKind::Problem, "Driver non installato", state);
    case EngineState::UnsupportedSampleRate:
        return make(StatusKind::Problem, "Questo microfono non supporta 48 kHz", state);
    case EngineState::Error:
        switch (engine.pendingPermission) {
        case PendingPermission::Microphone:
            return make(StatusKind::Waiting, "In attesa del permesso per il microfono", state);
        case PendingPermission::SystemAudio:
            return make(StatusKind::Waiting, "In attesa del permesso per l'audio di sistema", state);
        case PendingPermission::None:
            break;
        }
        return make(StatusKind::Problem,
                    engine.lastError.isEmpty() ? juce::String("Errore") : utf8("Errore \u2014 ") + engine.lastError,
                    state);
    case EngineState::Idle:
    case EngineState::Starting:
    case EngineState::Running:
        break;
    }

    if (engine.previewing)
        return make(StatusKind::Bypass, "fixomic Mic in silenzio: stai riascoltando la tua voce", state);
    if (engine.globalBypass) return make(StatusKind::Bypass, utf8("Bypass \u2014 audio non elaborato"), state);
    switch (state) {
    case EngineState::Running: return make(StatusKind::Active, "Attivo", state);
    case EngineState::Starting: return make(StatusKind::Waiting, utf8("Avvio\u2026"), state);
    case EngineState::Idle:
    case EngineState::MicMissing:
    case EngineState::DriverMissing:
    case EngineState::UnsupportedSampleRate:
    case EngineState::Error:
        break;
    }
    return make(StatusKind::Waiting, utf8("In attesa \u2014 nessuna app usa fixomic Mic"), state);
}

juce::String voiceNoAudioReason(const EngineSnapshot& engine) {
    auto withoutPreview = engine;   // the preview is no reason for missing audio, and says nothing of the engine
    withoutPreview.previewing = false;
    const auto status = presentStatus(withoutPreview);
    const bool prompt = status.kind == StatusKind::Waiting && engine.state == EngineState::Error;
    if (status.kind == StatusKind::Problem || status.kind == StatusKind::Bypass || prompt) return status.text;
    return {};
}

juce::String voiceInactiveReason(bool slotBypassed, bool globalBypass) {
    if (globalBypass) return "Spegni Bypass nel pannello per registrare";
    if (slotBypassed) return "Attiva fixomic Voce nella catena per registrare";
    return {};
}

// ---- StatusModel ------------------------------------------------------------------------------

StatusModel::StatusModel(double driverMissingHoldSeconds)
    : hold_(driverMissingHoldSeconds), shown_(presentStatus(starting())) {}

const StatusPresentation& StatusModel::update(const EngineSnapshot& engine, double nowSeconds) {
    if (engine.state != EngineState::DriverMissing) {
        driverMissingSince_.reset();
        shown_ = presentStatus(engine);
        return shown_;
    }
    if (!driverMissingSince_) driverMissingSince_ = nowSeconds;
    if (nowSeconds - *driverMissingSince_ >= hold_) shown_ = presentStatus(engine);
    return shown_;
}

const StatusPresentation& StatusModel::current() const { return shown_; }

std::optional<double> StatusModel::recheckAt() const {
    if (!driverMissingSince_ || shown_.state == EngineState::DriverMissing) return std::nullopt;
    return *driverMissingSince_ + hold_;
}

// ---- route strip ------------------------------------------------------------------------------

RouteStrip routeFor(const StatusPresentation& status, const RouteInputs& inputs) {
    RouteStrip route;
    route.line = status.kind;
    switch (status.kind) {
    case StatusKind::Problem:
        if (status.state == EngineState::MicMissing || status.state == EngineState::UnsupportedSampleRate)
            route.microphone = StationState::Closed;
        else if (status.state == EngineState::DriverMissing)
            route.output = StationState::Closed;
        break;
    case StatusKind::Active:
        route.microphone = route.output = StationState::InService;
        if (inputs.aecEnabled && !inputs.aecWarning) route.echo = StationState::InService;
        if (inputs.chainProcessing) route.chain = StationState::InService;
        break;
    case StatusKind::Bypass:
        if (status.state == EngineState::Running) route.microphone = route.output = StationState::InService;
        break;
    case StatusKind::Waiting:
        break;
    }
    return route;
}

// ---- notices ----------------------------------------------------------------------------------

std::vector<Notice> collectNotices(const juce::String& lastWarning, std::optional<mac::PrivacyPane> warningPane,
                                   const std::vector<juce::String>& startupWarnings) {
    std::vector<Notice> notices;
    if (lastWarning.isNotEmpty()) notices.push_back({lastWarning, warningPane});

    juce::StringArray startup;
    for (const auto& warning : startupWarnings)
        if (warning.isNotEmpty()) startup.add(warning);
    if (startup.size() <= kMaxStartupNotices) {
        for (const auto& warning : startup) notices.push_back({warning, std::nullopt});
    } else {
        const auto text = juce::String(startup.size()) + utf8(" avvisi all\u2019avvio: ") + startup.joinIntoString("; ");
        notices.push_back({text, std::nullopt, kMergedNoticeMaxLines});
    }
    return notices;
}

// ---- input clipping ---------------------------------------------------------------------------

juce::String clippingNoticeText(bool adjustable) {
    const auto text = utf8("Il microfono satura: chi ti ascolta sente la voce distorta.");
    return adjustable ? text : text + " Abbassa il volume dal microfono o dalla sua app.";
}

// ---- formatting -------------------------------------------------------------------------------

juce::String formatVolume(float scalar, std::optional<float> decibels) {
    if (!decibels || !std::isfinite(*decibels))
        return juce::String(static_cast<int>(std::lround(juce::jlimit(0.0f, 1.0f, scalar) * 100.0f))) + "%";
    const long db = std::lround(*decibels);
    if (db == 0) return "0 dB";
    return (db > 0 ? juce::String("+") : utf8("\u2212")) + juce::String(std::labs(db)) + " dB";
}

juce::String formatMs(double milliseconds) { return italianDecimal(milliseconds) + " ms"; }

juce::String formatLatencyTotal(const LatencyBreakdown& latency) { return formatMs(latency.totalMs()); }

juce::String formatLatencyDetail(const LatencyBreakdown& latency) {
    const double rate = latency.sampleRate;
    const auto part = [rate](int frames) { return italianDecimal(framesToMs(frames, rate)); };
    const juce::String dot = utf8(" \u00b7 ");
    return "Buffer " + part(latency.bufferFrames) + dot + "eco " + part(latency.aecFrames) + dot + "plugin "
           + part(latency.pluginFrames) + dot + "dispositivi "
           + part(latency.inputDeviceFrames + latency.outputDeviceFrames) + " ms";
}

juce::String formatErle(float erleDb) {
    if (!std::isfinite(erleDb)) return utf8("\u2014");
    return juce::String(static_cast<int>(std::lround(std::max(0.0f, erleDb)))) + " dB";
}

float meterFraction(float peakDb) {
    if (!(peakDb > kMeterFloorDb)) return 0.0f;   // also NAN
    return std::min(1.0f, (peakDb - kMeterFloorDb) / -kMeterFloorDb);
}

} // namespace fixomic::ui
