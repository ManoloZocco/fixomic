# fixomic Voce: gate, EQ, compressore e de-esser inclusi, con preset per obiettivo — Design

Data: 07/12/2026. Stato: approvato dall'autore nelle scelte di fondo (plugin interno, «Impara» una volta);
il resto è deciso dal builder su sua delega ("prendi tutte le scelte da qui in avanti in autonomia").

## Intento

fixomic toglie l'eco e poi passa la voce ai plugin AU/VST3 che l'utente ha già. Chi non ha Nectar o un
altro plugin per la voce resta con la sola cancellazione dell'eco; chi ce l'ha porta in chiamata un plugin
da studio, pesante e pensato per altro.

Questo lavoro aggiunge un plugin **incluso in fixomic**, «fixomic Voce», con quattro moduli per la voce
parlata (gate, EQ, compressore, de-esser) e una protezione dai picchi in uscita. Si sceglie l'obiettivo
(per esempio *Chiara in chiamata*) e un preset regola i quattro moduli insieme. Un pulsante «Impara»
ascolta la voce una volta, circa 15 secondi, e adatta al microfono e alla voce i valori che dipendono dal
livello.

### Perché

Le parole dell'autore: «un'alternativa leggera ai plugin di terze parti come iZotope Nectar, senza dover
installare niente», per le chiamate (Discord, Zoom, Skype), su un MacBook M1 con 8 GB. La latenza conta
«ma fino a un certo punto»: 10–20 ms in più vanno bene se servono a non perdere qualità.

### Successo

- Un utente senza plugin aggiunge «fixomic Voce», sceglie *Chiara in chiamata*, preme «Impara», legge una
  frase: in chiamata la voce arriva pulita tra una frase e l'altra, piena, a un volume costante, senza
  sibilanti fastidiose e senza click.
- Il carico di CPU resta trascurabile accanto all'AEC3 e la latenza aggiunta è di pochi millisecondi,
  costante e mostrata nel pannello come per gli altri plugin.
- Chi usa già Nectar non vede cambiare nulla finché non aggiunge fixomic Voce.

## Decisioni dell'autore (07/12/2026)

- **Integrazione B**: un solo plugin interno nella catena, con i quattro moduli e i preset (come Nectar),
  non uno stadio fisso del motore (A) né plugin AU separati da installare (C).
- **Preset 2**: preset fissi per obiettivo più un «Impara» una tantum che regola solo i valori legati al
  livello; poi i valori restano fermi, salvati per microfono, con «Impara di nuovo». Niente adattamento
  continuo durante la chiamata.
- Latenza: il minimo possibile, ma fino a 10–20 ms in più sono accettati se preservano la qualità.
- Leggerezza: meno risorse possibili (M1, 8 GB).
- Il restauro della voce con l'IA (dxRevive, NVIDIA) resta fuori.

### Rapporto con la bozza del 17/11/2026

La bozza `2026-11-17-voice-presets-design.md` (ramo `feat/voice-presets`, mai approvata) proponeva di
includere plugin VST3 open source esistenti (ZL Equalizer, Socalabs, Airwindows) e preset che sostituiscono
la catena, senza assistente. Le scelte di oggi la sostituiscono per i preset e per l'elaborazione della
voce: processori scritti in fixomic, preset dentro un solo plugin, «Impara». Restano fuori da questo lavoro,
e valide come idee per dopo, le sue parti sulla riduzione del rumore di WebRTC e sulla seconda parte della
guida. Il suo «Ascoltati» a registrazione è superato dall'ascolto dal vivo del ramo `feat/ascoltati`.

## Approcci considerati

| | A. Stadio fisso nel motore | **B. Plugin interno nella catena (scelto)** | C. Plugin AU separati |
|---|---|---|---|
| Dove | Tra AEC e catena, come `AecStage` | Uno slot di `PluginChain`, aggiunto da «+ Aggiungi plugin» | `~/Library/Audio/Plug-Ins/Components` |
| Preset | Nel pannello | Nell'editor del plugin, e il nome nella riga della catena | Impossibile regolare quattro plugin separati insieme |
| Riuso | Salvataggio, bypass e latenza da rifare | Salvataggio, bypass, riordino, latenza ed editor già esistenti | Installazione, firma, scansione AU |
| Contro | Non si sposta rispetto ai plugin | Editor in una finestra a parte | Va installato, Gatekeeper sulle release non firmate |

Scelto B (autore): riusa il codice più collaudato, permette di mettere la voce prima o dopo Nectar, e il
preset che regola i quattro moduli vive in un solo stato salvato.

### Le implementazioni open source valutate

Ricerca su GitHub del 07/12/2026 (licenze lette sui repository). Nessun progetto offre i quattro moduli in
forma estraibile e adatta. *Scelta del builder*: **scriverli in fixomic**, con primitive proprie e piccole
(filtri SVF trapezoidali di Simper/Cytomic, inseguitori a un polo), prendendo gli algoritmi dai migliori:

| Modulo | Modello | Licenza dell'originale |
|---|---|---|
| Gate | Macchina a stati di OBS `noise-gate-filter.c` (soglie di apertura e chiusura, hold), riduzione limitata come il gate di LSP | GPL-2.0-or-later, LGPL-3.0-or-later |
| EQ | Filtri SVF di Ardour `a-eq` (Simper), con parametri smussati | GPL-2.0-or-later |
| Compressore | Ardour `a-comp`, curva log con ginocchio morbido (Giannoulis, Massberg, Reiss, JAES 2012) | GPL-2.0-or-later |
| De-esser | Banda alta dinamica come ZamDynamicEQ e FxmeFX, rilevazione relativa | GPL-2.0-or-later, AGPL-3.0-or-later |
| Protezione picchi | Limitatore a lookahead con «peak hold + media mobile» (Signalsmith Audio) | MIT |

Tutte compatibili con l'AGPL-3.0-or-later di fixomic. Il codice è scritto da zero sugli algoritmi
pubblicati; se il builder copia codice da uno di questi progetti, ne aggiunge l'attribuzione in `NOTICE`.
Scartati: `juce_dsp` (gate senza isteresi né hold, compressore a ginocchio duro, coefficienti IIR che
allocano; e il modulo aggiunge FFT e convoluzione che non servono), LSP (quattro librerie da compilare),
Airwindows (controlli 0–1 senza dB, difficili da guidare con i preset).

## Obiettivi

### 1. Il plugin «fixomic Voce»

- Un `juce::AudioPluginInstance` scritto in fixomic, con descrizione propria: nome *fixomic Voce*,
  produttore *fixomic*, formato *fixomic* (interno), identificatore fisso. Lo crea la factory del catalogo
  quando il formato è *fixomic*; non passa mai dalla scansione esterna e non può finire nel blacklist.
- **Mono**: dichiara solo ingresso e uscita mono. `PluginChain` lo configura mono, elabora il canale 0 e lo
  copia sul canale 1 (comportamento esistente). Metà della CPU rispetto allo stereo.
- **Nel selettore dei plugin** compare per primo, con il dettaglio *Incluso in fixomic*.
- *Scelta del builder*: aggiunto dal selettore va **in cima alla catena**, subito dopo l'AEC, perché il gate
  deve vedere il segnale prima degli altri plugin; poi si sposta come ogni plugin. Gli altri plugin
  continuano ad andare in fondo.
- *Scelta del builder*: nella catena vuota il testo diventa «Nessun plugin: aggiungi *fixomic Voce* per
  pulire e bilanciare la voce, o un tuo plugin.»
- La riga della catena mostra, al posto del solo ritardo, `<preset>[ (modificato)] · <ritardo>`, per
  esempio *Chiara in chiamata · 3,0 ms*.
- Bypass, rimozione, riordino, salvataggio dello stato e finestra dell'editor usano i percorsi di oggi.
- Più istanze sono permesse (nessuna regola speciale); ognuna ha il suo preset e il suo stato.

### 2. Elaborazione

Ordine fisso dentro il plugin (*scelta del builder*, l'ordine classico per la voce parlata):

```
ingresso ─┬─────────────────────────► ritardo 2 ms ─► Gate (guadagno) ─► EQ ─► Compressore ─► De-esser ─► Protezione picchi (1 ms) ─► uscita
          └─► rilevatore del gate ──────────────┘ (guarda 2 ms avanti)
```

- **Latenza costante di 3 ms** (144 campioni a 48 kHz: 2 ms di lookahead del gate, 1 ms della protezione
  picchi), dichiarata con `setLatencySamples`. Resta uguale con i moduli accesi o spenti: un modulo spento
  non elabora ma il ritardo resta, così l'AEC e l'ascolto non vedono salti. *Scelta del builder*: il
  lookahead del gate evita di mangiare l'attacco delle consonanti («p», «t») anche con una riduzione
  profonda; costa 2 ms, dentro la tolleranza data dall'autore.
- Niente FFT, oversampling o fase lineare. Coefficienti ricalcolati solo quando un parametro cambia, con
  parametri smussati (circa 20–50 ms) così che preset, «Impara» e cursori non facciano click.
- Real-time: `processBlock` non alloca, non blocca, non registra log e non lancia eccezioni. Uno stato
  interno non finito (NaN, inf) viene azzerato al blocco successivo.

**Gate**
- Rilevatore: RMS di circa 10 ms sul segnale filtrato passa-alto a 100 Hz (il rimbombo non apre il gate).
- Soglia di apertura e soglia di chiusura (isteresi, 4–10 dB), hold, attacco, rilascio, riduzione (*range*:
  quanto abbassa da chiuso, da −6 a −80 dB; i preset non scendono sotto −30 dB, per non spezzare la voce né
  confondere la soppressione del rumore delle app).
- Guadagno smussato in dB, attacco rapido (circa 1 ms) che grazie al lookahead si apre prima della parola.

**EQ** (cinque bande fisse nel tipo, frequenze regolabili)
- Taglio dei bassi: passa-alto a 12 dB/ottava, 40–300 Hz, attivabile.
- *Corpo*: shelf basso, 60–400 Hz, ±12 dB.
- *Fango*: campana, 150–1000 Hz, ±12 dB, Q regolabile.
- *Presenza*: campana, 1,5–8 kHz, ±12 dB, Q regolabile.
- *Aria*: shelf alto, 5–16 kHz, ±12 dB.

**Compressore**
- Feed-forward, rilevatore RMS rapido (circa 5 ms), curva log con ginocchio morbido; soglia, rapporto
  (1:1–10:1), ginocchio, attacco, rilascio, guadagno di compensazione.

**De-esser**
- Divide il segnale con un filtro SVF a frequenza fissa: `uscita = basse + k·medie + G·alte`. Con `G = 1`
  l'uscita è identica all'ingresso (ricostruzione esatta, nessuna fase alterata); quando ci sono sibilanti
  `G` scende e abbassa solo la banda alta. Nessuna latenza, nessun ricalcolo dei coefficienti per campione.
- **Rilevazione relativa**: confronta il livello della banda alta con quello di tutto il segnale. Così la
  soglia non dipende dal volume del microfono e funziona anche senza «Impara». Sotto la soglia di chiusura
  del gate non interviene (non «de-essa» il fruscio).
- Parametri: frequenza (3–10 kHz), soglia relativa, rapporto, riduzione massima, attacco, rilascio.

**Protezione picchi**
- Limitatore con 1 ms di lookahead, tetto regolabile (predefinito −1 dBFS), rilascio circa 60 ms. Garantisce
  che l'uscita del plugin non superi il tetto, invece del taglio netto a ±1 che fa oggi `ProcessingGraph`.
  Attivabile.

### 3. Preset per obiettivo

Quattro preset, valori iniziali presi da preset vocali pubblici (EasyEffects «NPR voice», OBS, vocalis,
stream-mic) e dalle guide iZotope e RØDE, da rifinire all'ascolto:

| | Chiara in chiamata (predefinito) | Calda e piena | Stanza rumorosa | Naturale |
|---|---|---|---|---|
| Gate: isteresi / riduzione / hold / rilascio | 6 dB / −15 dB / 100 ms / 150 ms | 6 / −12 / 120 / 200 | 8 / −30 / 150 / 150 | 6 / −10 / 150 / 250 |
| Gate: posizione della soglia tra rumore e voce (con «Impara») | 40% | 35% | 50% | 30% |
| Taglio bassi | 90 Hz | 70 Hz | 120 Hz | 80 Hz |
| Corpo (shelf 150 Hz) | 0 dB | +2,5 dB | 0 dB | 0 dB |
| Fango (campana) | −2 dB a 300 Hz, Q 1 | −1,5 dB a 400 Hz | −3 dB a 250 Hz, Q 1,2 | 0 dB |
| Presenza (campana) | +2,5 dB a 3,5 kHz, Q 0,9 | +1 dB a 2,5 kHz | +2 dB a 3 kHz | 0 dB |
| Aria (shelf) | +1,5 dB a 10 kHz | −1 dB a 9 kHz | −1 dB a 8 kHz | 0 dB |
| Compressore: rapporto / ginocchio / attacco / rilascio | 3:1 / 6 dB / 8 ms / 120 ms | 2,5:1 / 8 / 20 / 200 | 3:1 / 6 / 10 / 150 | 2:1 / 10 / 15 / 180 |
| Compressore: soglia sotto il livello della voce (con «Impara») | 6 dB | 8 dB | 6 dB | 4 dB |
| De-esser: frequenza / soglia / riduzione massima | 5,5 kHz / −8 dB / 8 dB | 5 kHz / −9 / 6 | 6 kHz / −8 / 8 | 6 kHz / −6 / 6 |
| Protezione picchi | −1 dBFS | −1 dBFS | −1 dBFS | −1 dBFS |

- Senza «Impara» le soglie assolute valgono: gate aperto a −45 dBFS, compressore a −24 dBFS, compensazione
  +6 dB (un microfono a volume medio).
- **Livello obiettivo della voce in uscita**: −20 dBFS RMS durante il parlato (*scelta del builder*, vicino
  ai −18 LUFS di AES TD1008 per il parlato; la protezione picchi tiene i picchi sotto −1 dBFS).
- Il selettore del preset sta in cima all'editor. Scegliere un preset riscrive tutti i parametri (con
  dissolvenza dei parametri, senza click) e toglie *(modificato)*. *Scelta del builder*: nessuna conferma,
  è un'azione esplicita nell'editor; le misure di «Impara» non si perdono (vedi sotto).
- **(modificato)** compare quando l'utente muove un controllo dopo un preset o dopo «Impara».
- Non-obiettivo per ora: salvare preset propri (le regolazioni restano comunque salvate nello slot).

### 4. «Impara»

Un pulsante *Impara la mia voce* nell'editor.

1. **Silenzio** (3 s): «Resta in silenzio». Misura il rumore di fondo.
2. **Lettura** (10 s): «Leggi ad alta voce, con la voce di sempre», con una frase che contiene sibilanti e
   occlusive, per esempio: *«Sei sassi sul sentiero, sotto il sole di settembre: Paolo prende il treno per
   Pisa, Chiara canta piano e tutti aspettano la sera.»* Barra di avanzamento e livello.
3. **Risultato**: una riga per misura in parole semplici (rumore di fondo, volume della voce, sibilanti,
   timbro) e quanto il preset è stato adattato. Pulsanti *Fatto* e *Annulla* (che ripristina lo stato di
   prima).

- **Cosa ascolta**: l'ingresso del plugin stesso, cioè la voce dopo l'eco e dopo gli eventuali plugin messi
  prima. Il thread audio copia i campioni in un buffer preallocato quando «Impara» parte (circa 13 s, 2,5 MB,
  liberato alla fine); l'analisi gira dopo, fuori dal thread audio.
- **Microfono acceso solo per «Impara»**: se nessuna app usa fixomic Mic, «Impara» chiede al motore di
  aprire l'IO, come farebbe un'app (compare il pallino arancione), e lo rilascia alla fine con la stessa
  attesa di oggi. Se il microfono non parte entro 5 s, dice perché (lo stato del motore) e non misura nulla.
- **Misure** (su frame di 20 ms; i frame di silenzio digitale, sotto −120 dBFS, come gli zeri di un
  dispositivo che si avvia o di un plugin a monte che parte, non contano in nessuna misura):
  - rumore di fondo `N`: 10° percentile del livello nel silenzio (e nei frame più bassi della lettura;
    con meno di 1 s di silenzio vero, solo di questi);
  - voce `S`: mediana dei frame di parlato (frame oltre `N + 10 dB`), e picco;
  - sibilanti: distribuzione del rapporto banda alta / tutto il segnale nei frame di parlato;
  - timbro: spettro medio a terzi d'ottava del parlato, confrontato con lo spettro medio del parlato di
    Byrne et al. (1994, LTASS universale), entrambi normalizzati sulla loro media 200 Hz–8 kHz.
- **Cosa regola** (il carattere del preset non cambia):
  - gate: apertura a `N + p·(S − N)` con `p` del preset, mai sotto `N + 8 dB` né sopra `S − 10 dB`; la
    chiusura segue l'isteresi del preset, mai sotto `N + 3 dB`;
  - compressore: soglia `S − profondità del preset`; compensazione per portare la voce compressa a −20 dBFS
    RMS, limitata tra −6 e +20 dB;
  - de-esser: la soglia resta quella del preset (il rilevamento è relativo, quindi non dipende dal livello);
    le sibilanti misurate servono solo per la nota del risultato e restano salvate;
  - EQ: correzione di metà della differenza dallo spettro medio, limitata a ±3 dB, su Corpo (solo tagli: non
    si gonfiano i bassi di una voce che ne ha pochi), Fango (solo tagli), Presenza e Aria (da −3 a +2 dB).
- **Controlli**: una lettura tutta di silenzio digitale → lo stesso messaggio di quando non arriva audio;
  meno di 3 s di parlato → «Non ti ho sentito abbastanza: riprova più vicino al microfono»;
  voce a meno di 15 dB dal rumore → avviso e riduzione del gate limitata a −6 dB; picchi oltre −0,5 dBFS →
  «Il microfono satura: abbassane il volume nelle Impostazioni».
- **Per microfono**: lo stato del plugin conserva le **misure** (non i parametri) per ogni microfono,
  identificato da UID e canale d'ingresso. fixomic dice al plugin qual è il microfono in uso; se ha misure
  per quel microfono le applica al preset scelto, altrimenti usa i valori del preset e l'editor suggerisce
  «Impara». Cambiare preset ricalcola i parametri dalle stesse misure: «Impara» non va ripetuto.

### 4b. Cosa si salva e da dove vengono i parametri

*Scelte del builder*, dopo la rilettura del design:

- **Lo stato salvato** contiene: l'id del preset; le misure di «Impara» per ogni microfono (UID e canale),
  ognuna con il volume d'ingresso di macOS in dB al momento della misura, se il dispositivo lo dichiara; le
  **regolazioni dell'utente come scarti** dal valore calcolato (per esempio «Presenza +1,5 dB rispetto al
  preset»), solo per i parametri toccati.
- **I parametri si ricalcolano** all'apertura, al cambio di microfono e al cambio di preset:
  `valore = preset (con le misure del microfono in uso, se ci sono) + scarto dell'utente`.
  - I valori dei preset stanno nel codice: quando l'autore li rifinisce a orecchio, arrivano anche a chi ha
    già fixomic Voce nella catena, con le sue regolazioni sopra.
  - Una regolazione fatta su un microfono resta valida sull'altro, perché è uno scarto.
  - *(modificato)* = almeno uno scarto diverso da zero.
  - Scegliere un preset azzera gli scarti; «Impara» li azzera anche (*Annulla* ripristina tutto com'era).
- **Volume del microfono**: se il volume d'ingresso di macOS cambia rispetto a quello della misura (per
  esempio perché «Impara» ha detto di abbassarlo, o dal cursore delle Impostazioni), i livelli misurati si
  spostano della stessa differenza in dB, quindi soglie e guadagno restano giusti senza rifare «Impara».
  Se il dispositivo non dichiara il volume in dB, le misure restano come sono.
- **Plugin messi prima di fixomic Voce**: fixomic non se ne accorge. L'editor mostra la data di «Impara» e
  il tooltip del pulsante dice di ripeterlo se cambia ciò che sta prima nella catena.

### 5. Editor

- Finestra propria (come gli altri editor, accanto al pannello), in italiano, nello stile di `DESIGN.md`
  (colori, tipografia e componenti del pannello), chiara e scura.
- In alto: selettore del preset, *Impara la mia voce*, una riga di stato («Regolato sulla tua voce ·
  Microfono esterno · 7 dic» oppure «Non ancora regolato su questo microfono»).
- Sotto, i cinque moduli in colonna, ognuno con interruttore, i due o tre controlli principali e un
  indicatore (gate aperto/chiuso, riduzione del compressore e del de-esser, intervento della protezione):
  - Gate: *Soglia*, *Riduzione*;
  - EQ: *Taglio bassi*, *Corpo*, *Fango*, *Presenza*, *Aria* (guadagni; frequenza del taglio);
  - Compressore: *Soglia*, *Rapporto*, *Guadagno*;
  - De-esser: *Soglia*, *Frequenza*, *Riduzione massima*;
  - Protezione picchi: *Tetto*.
- *Avanzate* (chiuso di base) mostra tutti gli altri parametri: isteresi, hold, attacco e rilascio, frequenze
  e Q dell'EQ, ginocchio.
- Testi senza gergo dove si può: «Soglia», «Riduzione», «Guadagno»; un tooltip di una riga per ogni modulo.

## Non-obiettivi

- Adattamento continuo durante la chiamata (AGC), riduzione del rumore a spettro, restauro con IA.
- Preset salvati dall'utente, importazione ed esportazione.
- Una versione AU/VST3 del plugin per altri programmi.
- Visualizzazione dello spettro o curve dell'EQ disegnate.
- Reverb, saturazione, doppiatura e altri effetti «di carattere».
- Cambiare la riduzione del rumore o il guadagno automatico di Discord o Zoom.

## Anti-obiettivi

- Click, buchi o salti di latenza quando si cambia preset, si usa «Impara» o si muove un controllo.
- Una voce «pompata», spezzata tra le parole o con le consonanti mangiate.
- Un carico di CPU che si nota accanto all'AEC3, o allocazioni sul thread audio.
- Cambiare il suono di chi ha già una catena senza che lo chieda.
- Un editor da studio di registrazione: decine di manopole in vista.

## Vincoli

- Quelli della v1: C++20, JUCE 8, thread audio real-time safe, solo 48 kHz, interfaccia in italiano, codice
  e commenti in inglese, nessuna finestra modale di sistema.
- **CPU**: obiettivo sotto l'1% di un core M1 per un'istanza a 48 kHz mono (misurato in Release con un test
  di prestazioni, scritto nella documentazione).
- **Memoria**: nessuna allocazione oltre ai buffer di ritardo e, solo durante «Impara», il buffer di 2,5 MB.
- **Latenza**: 144 campioni costanti (3,0 ms), dichiarati.
- **Licenze**: codice nuovo sotto AGPL-3.0-or-later; `NOTICE` cita i lavori da cui vengono gli algoritmi
  e i valori dei preset, e le licenze di qualunque codice copiato.
- Il comportamento di `PluginChain` non cambia; al massimo `SlotInfo` riceve un campo di testo. La
  correzione dei sidechain sul ramo `fix/sidechain-buses` resta da unire, e così non va in conflitto.
- **Ramo** (*scelta del builder*): `feat/voce` parte da `feat/mic-gain` (main più il volume del microfono,
  che serve a «Impara»), non da `feat/ascoltati`, che è a metà (Task 7–9) e aspetta una prova sul
  dispositivo. Ordine di unione: `feat/mic-gain`, poi `feat/voce`; «Ascoltati» si unisce dopo.
- La richiesta di «Impara» al motore è un'altra fonte di richiesta in `AppController`, accanto alle app:
  `motore acceso = app che usano fixomic Mic || Impara in corso`. Lo stesso schema che il Task 7 di
  «Ascoltati» prevede per l'ascolto, che ci aggiungerà la sua fonte.
- Le prove a orecchio e con il microfono vero spettano all'autore: di notte niente suoni in cuffia
  (vedi `.superpowers/PER-TE.md`).

## Lasciato al builder

- La struttura dei file (per esempio `src/voice/`), i nomi delle classi e il formato XML dello stato.
- Come il catalogo e la factory riconoscono il formato *fixomic*, e come la riga della catena riceve il
  nome del preset (per esempio un campo in più in `SlotInfo`, riempito da `AppController`).
- Come «Impara» chiede al motore di aprire l'IO (una richiesta in più accanto a quella delle app, come
  prevede il piano di «Ascoltati» per l'ascolto) e come fixomic comunica al plugin il microfono in uso.
- I tempi esatti degli inseguitori, dello smussamento dei parametri e i limiti dei cursori, entro quanto
  scritto sopra.
- L'aspetto dell'editor, con la skill di design e `DESIGN.md`.
- I valori fini dei preset, partendo dalla tabella; l'autore li approva a orecchio.

## Riferimenti

- Spec v1: `docs/superpowers/specs/2026-11-11-fixomic-design.md`; ascolto dal vivo:
  `docs/superpowers/specs/2026-11-18-ascoltati-design.md`; bozza superata:
  `2026-11-17-voice-presets-design.md` (ramo `feat/voice-presets`).
- Codice toccato: `src/plugins/PluginCatalog.*` (factory, elenco), `src/app/AppController.*` (aggiunta in
  cima, microfono in uso, richiesta per «Impara»), `src/ui/ChainModel.*`, `ChainList.cpp`,
  `PluginPicker.cpp`, `src/dsp/PluginChain.h` (solo `SlotInfo`), `CMakeLists.txt`, `NOTICE`.
- Algoritmi: A. Simper, «Linear Trapezoidal Integrated SVF» (Cytomic, 2013); D. Giannoulis, M. Massberg,
  J. Reiss, «Digital Dynamic Range Compressor Design — A Tutorial and Analysis», JAES 60(6), 2012; OBS
  `plugins/obs-filters/noise-gate-filter.c`; Ardour `libs/plugins/a-eq.lv2`, `a-comp.lv2`; Signalsmith
  Audio, «Designing a straightforward limiter» (2022).
- Spettro medio del parlato: D. Byrne et al., «An international comparison of long-term average speech
  spectra», JASA 96(4), 1994 (valori a terzi d'ottava, 63 Hz–16 kHz: 38,6 43,5 54,4 57,7 56,8 60,2 60,3
  59,0 62,1 62,1 60,5 56,8 53,7 53,0 52,0 48,7 48,1 46,8 45,6 44,5 44,3 43,7 43,4 41,3 40,7 dB).
- Preset di partenza: EasyEffects «NPR voice» (gist jtrv), OBS (noise gate e compressor, valori
  predefiniti), geodro/vocalis, koshizuow/stream-mic; Nectar 4 Vocal Assistant
  (docs.izotope.com/nectar4/en/assistant) come riferimento del flusso.
