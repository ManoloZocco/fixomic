# fixomic Voce Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Un plugin interno «fixomic Voce» (gate, EQ, compressore, de-esser, protezione picchi) nella catena di fixomic, con quattro preset per obiettivo e un «Impara» una tantum che adatta le soglie e il timbro al microfono.

**Architecture:** DSP proprio e piccolo in `src/voice/` (filtri SVF di Simper, inseguitori a un polo, linee di ritardo preallocate) dentro un `juce::AudioPluginInstance` mono con 144 campioni di latenza costante. I parametri sono `AudioParameterFloat` di un `AudioProcessorValueTreeState`, ma la fonte di verità salvata è *preset + misure per microfono + scarti dell'utente*; i parametri si ricalcolano. Il catalogo lo crea senza scansione; `AppController` lo mette in cima alla catena, gli dice il microfono in uso e tiene acceso il motore mentre «Impara» ascolta. L'editor sta in `fixomic_app_lib` e si registra con un hook.

**Tech Stack:** C++20, JUCE 8.0.17 (`juce_audio_processors`, `juce_gui_basics`), Catch2 3, CMake + Ninja, macOS 14.4+.

**Spec:** `docs/superpowers/specs/2026-12-07-fixomic-voce-design.md`

## Global Constraints

- Solo 48 kHz in produzione; il codice calcola tutto da `sampleRate` (i test usano anche 44,1 kHz).
- Thread audio: `processBlock` non alloca, non blocca, non scrive log, non lancia (provato con `support/AllocCounter.h`).
- Latenza dichiarata con `setLatencySamples`: `round(0,002·fs) + round(0,001·fs)` = 144 a 48 kHz, costante con i moduli accesi o spenti.
- Ingresso e uscita **solo mono** (`isBusesLayoutSupported` accetta solo mono/mono).
- Interfaccia in italiano, codice e commenti in inglese; nessuna finestra modale di sistema.
- Descrizione del plugin: nome `fixomic Voce`, produttore `fixomic`, `pluginFormatName` `fixomic`, `fileOrIdentifier` `fixomic:voce`, categoria `Fx`, `numInputChannels = numOutputChannels = 1`, `isInstrument = false`.
- Nessun nuovo modulo JUCE (niente `juce_dsp`) e nessuna nuova dipendenza.
- `PluginChain`: comportamento invariato; l'unica modifica è il campo `summary` in `SlotInfo`.
- Commit convenzionali in inglese (`feat(voice): …`), senza righe di attribuzione.
- Test: `./build/fixomic_tests "~[hardware]"` deve restare verde a ogni commit; i nuovi test hanno il tag `[voice]`.
- Di notte niente suoni e niente riavvii di coreaudiod; il programma vero non va lanciato (le prove dal vivo vanno in `.superpowers/PER-TE.md`).

## Review Focus

1. **«Impara» senza audio** (slot in bypass, bypass globale, microfono assente): entro 5 s finisce in `Failed` con un messaggio che dice cosa controllare, e la richiesta al motore cade. → test nel Task 6.
2. **Plugin rimosso o app chiusa durante «Impara»**: il buffer di cattura si libera senza che il thread audio ci scriva dopo, e la richiesta al motore cade. → test nel Task 6 (distruzione durante la cattura) e nel Task 7 (`learnDemand` torna falso quando lo slot sparisce).
3. **Microfono cambiato durante «Impara»**: si annulla con «Il microfono è cambiato durante «Impara»: riprova.» e le misure non finiscono sotto il microfono sbagliato. → test nel Task 6.
4. **Stato salvato corrotto o futuro** (preset sconosciuto, numeri non finiti, `version` > 1, XML non valido): si carica il preset predefinito, si scartano le voci cattive, nessun crash. → test nel Task 5.
5. **Ingresso estremo** (onda quadra a 0 dBFS, picchi isolati a +6 dBFS, silenzio digitale, blocchi da 1 campione e da `maxBlock`): uscita finita, mai oltre il tetto + 1e-6, nessuna allocazione. → test nel Task 5.

---

### Task 1: Primitive DSP

**Files:**
- Create: `src/voice/VoiceDsp.h`, `src/voice/VoiceDsp.cpp`
- Modify: `CMakeLists.txt` (aggiungi `src/voice/VoiceDsp.cpp` a `fixomic_core`, `tests/VoiceDspTests.cpp` a `fixomic_tests`)
- Test: `tests/VoiceDspTests.cpp`

**Interfaces:**
- Produces (namespace `fixomic::voice`):
  - `float dbToGain(float db) noexcept; float gainToDb(float gain) noexcept;` (`gainToDb(0)` = −200)
  - `float onePoleCoefficient(float timeMs, double sampleRate) noexcept;` → `1 − exp(−1 / (τ·fs))`; `timeMs <= 0` → 1
  - `enum class SvfShape { lowpass, bandpass, highpass, bell, lowShelf, highShelf };`
  - `class Svf { void setup(SvfShape, double sampleRate, float hz, float q, float gainDb = 0) noexcept; void reset() noexcept; float process(float x) noexcept; struct Bands { float low, band, high; }; Bands split(float x) noexcept; float k() const noexcept; };` — `hz` limitata a `[10, 0,49·fs]`; `split()` usa la forma `x = low + k·band + high` (esatta).
  - `class DelayLine { void prepare(int maxDelay); void reset() noexcept; float push(float x, int delay) noexcept; };` — `prepare` alloca (thread del messaggio), `push` scrive `x` e restituisce il campione di `delay` campioni fa.
  - `class MeanSquare { void setTime(float ms, double sampleRate) noexcept; void reset() noexcept; float process(float x) noexcept; float value() const noexcept; };` — media a un polo di `x²`.

- [ ] **Step 1: Scrivi i test falliti** in `tests/VoiceDspTests.cpp` (helper `magnitudeDb(Svf&, hz, fs)` che misura il guadagno RMS a regime di una sinusoide di 1 s, scartando i primi 0,2 s):
  - `"Svf bell has its gain at the centre frequency"`: bell 1 kHz, Q 1, +6 dB → `magnitudeDb(1000) == Approx(6).margin(0.1)`; a 100 Hz e 10 kHz `margin(0.5)` da 0.
  - `"Svf shelves reach their gain far from the corner"`: lowShelf 150 Hz +6 dB → a 30 Hz ≈ +6 (±0,3), a 5 kHz ≈ 0 (±0,2); highShelf 8 kHz −6 dB → a 18 kHz ≈ −6 (±0,4), a 500 Hz ≈ 0 (±0,2).
  - `"Svf highpass is -3 dB at the cutoff with Q 0.707"`: 100 Hz → −3,0 ±0,2; a 25 Hz < −20.
  - `"Svf split reconstructs the input exactly"`: rumore bianco, `low + k()*band + high == x` con errore massimo < 1e-5.
  - `"DelayLine returns the sample from delay samples ago"`: impulso → esce dopo esattamente 144 campioni.
  - `"MeanSquare settles to the mean square of a sine"`: sinusoide di ampiezza 0,5, τ 10 ms → `value()` ≈ 0,125 ±2%.
- [ ] **Step 2: Verifica che falliscano**: `cmake --build build && ./build/fixomic_tests "[voice]"` → errore di compilazione (file assenti).
- [ ] **Step 3: Implementa `VoiceDsp`** con l'SVF trapezoidale di Simper (Cytomic, «SvfLinearTrapOptimised2»):
  ```
  g = tan(pi·hz/fs), k = 1/Q;  per lowShelf g /= sqrt(A), per highShelf g *= sqrt(A), A = 10^(gainDb/40)
  per bell k = 1/(Q·A)
  a1 = 1/(1 + g(g + k)), a2 = g·a1, a3 = g·a2
  v3 = x − ic2; v1 = a1·ic1 + a2·v3; v2 = ic2 + a2·ic1 + a3·v3; ic1 = 2v1 − ic1; ic2 = 2v2 − ic2
  low = v2, band = v1, high = x − k·v1 − v2
  bell:      x + k(A² − 1)·v1
  lowShelf:  x + k(A − 1)·v1 + (A² − 1)·v2
  highShelf: A²·x + k(1 − A)A·v1 + (1 − A²)·v2
  ```
- [ ] **Step 4: Verifica che passino**: `./build/fixomic_tests "[voice]"` → tutti verdi; poi `"~[hardware]"` verde.
- [ ] **Step 5: Commit** `feat(voice): SVF filters, delay line and level detectors for the voice processor`

---

### Task 2: Gate e protezione picchi (i moduli con lookahead)

**Files:**
- Create: `src/voice/Dynamics.h`, `src/voice/Dynamics.cpp` (gate e limitatore; il compressore arriva nel Task 3)
- Modify: `CMakeLists.txt`
- Test: `tests/VoiceDynamicsTests.cpp`

**Interfaces:**
- Consumes: Task 1.
- Produces:
  - `struct GateParams { bool on = true; float openDb = -45, hysteresisDb = 6, rangeDb = -15, attackMs = 1, holdMs = 100, releaseMs = 150; };`
  - `class Gate { void prepare(double sampleRate, int lookaheadSamples); void reset() noexcept; void setParams(const GateParams&) noexcept; void process(float* io, int n) noexcept; float gainDb() const noexcept; bool isOpen() const noexcept; float closeDb() const noexcept; };`
  - `struct LimiterParams { bool on = true; float ceilingDb = -1, releaseMs = 60; };`
  - `class PeakLimiter { void prepare(double sampleRate, int lookaheadSamples); void reset() noexcept; void setParams(const LimiterParams&) noexcept; void process(float* io, int n) noexcept; float gainReductionDb() const noexcept; };`
  - `gainDb()`, `isOpen()`, `gainReductionDb()` sono atomici (letti dall'editor).

- [ ] **Step 1: Scrivi i test falliti** (48 kHz, lookahead gate 96, limitatore 48):
  - `"Gate stays open between its thresholds"`: rumore a −40 dBFS RMS con open −45, isteresi 6 → aperto; scende a −48 (sopra close −51) → resta aperto anche dopo 1 s; a −60 → chiuso dopo hold + release, `gainDb()` ≈ −15 ±0,5.
  - `"Gate holds before releasing"`: contando dal momento in cui il rilevatore scende sotto close, il guadagno è ancora 0 dB a `holdMs − 5` ms e sotto −14 dB a `hold + release + 20` ms.
  - `"Gate lookahead keeps the onset"`: silenzio poi un burst a 1 kHz −20 dBFS: nell'uscita i primi 2 ms del burst (ritardati di 96) hanno guadagno > −1 dB.
  - `"Gate off still delays by its lookahead"`: `on = false`, impulso → esce dopo 96 campioni con ampiezza 1.
  - `"Gate ignores rumble below 100 Hz"`: sinusoide 40 Hz a −30 dBFS con open −45 → resta chiuso.
  - `"PeakLimiter never exceeds the ceiling"`: 10 s di rumore con picchi casuali fino a +6 dBFS (seed fisso), ceiling −1 → `max|y| <= dbToGain(-1) + 1e-6`.
  - `"PeakLimiter is transparent below the ceiling"`: sinusoide a −12 dBFS → uscita = ingresso ritardato di 48 (errore < 1e-6).
  - `"PeakLimiter off still delays by its lookahead"`.
- [ ] **Step 2: Verifica che falliscano.**
- [ ] **Step 3: Implementa.**
  - Gate: rilevatore su `x` non ritardato: highpass 100 Hz Q 0,707 → `MeanSquare` τ 10 ms → `levelDb = 10·log10(ms + 1e-12)`. Stato: `levelDb >= openDb` → aperto e hold ricaricato; `levelDb < openDb − hysteresisDb` → conta hold, poi chiuso. Il guadagno in dB va verso `0` o `rangeDb` a passo costante: `|rangeDb| / (attackMs·fs/1000)` per campione in apertura, `|rangeDb| / (releaseMs·fs/1000)` in chiusura. L'uscita è `delay.push(x, lookahead) · dbToGain(gainDb)`. `on = false` → il guadagno va a 0 dB con il passo d'attacco.
  - PeakLimiter (Signalsmith «peak hold + box filter»): `req = min(1, ceiling / |x|)`; minimo mobile di `req` su `L + 1` campioni; media mobile di quel minimo su `L + 1` campioni; rilascio: se il valore cresce, `g += (valore − g)·onePoleCoefficient(releaseMs)`, se scende `g = valore`; uscita `delay.push(x, L) · g`. Allinea finestre e ritardo finché il test del tetto passa; nessuna allocazione in `process`.
- [ ] **Step 4: Verifica che passino.**
- [ ] **Step 5: Commit** `feat(voice): look-ahead gate with hysteresis and hold, and a peak limiter`

---

### Task 3: EQ, compressore e de-esser

**Files:**
- Create: `src/voice/Tone.h`, `src/voice/Tone.cpp` (EQ e de-esser)
- Modify: `src/voice/Dynamics.h/.cpp` (compressore), `CMakeLists.txt`
- Test: `tests/VoiceToneTests.cpp`, `tests/VoiceDynamicsTests.cpp`

**Interfaces:**
- Consumes: Task 1.
- Produces:
  - `struct EqParams { bool on = true; bool hpOn = true; float hpHz = 90; float bodyDb = 0, bodyHz = 150; float mudDb = 0, mudHz = 300, mudQ = 1; float presenceDb = 0, presenceHz = 3500, presenceQ = 0.9f; float airDb = 0, airHz = 10000; };`
  - `class Equalizer { void prepare(double sampleRate); void reset() noexcept; void setParams(const EqParams&) noexcept; void process(float* io, int n) noexcept; };`
  - `struct CompressorParams { bool on = true; float thresholdDb = -24, ratio = 3, kneeDb = 6, attackMs = 8, releaseMs = 120, makeupDb = 6; };`
  - `class Compressor { void prepare(double sampleRate); void reset() noexcept; void setParams(const CompressorParams&) noexcept; void process(float* io, int n) noexcept; float gainReductionDb() const noexcept; static float staticGainDb(float inputDb, float thresholdDb, float ratio, float kneeDb) noexcept; };`
  - `struct DeEsserParams { bool on = true; float hz = 5500, thresholdDb = -8, ratio = 4, maxReductionDb = 8, attackMs = 0.5f, releaseMs = 50; };`
  - `class DeEsser { void prepare(double sampleRate); void reset() noexcept; void setParams(const DeEsserParams&) noexcept; void setActivityFloorDb(float) noexcept; void process(float* io, int n) noexcept; float gainReductionDb() const noexcept; };`

- [ ] **Step 1: Scrivi i test falliti:**
  - `"Equalizer applies its bands"`: presenza +6 dB a 3,5 kHz Q 0,9 → guadagno a 3,5 kHz ≈ +6 ±0,3; highpass 90 Hz → a 30 Hz < −15 dB; tutti i guadagni a 0 e `hpOn = false` → uscita = ingresso (errore < 1e-4).
  - `"Equalizer changes do not click"`: sinusoide 1 kHz a −12 dBFS, presenza da 0 a +12 dB a metà: `max|y[n] − y[n−1]|` non supera di oltre il 10% quello della sinusoide a regime con +12 dB.
  - `"Compressor static curve follows the soft knee"`: `staticGainDb` con soglia −24, rapporto 3, ginocchio 6 → −40 → 0; −24 → −0,5 ±0,05 (al centro del ginocchio: `(1/R − 1)·(W/2)²/(2W)`); −12 → −8,0 ±0,01.
  - `"Compressor settles on the static curve"`: sinusoide a −12 dBFS RMS, makeup 0 → dopo 0,5 s guadagno di uscita −8 ±0,3 dB.
  - `"DeEsser is exact when idle"`: voce sintetica senza energia sopra 3 kHz (somma di sinusoidi 200–1000 Hz) → uscita = ingresso, errore < 1e-5.
  - `"DeEsser reduces sibilance relative to the whole signal"`: rumore filtrato passa-alto a 6 kHz (sibilante) sommato a 300 Hz di −20 dB → `gainReductionDb()` tra −8 e −3; solo 300 Hz → 0.
  - `"DeEsser does not act below the activity floor"`: lo stesso sibilante a −70 dBFS con floor −51 → 0 dB.
- [ ] **Step 2: Verifica che falliscano.**
- [ ] **Step 3: Implementa.**
  - Equalizer: 5 `Svf` (highpass Q 0,707, lowShelf Q 0,707, bell, bell, highShelf Q 0,707). Parametri bersaglio smussati a un polo con τ 20 ms (in dB per i guadagni, in log per le frequenze); coefficienti ricalcolati ogni 16 campioni finché non convergono, mai a riposo.
  - Compressor: `MeanSquare` τ 5 ms → `xDb`; curva di Giannoulis (2012): `2(x − T) < −W` → `x`; `2|x − T| <= W` → `x + (1/R − 1)(x − T + W/2)²/(2W)`; altrimenti `T + (x − T)/R`; `gr = y − x` smussato a un polo (attacco quando scende, rilascio quando sale); uscita `x · dbToGain(gr + makeup)` con il makeup smussato (τ 20 ms).
  - DeEsser: `Svf::split` highpass a `hz` (Q 0,707); due `MeanSquare` τ 2 ms (tutto il segnale e la banda alta); `ratioDb = 10·log10(alta / tutto)`; se `10·log10(tutto) < floor` → 0; altrimenti `red = min(maxReductionDb, max(0, (ratioDb − thresholdDb)·(1 − 1/ratio)))` smussato con attacco e rilascio; uscita `low + k·band + dbToGain(−red)·high`.
  - Tutti: `on` → dissolvenza di 10 ms tra ingresso e uscita elaborata; spento del tutto salta l'elaborazione e azzera lo stato prima di riaccendersi.
- [ ] **Step 4: Verifica che passino.**
- [ ] **Step 5: Commit** `feat(voice): five-band voice EQ, soft-knee compressor and a phase-exact de-esser`

---

### Task 4: Parametri, preset e calcolo da preset + misure

**Files:**
- Create: `src/voice/VoiceSettings.h`, `src/voice/VoiceSettings.cpp`
- Modify: `CMakeLists.txt`
- Test: `tests/VoiceSettingsTests.cpp`

**Interfaces:**
- Consumes: i `*Params` dei Task 2–3.
- Produces:
  - `struct VoiceSettings { GateParams gate; EqParams eq; CompressorParams comp; DeEsserParams ess; LimiterParams lim; };`
  - `struct ParamSpec { const char* id; const char* name; float min, max, step; bool isBool; };` e `const std::vector<ParamSpec>& paramSpecs();` — un id per ogni campo di `VoiceSettings` (prefissi `gate_`, `eq_`, `comp_`, `ess_`, `lim_`, per esempio `eq_presence_db`), nomi italiani brevi («Presenza»), intervalli dello spec (gate open −80…0, isteresi 2…12, riduzione −80…−3, attacco 0,1…10 ms, hold 0…500, rilascio 10…1000; hp 40…300 Hz; corpo 60…400 Hz; fango 150…1000 Hz; presenza 1500…8000 Hz; aria 5000…16000 Hz; guadagni ±12 dB; Q 0,3…4; comp soglia −60…0, rapporto 1…10, ginocchio 0…18, attacco 0,5…100, rilascio 20…1000, guadagno −12…24; de-esser 3000…10000 Hz, soglia −24…0, rapporto 1…10, riduzione 0…18, attacco 0,1…10, rilascio 10…300; tetto −12…0).
  - `float getValue(const VoiceSettings&, const juce::String& id); void setValue(VoiceSettings&, const juce::String& id, float);` (bool: 0/1)
  - `enum class PresetId { clearCall, warmFull, noisyRoom, natural };` `juce::String presetKey(PresetId);` (`clear-call`, `warm-full`, `noisy-room`, `natural`) `std::optional<PresetId> presetFromKey(const juce::String&);` `juce::String presetName(PresetId);` («Chiara in chiamata», «Calda e piena», «Stanza rumorosa», «Naturale»)
  - `struct Measures { float noiseDb, speechDb, peakDb, sibilanceDb, sibilantFraction, bodyDevDb, mudDevDb, presenceDevDb, airDevDb, speechSeconds; std::optional<float> inputVolumeDb; juce::Time when; };`
  - `struct PresetShape { VoiceSettings base; float gateFraction; float compDepthDb; };` `const PresetShape& presetShape(PresetId);`
  - `inline constexpr float kTargetSpeechDb = -20.0f;`
  - `VoiceSettings computeSettings(PresetId, const Measures* measures, std::optional<float> currentVolumeDb);`
  - `using Overrides = std::map<juce::String, float>;` `VoiceSettings applyOverrides(VoiceSettings, const Overrides&);` (valori limitati all'intervallo di ogni `ParamSpec`)

- [ ] **Step 1: Scrivi i test falliti:**
  - `"Every preset matches the spec table"`: per `clearCall` controlla ogni valore della tabella dello spec (isteresi 6, riduzione −15, hold 100, rilascio 150, hp 90, fango −2 a 300 Q 1, presenza +2,5 a 3500 Q 0,9, aria +1,5 a 10000, rapporto 3, ginocchio 6, attacco 8, rilascio 120, de-esser 5500/−8/8, tetto −1, `gateFraction` 0,40, `compDepthDb` 6); per gli altri tre almeno le righe che li distinguono.
  - `"Without measures the absolute defaults apply"`: gate open −45, comp soglia −24, makeup +6 per ogni preset.
  - `"Learned levels set gate and compressor"`: misure N −60, S −30 → `clearCall`: open = −60 + 0,4·30 = −48 (dentro [−52, −40]); close −54; comp soglia −36; makeup = `kTargetSpeechDb − (S + staticGainDb(S, −36, 3, 6))` limitato a [−6, 20].
  - `"Low signal to noise keeps the gate shallow"`: N −40, S −30 → open = N + 0,5·(S − N) = −35, close ≥ N + 3, riduzione −6.
  - `"The de-esser keeps the preset's threshold whatever the sibilance measures"`: per ogni preset, con `sibilantFraction` 0, 0,005, 0,01, 0,05, 0,5 e 1 e `sibilanceDb` da −30 a +5 → soglia, frequenza, rapporto e riduzione del de-esser del preset (il rilevamento è relativo, quindi non dipende dal livello; le sibilanti misurate servono solo per la nota del risultato).
  - `"Tone corrections are bounded and one-sided where the spec says"`: `bodyDevDb` +8 → corpo −3 (limite); `bodyDevDb` −8 → corpo invariato; `presenceDevDb` −8 → presenza preset + 2; `airDevDb` +8 → aria preset − 3.
  - `"Input volume changes shift the learned levels"`: misure con `inputVolumeDb` −10, volume attuale −16 → come misure con N e S 6 dB più bassi; senza uno dei due volumi nessuno spostamento.
  - `"Overrides add to the computed values and stay in range"`: `{"eq_presence_db": 1.5}` → presenza calcolata + 1,5; uno scarto che porta fuori intervallo viene limitato.
- [ ] **Step 2: Verifica che falliscano.**
- [ ] **Step 3: Implementa** `computeSettings` con le regole dello spec, sezione 4: gate open `clamp(N + p(S − N), N + 8, S − 10)` se `S − N >= 18`, altrimenti `N + 0,5(S − N)`; close `max(open − isteresi, N + 3)`; se `S − N < 15` riduzione `max(rangeDb, −6)`; comp soglia `S − depth`; makeup `clamp(−20 − (S + staticGainDb(S, soglia, rapporto, ginocchio)), −6, 20)`; de-esser: la soglia resta quella del preset; correzioni EQ `corpo += min(0, max(−3, −0,5·bodyDev))`, `fango += min(0, max(−3, −0,5·mudDev))`, `presenza += clamp(−0,5·presenceDev, −3, 2)`, `aria += clamp(−0,5·airDev, −3, 2)`.
- [ ] **Step 4: Verifica che passino.**
- [ ] **Step 5: Commit** `feat(voice): goal presets and the mapping from learned measures to settings`

---

### Task 5: `VoiceProcessor`, il plugin interno

**Files:**
- Create: `src/voice/VoiceProcessor.h`, `src/voice/VoiceProcessor.cpp`
- Modify: `CMakeLists.txt`
- Test: `tests/VoiceProcessorTests.cpp`

**Interfaces:**
- Consumes: Task 1–4.
- Produces (namespace `fixomic::voice`):
  - `class VoiceProcessor final : public juce::AudioPluginInstance`
  - `static juce::PluginDescription description(); static bool isVoice(const juce::PluginDescription&);`
  - `using EditorFactory = juce::AudioProcessorEditor* (*)(VoiceProcessor&); static void setEditorFactory(EditorFactory);` (nessuna factory → `juce::GenericAudioProcessorEditor`)
  - `struct MicKey { juce::String uid; int channel = 0; bool operator==(const MicKey&) const = default; };`
  - `void setMicrophone(const MicKey&, const juce::String& name, std::optional<float> volumeDb);` (idempotente: ricalcola solo se cambia la chiave o il volume di oltre 0,5 dB)
  - `PresetId preset() const; void setPreset(PresetId);` (azzera gli scarti) `bool isModified() const; juce::String chainSummary() const;` («Chiara in chiamata» / «Chiara in chiamata (modificato)»)
  - `const Measures* currentMeasures() const; juce::String currentMicName() const;`
  - `juce::AudioProcessorValueTreeState& parameters();`
  - `struct Meters { float gateDb; bool gateOpen; float compDb, essDb, limDb, inputDb, outputDb; }; Meters meters() const noexcept;`
  - Stato XML `FixomicVoce` (attributi `version="1"`, `preset`; figli `Overrides/O id d`, `Measures/Mic uid channel name time noise speech peak sib sibFrac body mud presence air speechSeconds [volumeDb]`). I valori dei parametri **non** si salvano.

- [ ] **Step 1: Scrivi i test falliti:**
  - `"VoiceProcessor reports 144 samples of latency at 48 kHz"` (e 132 a 44,1 kHz: 88 + 44).
  - `"VoiceProcessor is mono only"`: `setBusesLayout` stereo → false; mono → true. In una `PluginChain` vera (`add`) entra come slot mono.
  - `"VoiceProcessor delays an impulse by its latency with neutral settings"`: tutti i moduli spenti → impulso esce a 144 con ampiezza 1 ±1e-4.
  - `"VoiceProcessor does not allocate while processing"`: preset `clearCall`, blocchi da 64, 128, 256 e da 1 campione, `startCountingAllocations()`…`stop` == 0 attorno a ogni `processBlock`; ripeti alternando i blocchi con `setPreset` e con il movimento di un parametro (fuori dal conteggio), così i blocchi elaborano anche parametri che cambiano.
  - `"VoiceProcessor output stays finite and under the ceiling"` (Review Focus 5): quadra a 0 dBFS, picchi a +6 dBFS, silenzio digitale → `std::isfinite` e `|y| <= dbToGain(-1) + 1e-6`.
  - `"Preset and overrides round-trip through the state"`: `setPreset(warmFull)`, utente muove `eq_presence_db` di +1,5 (con `beginChangeGesture` / `setValueNotifyingHost` / `endChangeGesture`), `getStateInformation` → nuova istanza `setStateInformation` → stesso preset, `isModified()`, presenza = calcolata + 1,5.
  - `"Measures are per microphone and overrides survive a switch"`: misure iniettate per il mic A (via stato XML), `setMicrophone(A)` → gate open dalle misure; `setMicrophone(B)` → −45; di nuovo A → misure; lo scarto dell'utente resta su tutti e due.
  - `"A corrupt or future state falls back safely"` (Review Focus 4): XML non valido, `preset="boh"`, `noise="nan"`, `version="2"` con figli sconosciuti → nessuna eccezione, preset `clearCall`, misure non finite scartate.
  - `"Choosing a preset clears the modified flag"` e `chainSummary()` nei due casi.
- [ ] **Step 2: Verifica che falliscano.**
- [ ] **Step 3: Implementa.**
  - Parametri: un `AudioParameterFloat` (o `AudioParameterBool`) per ogni `ParamSpec`, letti nel `processBlock` dai puntatori grezzi in un `VoiceSettings` locale, poi `setParams` dei moduli; la soglia di chiusura del gate va al de-esser con `setActivityFloorDb`.
  - Ricalcolo (thread del messaggio): `computed_ = computeSettings(preset_, misure del mic, volume)`; parametri = `applyOverrides(computed_, overrides_)` scritti con un flag `applying_` acceso. Un `AudioProcessorValueTreeState::Listener` registra uno scarto `valore − computed` solo se `!applying_`.
  - `processBlock`: misura `inputDb` e `outputDb` (picco del blocco) per i meter; ordine gate → EQ → compressore → de-esser → limitatore; `ScopedNoDenormals` non serve (lo fa `ProcessingGraph`), ma uno stato non finito si azzera al blocco successivo.
  - `fillInPluginDescription` = `description()`; `getName()` «fixomic Voce»; `acceptsMidi`/`producesMidi` false; `getTailLengthSeconds` 0; un solo programma.
- [ ] **Step 4: Verifica che passino.**
- [ ] **Step 5: Commit** `feat(voice): the fixomic Voce plugin with presets, per-microphone measures and user offsets`

---

### Task 6: «Impara»: cattura e analisi

**Files:**
- Create: `src/voice/VoiceAnalysis.h`, `src/voice/VoiceAnalysis.cpp`
- Modify: `src/voice/VoiceProcessor.h/.cpp`, `CMakeLists.txt`
- Test: `tests/VoiceAnalysisTests.cpp`, `tests/VoiceProcessorTests.cpp`

**Interfaces:**
- Consumes: Task 4–5.
- Produces:
  - `struct LearnOutcome { bool ok = false; Measures measures{}; juce::String failure; std::vector<juce::String> notes; };`
  - `LearnOutcome analyzeLearn(const float* silence, int silenceSamples, const float* speech, int speechSamples, double sampleRate);`
  - `inline constexpr std::array<float, 25> kLtassDb` (Byrne 1994, 63 Hz–16 kHz, valori dello spec).
  - In `VoiceProcessor`: `enum class LearnPhase { idle, waitingForAudio, silence, speech, analyzing, done, failed };` `struct LearnStatus { LearnPhase phase; float progress; float levelDb; juce::String message; std::vector<juce::String> notes; };` `void startLearn(); void cancelLearn(); void undoLearn(); LearnStatus learnStatus() const; bool isLearning() const;` (`isLearning()` vero da `waitingForAudio` ad `analyzing`)
  - `inline constexpr double kLearnSilenceSeconds = 3.0, kLearnSpeechSeconds = 10.0, kLearnAudioTimeoutSeconds = 5.0;`

- [ ] **Step 1: Scrivi i test falliti:**
  - `analyzeLearn` con segnali sintetici (seed fisso): rumore rosa a −60 dBFS per il silenzio; «parlato» = sillabe di 200 ms (somma di armoniche 150 Hz–4 kHz modulate) a −28 dBFS RMS con pause, più 10% di sillabe sibilanti (rumore passa-alto 5 kHz). Attese: `noiseDb` −60 ±2; `speechDb` −28 ±2; `sibilantFraction` > 0,01; `speechSeconds` > 3.
  - `"analyzeLearn fails without enough speech"`: lettura tutta a livello del rumore → `ok == false`, `failure == "Non ti ho sentito abbastanza: riprova più vicino al microfono."`
  - `"analyzeLearn warns about clipping and low SNR"`: picchi a −0,2 dBFS → una nota che contiene «satura»; voce 12 dB sopra il rumore → una nota che contiene «rumore».
  - `"analyzeLearn measures tone against the LTASS"`: un parlato con +6 dB sotto 250 Hz → `bodyDevDb` > 3; uno con −6 dB sopra 2 kHz → `presenceDevDb` < −3.
  - `"Learn captures from processBlock and applies the result"`: `startLearn()`, si chiamano `processBlock` con 3 s di rumore e 10 s di parlato sintetico e si fa girare la coda dei messaggi (o un `pumpLearn()` di test) → `phase == done`, misure salvate sotto il microfono attuale, scarti azzerati; `undoLearn()` torna allo stato precedente.
  - Review Focus 1: `"Learn fails when no audio arrives"`: `startLearn()` senza `processBlock` per 5 s (orologio iniettabile `std::function<double()> nowSeconds`) → `failed`, messaggio «Non arriva audio a fixomic Voce: controlla il microfono e che fixomic e fixomic Voce non siano in bypass.», `isLearning() == false`.
  - Review Focus 3: `"Changing microphone cancels Learn"`: `setMicrophone(B)` durante la cattura → `failed` con «Il microfono è cambiato durante «Impara»: riprova.», nessuna misura per B né per A.
  - Review Focus 2: `"Destroying the processor during Learn is safe"`: un thread chiama `processBlock` in loop mentre il test distrugge il `VoiceProcessor` dopo aver fermato quel thread; poi `startLearn()` → `cancelLearn()` mentre il thread audio scrive: nessun accesso dopo la liberazione (eseguire anche nella build ASan se disponibile).
- [ ] **Step 2: Verifica che falliscano.**
- [ ] **Step 3: Implementa.**
  - Cattura: `startLearn()` alloca `(3 + 10)·fs` float e li pubblica con un puntatore atomico; `processBlock` copia l'ingresso finché il buffer non è pieno, annunciandosi con un hazard pointer come `PluginChain::acquire()`; la liberazione aspetta che l'hazard non punti più al buffer.
  - Un `juce::Timer` interno da 50 ms (solo durante «Impara») aggiorna fase, livello e timeout; a buffer pieno lancia `analyzeLearn` su un `std::thread`; il risultato torna al thread del messaggio, salva le misure sotto la `MicKey` presa all'avvio, azzera gli scarti, ricalcola; tiene una copia dello stato precedente per `undoLearn()`.
  - `analyzeLearn`: frame da 20 ms; `noise` = 10° percentile del livello dei frame del silenzio (e dei frame più bassi della lettura, se più bassi); frame di parlato = livello > `noise + 10`; `speech` = mediana di quei frame; `peak` = picco massimo; sibilanti = rapporto banda > 5 kHz / tutto per frame di parlato, `sibilantFraction` = quota dei frame di parlato con rapporto oltre −12 dB (i frame sibilanti), `sibilanceDb` = 90° percentile del rapporto nei frame sibilanti; timbro = energia a terzi d'ottava (bande `Svf` bandpass Q 4,32) solo nei frame di parlato, normalizzata come `kLtassDb` sulla media 200 Hz–8 kHz, scarti medi su corpo (100–250 Hz), fango (315–630), presenza (2–5 kHz), aria (6,3–10 kHz). Le note sono frasi italiane brevi, senza gergo (per esempio «Rumore di fondo basso (−62 dB)», «Sibilanti forti: il de-esser interviene di più», «Voce un po' cupa: un po' più di presenza»).
- [ ] **Step 4: Verifica che passino.**
- [ ] **Step 5: Commit** `feat(voice): one-shot Learn that measures noise, level, sibilance and tone`

---

### Task 7: Catalogo, catena e `AppController`

**Files:**
- Modify: `src/plugins/PluginCatalog.cpp` (`effects()`, `factory()`), `src/dsp/PluginChain.h` (`SlotInfo::summary`), `src/app/AppController.h/.cpp`, `src/ui/ChainModel.h/.cpp` (`effectDetail`, `slotDetail`), `src/ui/ChainList.cpp` (testo della catena vuota)
- Test: `tests/PluginCatalogTests.cpp`, `tests/ChainModelTests.cpp`, `tests/MainPanelTests.cpp` (o il file che già costruisce `AppController` con `Options`)

**Interfaces:**
- Consumes: `VoiceProcessor` (Task 5–6).
- Produces:
  - `PluginChain::SlotInfo` guadagna `juce::String summary;` (vuoto per gli slot normali).
  - `AppController::slots()` riempie `summary` con `chainSummary()` per gli slot `VoiceProcessor`.
  - `AppController`: `bool appDemand_`, `bool learnDemand_`, `void updateDemand();` → `engine_.onDemandChanged(appDemand_ || learnDemand_)`.

- [ ] **Step 1: Scrivi i test falliti:**
  - Catalogo: `effects()` ha `fixomic Voce` al primo posto anche con la cache vuota e senza scansione; `factory()(VoiceProcessor::description(), 48000, 128, error)` restituisce un `VoiceProcessor`; il blacklist non lo contiene mai.
  - ChainModel: `effectDetail` di `description()` == «Incluso in fixomic»; `slotDetail({name, false, false, 144, "Chiara in chiamata"})` == «Chiara in chiamata · 3,0 ms»; in bypass resta «In bypass».
  - ChainList: con zero slot il testo è «Nessun plugin: aggiungi fixomic Voce per pulire e bilanciare la voce, o un tuo plugin.»
  - AppController (con `Options` dei test esistenti): `addPlugin(TestPlugin)`, poi `addPlugin(VoiceProcessor::description())` → Voce all'indice 0; `slots()[0].summary` == «Chiara in chiamata»; un `setPreset` → dopo `collectGarbage` arriva `onModelChanged`.
  - Review Focus 2: con un Voce in «Impara» la richiesta al motore è attiva; rimosso lo slot (o `cancelLearn`), al tick successivo la richiesta cade. Verificalo con un backend finto o leggendo lo stato di `EngineController` come fanno i test esistenti di `AppController`; se nessun test costruisce `AppController` con un backend finto, estrai il calcolo in una funzione pura `bool anyVoiceLearning(const PluginChain&)` e testa quella.
- [ ] **Step 2: Verifica che falliscano.**
- [ ] **Step 3: Implementa.**
  - `PluginCatalog::factory()`: se `VoiceProcessor::isVoice(d)` → crea, `setRateAndBufferSizeDetails`, `prepareToPlay`; altrimenti i formati di oggi. `effects()`: `description()` in testa.
  - `AppController::addPlugin`: indice 0 per Voce, −1 per gli altri. Dopo `restoreChain()`, dopo `addPlugin`, quando cambia il microfono configurato e a ogni tick: per ogni slot Voce `setMicrophone({config_.inputDeviceUid, config_.inputChannel}, config_.inputDeviceName, inputVolume() ? inputVolume()->decibels : std::nullopt)`.
  - Il callback di `DemandMonitor` salva `appDemand_` e chiama `updateDemand()`; il tick calcola `learnDemand_` e chiama `updateDemand()` solo quando cambia.
  - `chain_.onPluginStateChanged`: oltre a `scheduleSave()`, `notify()` (la riga mostra il preset).
  - Nel costruttore: `voice::VoiceProcessor::setEditorFactory(&ui::createVoiceEditor)` (la funzione arriva nel Task 8; fino ad allora lascia la factory nulla).
- [ ] **Step 4: Verifica che passino** (tutta la suite `"~[hardware]"`).
- [ ] **Step 5: Commit** `feat(voice): fixomic Voce in the plugin picker, first in the chain, with its preset on the chain row`

---

### Task 8: Editor

**Files:**
- Create: `src/ui/VoiceEditor.h`, `src/ui/VoiceEditor.cpp` (in `fixomic_app_lib`)
- Modify: `CMakeLists.txt`, `src/app/AppController.cpp` (registra la factory), `DESIGN.md` (sezione del nuovo componente)
- Test: `tests/VoiceEditorTests.cpp` (`[gui][voice]`)

**Interfaces:**
- Consumes: `VoiceProcessor` (Task 5–6), `Theme`, `PanelParts` (`LevelMeter`, `SegmentedControl`, `ChoiceList`, `NoticeRow`), `writeSnapshots` (`src/ui/Snapshot.h`).
- Produces: `juce::AudioProcessorEditor* ui::createVoiceEditor(voice::VoiceProcessor&);`

- [ ] **Step 1: Scrivi i test falliti:**
  - `"VoiceEditor shows the preset and switches it"`: l'editor ha un selettore con i quattro nomi; sceglierne uno chiama `setPreset` (preset dell'istanza cambiato).
  - `"VoiceEditor shows the main controls only until Avanzate is open"`: i controlli visibili sono quelli dello spec, sezione 5; dopo *Avanzate* tutti i `ParamSpec` hanno un controllo.
  - `"VoiceEditor reflects Learn"`: con `startLearn()` il pulsante diventa *Annulla* e compare la fase; con un esito simulato `done` compaiono le note e *Fatto* / *Annulla*.
  - `"VoiceEditor renders in light and dark"`: `writeSnapshots` scrive due PNG non vuoti in una cartella temporanea; copiali in `docs/screenshots/voice-editor-light.png` e `-dark.png`.
- [ ] **Step 2: Verifica che falliscano.**
- [ ] **Step 3: Implementa** seguendo `DESIGN.md` (colori, tipografia, interruttori `Theme::drawToggleButton`, pulsanti, raggi) e i testi dello spec, sezione 5: in alto selettore del preset, *Impara la mia voce*, riga di stato; sotto i cinque moduli in colonna con interruttore, controlli principali (cursori orizzontali con il valore in unità: «−45 dB», «3:1», «5,5 kHz») e un indicatore per modulo; *Avanzate* in fondo. Larghezza fissa intorno ai 420 pt, altezza che si adatta. Aggiornamento dei meter e della fase con un `juce::Timer` a 30 Hz, fermo quando la finestra non è visibile. Il pulsante *Impara la mia voce* ha il tooltip «Ripetilo se cambi microfono o se metti altri plugin prima di fixomic Voce.». Testi «Impara»: fase silenzio «Resta in silenzio…», fase lettura «Leggi ad alta voce, con la voce di sempre:» con la frase dello spec.
- [ ] **Step 4: Verifica che passino**, poi guarda i due PNG (Read) e correggi ciò che stona con il pannello.
- [ ] **Step 5: Commit** `feat(ui): fixomic Voce editor with presets, Learn and the five modules`

---

### Task 9: Documentazione, licenze e misura della CPU

**Files:**
- Modify: `NOTICE`, `README.md` (funzioni, sezione italiana e inglese), `docs/guida.md`, `docs/guide.md`, `docs/acceptance.md` (nuova sezione «fixomic Voce»), `PRODUCT.md` (la riga «One chain only in v1 (no presets)»), `.superpowers/PER-TE.md`
- Create: `tests/VoiceBenchmark.cpp` (`[.][voice-bench]`, escluso dalle esecuzioni normali)

- [ ] **Step 1: Scrivi il benchmark**: 60 s di parlato sintetico a 48 kHz in blocchi da 128, preset `clearCall`, tutti i moduli accesi; stampa il tempo e la quota di un core (`tempo / 60 s`); `CHECK(quota < 0,01)`.
- [ ] **Step 2: Build Release dei soli test** (`cmake -S . -B build-bench -G Ninja -DCMAKE_BUILD_TYPE=Release && cmake --build build-bench --target fixomic_tests`) ed esegui `./build-bench/fixomic_tests "[voice-bench]"`. Atteso: quota < 1%. Scrivi il numero in `docs/acceptance.md`.
- [ ] **Step 3: Documentazione**: guida (cos'è fixomic Voce, i quattro obiettivi, «Impara» passo per passo, quando ripeterlo, cosa spegnere in Discord e Zoom: soppressione del rumore e guadagno automatico); `NOTICE` (sezione «Algorithms and reference data» con Simper/Cytomic, Giannoulis et al. 2012, OBS noise gate (GPL-2.0-or-later), Ardour a-eq/a-comp (GPL-2.0-or-later), Signalsmith Audio limiter (MIT), Byrne et al. 1994; nessun codice copiato, solo algoritmi pubblicati, salvo diversa indicazione); `PRODUCT.md` aggiornato.
- [ ] **Step 4: `.superpowers/PER-TE.md`**: le prove dal vivo per l'autore, in cima, con i comandi esatti (build Debug, `open` dell'app, aggiungere fixomic Voce, «Impara» con il microfono vero, ascolto su Discord o registrazione di fixomic Mic con QuickTime, giudizio a orecchio dei quattro preset).
- [ ] **Step 5: Verifica finale**: `cmake --build build && ./build/fixomic_tests "~[hardware]"` tutto verde; `git status` pulito.
- [ ] **Step 6: Commit** `docs(voice): user guide, notices, acceptance figures and the live checks left to the author`
