# Prova la tua voce — Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** fixomic Voce registra la voce (alla fine di «Impara» e in una registrazione libera fino a 30 s) e la fa
riascoltare in loop come *Originale* o *Con fixomic Voce*, con le regolazioni in diretta; mentre suona, fixomic Mic
è in silenzio.

**Architecture:** l'elaborazione di Voce esce da `processBlock()` in un `VoiceCore` riusabile; un `PreviewPlayer`
(logica pura, testabile offline) suona la registrazione attraverso un secondo `VoiceCore` che legge gli stessi
parametri atomici; un `PreviewOutput` (AVAudioEngine) lo porta all'uscita del Mac; un `PreviewController` nell'app
coordina lettore, silenzio di fixomic Mic (`ProcessingGraph`) e avviso del tap, e l'editor lo raggiunge attraverso
l'interfaccia `voice::Preview` registrata da `AppController`, come la factory dell'editor.

**Tech Stack:** C++20, JUCE 8.0.17, Objective-C++ con ARC per `src/platform/mac`, AVFoundation (già collegato),
Catch2.

**Spec:** `docs/superpowers/specs/2026-12-12-prova-la-voce-design.md`

**Esecuzione:** nel worktree `.claude/worktrees/voce`, che ha già le build (`build/` Debug,
`build-release/`). Prima di iniziare: nella cartella principale `git switch main`, poi nel worktree
`git switch feat/prova-voce`. Comandi: `cmake --build build --target fixomic_tests -j8`, poi
`./build/fixomic_tests "<nome del test>"`.

## Global Constraints

- C++20, JUCE 8, thread audio real-time safe: niente allocazioni, lock, log o eccezioni in `processBlock()`,
  `VoiceCore::process()`, `PreviewPlayer::render()`, `ProcessingGraph::process()`.
- Solo 48 kHz nel motore; interfaccia in italiano, codice e commenti in inglese; nessuna finestra modale di
  sistema; stile di `DESIGN.md`, chiaro e scuro.
- La voce inviata alle app resta identica, campione per campione, fuori dal silenzio voluto durante il
  riascolto.
- Massimo 30 s di registrazione (`kMaxRecordingSeconds = 30.0`), minimo utile 1 s (`kMinRecordingSeconds = 1.0`);
  timeout senza audio 5 s (`kLearnAudioTimeoutSeconds`, già esistente).
- Registrazioni solo in memoria: mai su disco, mai nello stato salvato.
- Dissolvenze: 480 campioni (10 ms a 48 kHz) per avvio, stop, scambio di versione e punto di ripresa; il lettore
  parte con 960 campioni (20 ms) di silenzio; il silenzio di fixomic Mic sfuma in 480 campioni e si toglie
  100 ms dopo che il lettore ha smesso di suonare.
- Testi esatti (italiano, Unicode come scritti):
  - avviso in chiamata: «Mentre ascolti, chi è in chiamata non ti sente»
  - avviso senza app: «Mentre ascolti, fixomic Mic è in silenzio»
  - stato del pannello: «fixomic Mic in silenzio: stai riascoltando la tua voce»
  - Voce disattivato nella catena: «Attiva fixomic Voce nella catena per registrare»
  - Bypass globale: «Spegni Bypass nel pannello per registrare»
  - ascolto con Voce spento: «fixomic Voce è disattivato: in chiamata non si sente»
  - registrazione troppo breve: «Registrazione troppo breve: almeno 1 secondo»
  - spiegazione della sezione: «Registra una frase qualsiasi e ascolta la differenza mentre regoli»
  - titoli e pulsanti: «Prova la tua voce», «Registra», «Stop», «Nuova registrazione», «Originale»,
    «Con fixomic Voce», «Ascolta:»
  - tempi: «0:04 / 0:10» (minuti senza zero iniziale, secondi a due cifre, troncati)

## Review Focus

- **L'uscita cambia mentre suona** (cuffie staccate o collegate): niente crash né colpi; la riproduzione riparte
  sull'uscita nuova o si ferma, e fixomic Mic torna a suonare. → test in Task 6 e Task 7.
- **Lo slot di Voce viene tolto mentre suona**: il lettore si ferma prima che il processore sparisca (nessun uso
  dopo la distruzione, verificato con la build ASan). → test in Task 8.
- **Il microfono smette di mandare audio a metà registrazione** (dispositivo perso, motore fermo): dopo 5 s la
  registrazione si chiude tenendo quanto registrato se è almeno 1 s. → test in Task 2.
- **Una registrazione tutta silenzio digitale o più corta di 1 s**: messaggio chiaro, nessuna registrazione
  tenuta. → test in Task 2.
- **fixomic esce dal primo piano o viene chiuso mentre suona**: riproduzione ferma e silenzio tolto, mai un
  fixomic Mic muto senza riproduzione. → test in Task 7.

---

### Task 1: `VoiceCore`, l'elaborazione di Voce riusabile

**Files:**
- Create: `src/voice/VoiceCore.h`, `src/voice/VoiceCore.cpp`
- Modify: `src/voice/VoiceProcessor.h` (membri audio sostituiti da `VoiceCore core_`), `src/voice/VoiceProcessor.cpp:196-300`
  (`prepareModules`, `processBlock`, `resetNonFiniteModules`, `meters`), `CMakeLists.txt` (sorgente in `fixomic_core`)
- Test: `tests/VoiceProcessorTests.cpp`

**Interfaces:**
- Produces:
  - `class fixomic::voice::VoiceCore` con `int prepare(double sampleRate, int maxBlock)` (restituisce la latenza
    in campioni, gate + limiter), `void process(float* io, int n, const VoiceSettings& settings) noexcept`
    (sanifica l'ingresso, consegna i parametri ai moduli solo se cambiati, elabora a pezzi di `maxBlock`,
    azzera i moduli non finiti), `void reset() noexcept`, `int latencySamples() const noexcept`,
    `float gateDb() const noexcept`, `bool gateOpen() const noexcept`, `float compDb() const noexcept`,
    `float essDb() const noexcept`, `float limDb() const noexcept`, `int parameterUpdates() const noexcept`.
  - `VoiceSettings VoiceProcessor::currentSettings() const noexcept`: i parametri dagli atomici, da qualsiasi thread.

- [ ] **Step 1: Cattura l'uscita di oggi.** Aggiungi un test temporaneo `"[.golden]"` che elabora 10 s di
  `reading()` (seed 7, `scaleToRmsDb(-26)`) più `pinkNoise(-60 dB)` a blocchi di 480 con il preset di default e
  scrive i float in `$FIXOMIC_GOLDEN_OUT`. Compila e lancia:
  `FIXOMIC_GOLDEN_OUT="$TMPDIR/golden-before.raw" ./build/fixomic_tests "[.golden]"`.
- [ ] **Step 2: Scrivi il test che fallisce**

```cpp
TEST_CASE("VoiceCore gives the same output as the processor for the same input and settings", "[voice]") {
    auto p = makeProcessor();                       // 48 kHz, blocks of 480
    VoiceCore core;
    REQUIRE(core.prepare(48000.0, 480) == p->getLatencySamples());
    auto input = testReading();                     // the signal of Step 1 (helper in this file)
    std::vector<float> viaCore = input;
    for (int start = 0; start < (int)input.size(); start += 480)
        core.process(viaCore.data() + start, 480, p->currentSettings());
    const auto viaProcessor = processInBlocks(*p, input, 480);   // helper in this file
    CHECK(viaCore == viaProcessor);                 // bit for bit
}
```

- [ ] **Step 3: Verifica che fallisca** (non compila: `VoiceCore` non esiste).
- [ ] **Step 4: Implementa `VoiceCore`** spostando in esso `gate_`, `eq_`, `comp_`, `ess_`, `lim_`,
  `inputLevelDb_`, `appliedSettings_`, `settingsApplied_`, `moduleParameterUpdates_` e la logica di
  `processBlock()` da «Parameters -> settings -> modules» a `resetNonFiniteModules()` compresi.
  `processBlock()` resta: picco d'ingresso, cattura (prima della sanificazione, come oggi),
  `core_.process(io, n, currentSettings())`, picco d'uscita, copia sugli altri canali.
  `moduleParameterUpdatesForTesting()` legge `core_.parameterUpdates()`.
- [ ] **Step 5: Verifica.** Il test dello Step 2 e tutti i `[voice]` passano. Rilancia la cattura con
  `golden-after.raw` e controlla `cmp golden-before.raw golden-after.raw` (nessun output). Togli il test
  temporaneo.
- [ ] **Step 6: Commit** — `refactor(voice): Voce's processing in a VoiceCore that a second player can run`

### Task 2: la registrazione libera nel processore

**Files:**
- Modify: `src/voice/VoiceProcessor.h`, `src/voice/VoiceProcessor.cpp` (sezione «Impara»)
- Test: `tests/VoiceProcessorTests.cpp`

**Interfaces:**
- Consumes: il meccanismo di cattura di «Impara» (`Capture`, `capture_`, `captureInUse_`, `withdrawCapture()`,
  `learnTimer_`, `clock_`).
- Produces (in `fixomic::voice`):
  - `struct Recording { std::vector<float> samples; double sampleRate = 48000.0; };`
  - `enum class RecordPhase { idle, waitingForAudio, recording, failed };`
  - `struct RecordStatus { RecordPhase phase = RecordPhase::idle; double seconds = 0.0; float levelDb = -200.0f; juce::String message; };`
  - `inline constexpr double kMaxRecordingSeconds = 30.0, kMinRecordingSeconds = 1.0;`
  - in `VoiceProcessor`: `void startRecording()` (nessun effetto mentre «Impara» cattura o analizza),
    `void stopRecording()`, `RecordStatus recordStatus() const`, `bool isRecording() const` (waitingForAudio o
    recording), `bool isCapturing() const` (`isLearning() || isRecording()`),
    `std::shared_ptr<const Recording> recording() const` (nullptr se nessuna),
    `void setInactiveReason(const juce::String&)`, `juce::String inactiveReason() const`.
  - `startLearn()` annulla una registrazione in corso senza tenerla.
  - `setNoAudioReason()` vale anche per la registrazione.

- [ ] **Step 1: Scrivi i test che falliscono**

```cpp
TEST_CASE("Recording keeps what processBlock heard, up to 30 s, raw", "[voice]") {
    // startRecording(), 2 s of a 0.5 sine in blocks of 480, stopRecording():
    //   recordStatus().phase == idle; recording()->samples.size() == 96000;
    //   samples equal the input (before any processing); recording()->sampleRate == 48000.
    // 31 s fed without stopRecording(): after pumpLearnForTesting() phase == idle and size == 1440000.
}
TEST_CASE("Recording shorter than a second is not kept", "[voice]") {
    // 0.5 s then stopRecording(): phase == failed,
    //   message == "Registrazione troppo breve: almeno 1 secondo", recording() == nullptr.
}
TEST_CASE("Recording gives up without audio and keeps what it had when audio stops", "[voice]") {
    // No block for 5 s (setClockForTesting): phase == failed, message == learnNoAudioMessage(reason set
    //   with setNoAudioReason), recording() == nullptr, isCapturing() == false.
    // 2 s of audio, then 5 s without: phase == idle, recording() has 96000 samples.
    // All digital silence for 2 s, then stopRecording(): failed with learnNoAudioMessage(""), nothing kept.
}
TEST_CASE("Recording and Learn exclude each other", "[voice]") {
    // startLearn(); startRecording(): isRecording() == false.
    // startRecording(); startLearn(): isRecording() == false, isLearning() == true, recording() unchanged.
    // isCapturing() is true in both cases.
}
TEST_CASE("A new recording replaces the previous one and the state never holds it", "[voice]") {
    // two recordings: recording() is the second; getStateInformation() has no "Recording" element
    //   and is the same size with or without a recording.
}
TEST_CASE("Recording does not allocate on the audio thread", "[voice]") {
    // startCountingAllocations() around processBlock() while recording == 0 allocations.
}
```

- [ ] **Step 2: Verifica che falliscano** (non compilano).
- [ ] **Step 3: Implementa.** `startRecording()` alloca sul thread dei messaggi un `Capture` di
  `kMaxRecordingSeconds × sampleRate` e lo pubblica con `capture_`, come `startLearn()`. Il timer di «Impara»
  (50 ms) guida anche la registrazione: avanzamento, livello (`learnLevelDb_`), stop automatico a buffer pieno,
  timeout di 5 s senza audio nuovo. Alla fine i campioni scritti diventano un nuovo
  `std::shared_ptr<const Recording>` (copiati alla lunghezza scritta, sul thread dei messaggi) se durano almeno
  `kMinRecordingSeconds` e non sono tutti sotto −120 dBFS.
- [ ] **Step 4: Verifica che passino** — `./build/fixomic_tests "[voice]"`.
- [ ] **Step 5: Commit** — `feat(voice): record up to 30 s of the plugin input for Prova la tua voce`

### Task 3: «Impara» tiene la lettura come registrazione

**Files:**
- Modify: `src/voice/VoiceProcessor.cpp` (`updateLearn`, `applyLearn`)
- Test: `tests/VoiceProcessorTests.cpp`

**Interfaces:**
- Consumes: `Recording`, `recording()` del Task 2.
- Produces: dopo un «Impara» riuscito `recording()` contiene i campioni della lettura (dopo i
  `learnSilenceSamples_`), alla frequenza di «Impara».

- [ ] **Step 1: Scrivi il test che fallisce**

```cpp
TEST_CASE("A successful Learn leaves its reading as the recording", "[voice]") {
    // As "Learn captures from processBlock and applies the result": after the done phase,
    //   recording()->samples equals the speech part fed (kLearnSpeechSeconds × 48000 samples).
    // undoLearn(): recording() is unchanged. cancelLearn() after done: unchanged.
    // A failed Learn (no audio): recording() is what it was before (nullptr or the earlier one).
}
```

- [ ] **Step 2: Verifica che fallisca.**
- [ ] **Step 3: Implementa.** In `updateLearn()` prendi `analysis_->capture` prima di `analysis_.reset()`; se
  l'esito è riuscito, `applyLearn()` pubblica la lettura come `Recording`.
- [ ] **Step 4: Verifica che passi**, insieme a tutti i `[voice]`.
- [ ] **Step 5: Commit** — `feat(voice): Learn keeps its reading for the before and after comparison`

### Task 4: `PreviewPlayer`, il lettore in loop

**Files:**
- Create: `src/voice/PreviewPlayer.h`, `src/voice/PreviewPlayer.cpp`; `CMakeLists.txt`
- Test: `tests/PreviewPlayerTests.cpp` (nuovo, in `fixomic_tests`)

**Interfaces:**
- Consumes: `VoiceCore` (Task 1), `Recording` e `VoiceProcessor::currentSettings()` (Task 1–2).
- Produces:
  - `enum class PreviewVersion { original, voice };` (in `src/voice/PreviewPlayer.h`)
  - `class PreviewPlayer` con `static constexpr int kFadeSamples = 480, kStartSilenceSamples = 960;`
    - `explicit PreviewPlayer(const VoiceProcessor&)` (ne legge solo `currentSettings()`);
    - thread dei messaggi: `void start(std::shared_ptr<const Recording>, PreviewVersion)` (solo da fermo:
      prepara un `VoiceCore` alla frequenza della registrazione, posizione 0), `void setVersion(PreviewVersion)`,
      `void requestStop()`, `bool isPlaying() const` (falso quando la dissolvenza di stop è finita),
      `PreviewVersion version() const`, `double positionSeconds() const`, `double lengthSeconds() const`;
    - thread di uscita: `void render(float* out, int n) noexcept`.

- [ ] **Step 1: Scrivi i test che falliscono**

```cpp
TEST_CASE("PreviewPlayer starts after 20 ms of silence and fades in over 10 ms", "[preview]") {
    // recording: 2 s of 0.5 DC; version original; render 4800 samples:
    //   out[0..959] == 0; out[960 + 479] < 0.5f; out[960 + 480 + 144 + 10] == 0.5f (past the latency).
}
TEST_CASE("PreviewPlayer's voice version equals VoiceCore on the same recording", "[preview]") {
    // version voice, render the length + 960 + latency: from sample 960 + 480 on (past the fade-in), the output
    //   equals a VoiceCore fed the recording with the same settings, shifted by kStartSilenceSamples.
}
TEST_CASE("PreviewPlayer aligns the original with Voce's latency and switches at the same point", "[preview]") {
    // recording: an impulse at 1 s. original: impulse out at 960 + 48000 + latencySamples.
    // setVersion(voice) mid-way: the output crossfades over 480 samples; positionSeconds() does not jump.
}
TEST_CASE("PreviewPlayer loops with a dip of 10 ms and no step", "[preview]") {
    // 1 s DC recording, original, render 3 s: max |out[i] - out[i-1]| <= 0.5f / 480 * 1.01f everywhere.
}
TEST_CASE("PreviewPlayer hears a parameter change within one block", "[preview]") {
    // voice, render 0.5 s; set the compressor makeup +6 dB through the processor's parameter;
    //   the RMS of the next 4800 samples rises by more than 5 dB.
}
TEST_CASE("PreviewPlayer stops with a 10 ms fade and then outputs silence", "[preview]") {
    // requestStop(): isPlaying() stays true for 480 samples of render, then false; later output == 0.
}
TEST_CASE("PreviewPlayer does not allocate while rendering", "[preview]") {
    // startCountingAllocations() around render() == 0, including a version switch and a loop wrap.
}
```

- [ ] **Step 2: Verifica che falliscano.**
- [ ] **Step 3: Implementa.** Algoritmo di `render()`, per campione: indice d'ingresso `i` che gira sulla
  registrazione; il `VoiceCore` riceve sempre `rec[i]` (anche mentre suona l'originale, così il cambio non ha
  transitori); posizione d'uscita `p = (i - L) mod len` con `L = latencySamples()`; originale `= rec[p]`;
  uscita `= mix(originale, voce)` con il peso che si sposta di `1/kFadeSamples` per campione verso la versione
  chiesta; guadagno di ripresa che scende negli ultimi `kFadeSamples` di `p` e risale nei primi; guadagno di
  avvio (dopo `kStartSilenceSamples` di zeri) e di stop lineari su `kFadeSamples`. Lo stato chiesto (versione,
  stop) passa per atomici; posizione e fine per atomici letti dal thread dei messaggi.
- [ ] **Step 4: Verifica che passino** — `./build/fixomic_tests "[preview]"`.
- [ ] **Step 5: Commit** — `feat(voice): a looping player of the recording, original or through a second VoiceCore`

### Task 5: fixomic Mic in silenzio e l'avviso del tap

**Files:**
- Modify: `src/dsp/ProcessingGraph.h`, `src/dsp/ProcessingGraph.cpp`; `src/platform/mac/MacEngineBackend.h`,
  `src/platform/mac/MacEngineBackend.mm` (timer del `TapSilenceWatch`)
- Test: `tests/ProcessingGraphTests.cpp`, `tests/MacEngineTests.mm`

**Interfaces:**
- Produces:
  - `void ProcessingGraph::setPreviewMute(bool) noexcept` (da qualsiasi thread),
    `bool ProcessingGraph::previewMuted() const noexcept` (vero quando il guadagno è arrivato a 0),
    `static constexpr int kPreviewMuteFadeSamples = 480;`
  - `void MacEngineBackend::setOwnPlaybackActive(bool)` (thread dei messaggi): mentre è vero, i secondi di uscita
    attiva non contano per il `TapSilenceWatch`.

- [ ] **Step 1: Scrivi i test che falliscono**

```cpp
TEST_CASE("Preview mute fades the graph's output to silence and back", "[graph]") {
    // mic = 0.5 DC, bypass off: setPreviewMute(true) -> next 480 samples fall linearly, then 0;
    //   outputMeter reads silence; previewMuted() == true. setPreviewMute(false) -> back to 0.5 over 480.
    // Also with setBypass(true). The AEC and the chain keep processing (chain sees the mic).
}
```

```objc
TEST_CASE("Own playback does not count toward the system audio silence warning", "[mac]") {
    // outputRunning() == true, tap silent, setOwnPlaybackActive(true): no SystemAudioSilent warning after
    //   TapSilenceWatch::kSilentSeconds + 1 s of timer ticks; with false the warning comes as today.
}
```

- [ ] **Step 2: Verifica che falliscano.**
- [ ] **Step 3: Implementa.** Il guadagno del silenzio si applica dopo `applyStartupGain()` e prima di
  `sanitize()` e del misuratore d'uscita, in tutti i rami di `process()`. Nel backend, il timer passa a
  `watch.update()` `running && !ownPlayback_`.
- [ ] **Step 4: Verifica che passino**, con tutti i `[graph]` e `[mac]`.
- [ ] **Step 5: Commit** — `feat(engine): silence fixomic Mic on request, and keep own playback out of the tap watch`

### Task 6: `PreviewOutput`, l'uscita del Mac

**Files:**
- Create: `src/voice/PreviewSink.h`; `src/platform/mac/PreviewOutput.h`, `src/platform/mac/PreviewOutput.mm`
  (nella lista ARC di `CMakeLists.txt`)
- Test: `tests/PlatformServicesTests.mm`

**Interfaces:**
- Produces:
  - `class fixomic::voice::PreviewSink` (interfaccia): `using Render = std::function<void(float* mono, int n)>;`
    `virtual bool start(double sampleRate, Render) = 0;` `virtual void stop() = 0;` (sincrono: nessuna chiamata a
    `Render` dopo il ritorno) `virtual bool isRunning() const = 0;`
    `std::function<void()> onStopped;` (l'uscita si è fermata da sola, sul thread dei messaggi).
  - `class fixomic::mac::PreviewOutput final : public voice::PreviewSink`: `AVAudioEngine` con un
    `AVAudioSourceNode` mono alla frequenza data, collegato a `mainMixerNode` (che converte alla frequenza
    dell'uscita e porta il mono sui due canali). Alla `AVAudioEngineConfigurationChangeNotification` riparte
    sull'uscita nuova; se non riparte chiama `onStopped`.

- [ ] **Step 1: Scrivi i test che falliscono** (silenziosi: il render scrive zeri)

```objc
TEST_CASE("PreviewOutput calls the render while running and never after stop", "[mac]") {
    // start(48000, render that counts calls and writes zeros) == true; within 1 s calls > 0;
    //   stop(); count after 200 ms == count right after stop(); isRunning() == false.
}
TEST_CASE("PreviewOutput survives a configuration change", "[mac]") {
    // post AVAudioEngineConfigurationChangeNotification for its engine: still running (calls go on)
    //   or onStopped called once; never both, never a crash.
}
```

- [ ] **Step 2: Verifica che falliscano.**
- [ ] **Step 3: Implementa** come in *Interfaces*.
- [ ] **Step 4: Verifica che passino.**
- [ ] **Step 5: Commit** — `feat(mac): play the preview on the Mac's output with AVAudioEngine`

### Task 7: `voice::Preview` e `PreviewController`

**Files:**
- Create: `src/voice/Preview.h`, `src/voice/Preview.cpp`; `src/app/PreviewController.h`,
  `src/app/PreviewController.cpp`; `CMakeLists.txt`
- Test: `tests/PreviewControllerTests.cpp` (nuovo)

**Interfaces:**
- Consumes: `PreviewPlayer`, `PreviewVersion` (Task 4); `PreviewSink` (Task 6); `recording()` (Task 2).
- Produces:
  - in `src/voice/Preview.h`: `struct PreviewState { bool playing = false; PreviewVersion version = PreviewVersion::original; double positionSeconds = 0.0; double lengthSeconds = 0.0; bool callListening = false; };`
    `class Preview` con `virtual void toggle(VoiceProcessor&, PreviewVersion) = 0;` (suona la registrazione del
    processore; se suona già l'altra versione la scambia; se suona già quella, si ferma; prima ferma un altro
    processore), `virtual void stop() = 0;`, `virtual PreviewState state(const VoiceProcessor&) const = 0;`;
    `void setPreview(Preview*) noexcept;` `Preview* preview() noexcept;` (nullptr: pulsanti disattivati).
  - `class fixomic::PreviewController final : public voice::Preview, private juce::Timer` con
    `struct Hooks { std::function<void(bool muted)> mute; std::function<bool()> callListening; };`,
    `PreviewController(std::unique_ptr<voice::PreviewSink>, Hooks)`, `void forget(const voice::VoiceProcessor&)`
    (ferma subito, senza dissolvenza, se suona quel processore), `void appActiveChanged(bool active)` (falso →
    `stop()`), `bool previewing() const` (silenzio attivo: dalla prima `toggle()` fino al rilascio),
    `static constexpr int kUnmuteDelayMs = 100;`. Distruttore: ferma l'uscita e toglie il silenzio.

- [ ] **Step 1: Scrivi i test che falliscono** (con un `FakeSink` che chiama `Render` a mano)

```cpp
TEST_CASE("PreviewController mutes before playing and unmutes 100 ms after the player stops", "[preview]") {
    // toggle(p, original): hooks.mute(true) before sink.start(); previewing() == true.
    // stop(): sink renders the fade; once the player is silent, sink.stop(); mute(false) only after
    //   kUnmuteDelayMs (pump the message loop); previewing() == false afterwards.
}
TEST_CASE("PreviewController toggles, switches version and plays one processor at a time", "[preview]") {
    // toggle(p, original); toggle(p, voice): still one start, state(p).version == voice.
    // toggle(p, voice): stops. toggle(q, original) while p plays: p's state.playing false, q's true.
}
TEST_CASE("PreviewController does nothing without a recording", "[preview]") {
    // processor with recording() == nullptr: toggle() never calls sink.start() nor mute(true).
}
TEST_CASE("PreviewController stops when fixomic leaves the foreground or the sink stops", "[preview]") {
    // appActiveChanged(false) while playing -> stopped, unmuted. sink.onStopped() -> stopped, unmuted.
}
TEST_CASE("PreviewController forgets a processor at once and unmutes when destroyed", "[preview]") {
    // forget(p) while playing: sink.stop() called before returning, state(p).playing == false.
    // destroying the controller while playing: mute(false) called, sink stopped.
}
```

- [ ] **Step 2: Verifica che falliscano.**
- [ ] **Step 3: Implementa.** Il timer (circa 30 Hz, solo mentre serve) controlla `player.isPlaying()`:
  quando è falso ferma il sink e, dopo `kUnmuteDelayMs`, chiama `mute(false)`. `state()` legge posizione e
  durata dal lettore; `callListening` da `Hooks`.
- [ ] **Step 4: Verifica che passino.**
- [ ] **Step 5: Commit** — `feat(app): a preview controller that silences fixomic Mic while the voice plays`

### Task 8: collegamento in `AppController`

**Files:**
- Modify: `src/voice/VoiceChain.h`, `src/voice/VoiceChain.cpp`; `src/ui/StatusModel.h`, `src/ui/StatusModel.cpp`;
  `src/app/AppController.h`, `src/app/AppController.cpp`
- Test: `tests/VoiceChainTests.cpp`, `tests/UiModelTests.cpp`, `tests/VoiceEditorTests.cpp` (sezione app)

**Interfaces:**
- Consumes: `isCapturing()`, `setInactiveReason()`, `setNoAudioReason()` (Task 2); `PreviewController` (Task 7);
  `ProcessingGraph::setPreviewMute()`, `MacEngineBackend::setOwnPlaybackActive()` (Task 5);
  `mac::PreviewOutput` (Task 6); `mac::AppActivationObserver`.
- Produces:
  - `bool voice::anyVoiceCapturing(const std::vector<VoiceProcessor*>&)`;
    `struct voice::VoiceSlot { VoiceProcessor* voice; bool bypassed; };`
    `std::vector<VoiceSlot> voice::voiceSlots(const PluginChain&)`.
  - `juce::String ui::voiceInactiveReason(bool slotBypassed, bool globalBypass)` (globale prima dello slot;
    "" se attivo); `EngineSnapshot::previewing` e, in `presentStatus()`, dopo i problemi e i permessi in attesa e
    prima del Bypass globale: `{StatusKind::Bypass, "fixomic Mic in silenzio: stai riascoltando la tua voce"}`.

- [ ] **Step 1: Scrivi i test che falliscono**

```cpp
TEST_CASE("voiceInactiveReason names the global bypass first", "[ui]") {
    // (false,false) == ""; (true,false) == "Attiva fixomic Voce nella catena per registrare";
    // (true,true) and (false,true) == "Spegni Bypass nel pannello per registrare".
}
TEST_CASE("The panel says fixomic Mic is silent while the voice plays", "[ui]") {
    // previewing, Running -> Bypass kind and the text above; MicMissing still wins; previewing beats globalBypass.
}
TEST_CASE("voiceSlots reports each Voce with its bypass", "[voice]") { /* two Voce, one bypassed */ }
TEST_CASE("The app keeps the microphone open while Voce records and tells it why it may not", "[gui][voice]") {
    // AppController with a Voce in the chain: startRecording() -> after a tick, the engine has demand;
    //   setPluginBypassed(slot, true) -> after a tick inactiveReason() == the slot text.
    //   voice::preview() != nullptr while the controller lives, nullptr after.
}
TEST_CASE("Removing a Voce that is playing stops the preview first", "[gui][voice]") {
    // a recording, toggle(original), removePlugin(slot): no crash under ASan; previewing() false after
    //   the unmute delay.
}
```

- [ ] **Step 2: Verifica che falliscano.**
- [ ] **Step 3: Implementa.** `learnDemand_` diventa `captureDemand_` da `anyVoiceCapturing()`; il motivo senza
  audio va a ogni voce che cattura; ogni tick imposta `setInactiveReason()` dagli slot e da
  `config_.globalBypass`; se una voce cattura, `preview_.stop()`. `AppController` possiede
  `PreviewController preview_` (con `mac::PreviewOutput`; `mute` = `graph_.setPreviewMute()` +
  `backend_.setOwnPlaybackActive()` + `notify()`; `callListening` = `appDemand_`), lo registra con
  `voice::setPreview()` nel costruttore e lo toglie nel distruttore prima di `windows_.closeAll()`;
  `removePlugin()` chiama `preview_.forget()` prima di chiudere la finestra; `windows_.onClosed` ferma la
  riproduzione se era quel processore e, se quel processore sta registrando, chiama `stopRecording()` (tiene
  quanto registrato); un `mac::AppActivationObserver` chiama `preview_.appActiveChanged()`;
  `engineSnapshot().previewing = preview_.previewing()`.
- [ ] **Step 4: Verifica che passino**, poi tutta la suite e la build ASan (`build-asan`) per i `[gui][voice]`.
- [ ] **Step 5: Commit** — `feat(app): wire the voice preview, its silence and the recording's microphone`

### Task 9: l'interfaccia nella finestra di Voce

**Files:**
- Create: `src/ui/VoiceListen.h`, `src/ui/VoiceListen.cpp` (in `fixomic_app_lib`)
- Modify: `src/ui/VoiceEditor.h`, `src/ui/VoiceEditor.cpp` (`Content`: riga *Ascolta* nella vista `done`, sezione
  sotto «Impara», `refresh()`, `layOut()`)
- Test: `tests/VoiceEditorTests.cpp`; schermate `docs/screenshots/voice-editor-*.png` (rigenerate)

**Interfaces:**
- Consumes: `voice::preview()`, `PreviewState`, `PreviewVersion` (Task 7); `recordStatus()`, `recording()`,
  `startRecording()`, `stopRecording()`, `inactiveReason()` (Task 2).
- Produces:
  - `juce::String ui::formatPlayTime(double positionSeconds, double lengthSeconds)` («0:04 / 0:10»);
    `juce::String ui::previewWarning(bool callListening)`;
  - `class ui::ListenRow` (*Originale*, *Con fixomic Voce*, barra della posizione, tempo, riga d'avviso) con
    `void refresh(voice::VoiceProcessor&)`; `class ui::TryVoiceSection` (titolo, spiegazione, i tre stati, una
    `ListenRow`) con `void refresh(voice::VoiceProcessor&)` e `std::function<void()> onLayoutChanged`.

- [ ] **Step 1: Scrivi i test che falliscono**

```cpp
TEST_CASE("Play times read minutes and two-digit seconds", "[gui][voice]") {
    // formatPlayTime(4.9, 10.0) == "0:04 / 0:10"; (61.0, 75.2) == "1:01 / 1:15"; previewWarning texts as in Global Constraints.
}
TEST_CASE("Prova la tua voce goes from Registra to Stop to the listen row", "[gui][voice]") {
    // empty: "Registra" visible, no ListenRow; click -> isRecording(), "Stop" and "0:00 / 0:30";
    //   feed 2 s, click Stop -> ListenRow with "Originale", "Con fixomic Voce", "Nuova registrazione".
}
TEST_CASE("The Learn result offers the before and after above Fatto", "[gui][voice]") {
    // Learn done with a reading: a ListenRow in the Learn area, above Fatto/Annulla; none when failed.
}
TEST_CASE("Registra and Impara are off with the reason while Voce is bypassed", "[gui][voice]") {
    // setInactiveReason("Attiva fixomic Voce nella catena per registrare"): both disabled, the text shown;
    //   with a recording the ListenRow stays enabled and shows "fixomic Voce è disattivato: in chiamata non si sente".
}
TEST_CASE("The listen buttons drive the preview and show its warning", "[gui][voice]") {
    // a fake voice::Preview registered: clicking Originale -> toggle(p, original); state playing with
    //   callListening -> "Mentre ascolti, chi è in chiamata non ti sente" visible; without -> the other text.
    // No preview registered: both buttons disabled.
}
```

- [ ] **Step 2: Verifica che falliscano.**
- [ ] **Step 3: Implementa** con i componenti di `PanelParts.h` (push, flat, `ProgressBar`, `LevelMeter`,
  `TextBlock` con `Ink::Problem` per l'avviso) e `DESIGN.md`; *Registra* e *Impara la mia voce* chiamano
  `voice::preview()->stop()` prima di partire. Disegno con la skill `impeccable` entro lo stile esistente.
- [ ] **Step 4: Verifica che passino**; rigenera le schermate con il test «VoiceEditor renders in light and
  dark» e guardale.
- [ ] **Step 5: Commit** — `feat(ui): Prova la tua voce and the before and after of Learn in Voce's window`

### Task 10: documentazione e verifica finale

**Files:**
- Modify: `docs/guida.md`, `docs/guide.md` (sezione fixomic Voce: «Prova la tua voce», il confronto, il silenzio
  di fixomic Mic), `PRODUCT.md`, `docs/acceptance.md` (prove dal vivo), `.superpowers/PER-TE.md` (prova a orecchio
  per l'autore, non di notte)

- [ ] **Step 1: Aggiorna guide e documenti** con i testi del Global Constraints.
- [ ] **Step 2: Tutta la suite** — `./build/fixomic_tests`: tutti i casi passano, nessuna «JUCE Assertion».
- [ ] **Step 3: Build ASan** — `cmake --build build-asan --target fixomic_tests && ./build-asan/fixomic_tests "[voice],[preview],[gui]"`.
- [ ] **Step 4: Release** — `scripts/package-release.sh`: ogni controllo passa.
- [ ] **Step 5: Commit** — `docs(voice): Prova la tua voce in the guides, acceptance and the author's checks`
