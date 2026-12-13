# fixomic Voce: riascoltarsi prima e dopo, e provare i parametri sulla propria voce — Design

Data: 12/12/2026. Stato: approvato dall'autore il 12/12/2026.

## Intento

Oggi fixomic Voce cambia la voce senza che l'utente possa sentire cosa fa: «Impara la mia voce» ascolta,
regola i parametri e scrive delle note, ma l'unico modo di sapere come si suona è chiederlo a chi ascolta in
chiamata. Lo stesso vale quando si sposta un cursore.

Questo lavoro aggiunge due cose alla finestra di fixomic Voce:

1. alla fine di «Impara», due pulsanti per riascoltare la frase letta **com'era al microfono** e **con fixomic
   Voce**, prima di scegliere *Fatto* o *Annulla*;
2. una sezione **«Prova la tua voce»**: si registra una frase qualsiasi, senza testo da leggere, fino a circa
   30 s, poi la si riascolta in loop e ogni regolazione si sente subito sulla registrazione.

Sostituisce «Ascoltati», l'ascolto dal vivo in cuffia del ramo `feat/ascoltati`, cancellato il 12/12 su
richiesta dell'autore.

### Perché

Le parole dell'autore: è «una cosa che gli utenti vorrebbero sentire con le proprie orecchie: che cosa fa il
software». E ancora: dare modo all'utente di «cambiare i parametri, registrarsi e sentirsi».

Perché registrare invece di ascoltarsi dal vivo: dal microfono alla cuffia fixomic aggiunge circa 36 ms (19
solo la cancellazione dell'eco; il calcolo è nella spec di «Ascoltati», ora in
`.superpowers/backup/ascoltati/`). Oltre i 10–15 ms chi parla sente due voci, quella «dentro la testa» e
quella in ritardo in cuffia, cioè un'eco che non si può togliere finché la cancellazione dell'eco è accesa.
Con gli altoparlanti, in più, il microfono riprende il suono e fischia. Riascoltare una registrazione non ha
nessuno dei due problemi e fa sentire la voce come la sentono gli altri.

### Successo

- Finito «Impara», l'utente preme *Originale* e *Con fixomic Voce*, passa dall'uno all'altro durante la
  stessa frase e capisce in pochi secondi cosa ha fatto Voce; poi sceglie *Fatto* o *Annulla* sapendo cosa
  tiene.
- Con «Prova la tua voce» l'utente registra una frase, la lascia girare in loop e, mentre trascina un
  cursore (per esempio *Presenza*), sente il cambiamento subito, senza click e senza registrarsi di nuovo.
- In chiamata non cambia niente finché non si riascolta: la voce inviata alle app è identica, campione per
  campione, con o senza queste funzioni. Mentre si riascolta, chi è in chiamata sente silenzio, non la
  registrazione, e l'utente lo sa perché la finestra e il pannello lo dicono.

## Decisioni dell'autore (12/12/2026)

- **Il «prima» è l'originale** (scelta A): la voce esattamente come l'ha presa il microfono, prima di
  qualsiasi elaborazione di fixomic Voce; il «dopo» è con fixomic Voce com'è regolato in quel momento. Non un
  terzo ascolto «solo preset».
- **Registrazione libera in loop con le regolazioni in diretta** (scelta A): la registrazione si ripete e ogni
  regolazione si sente subito, non solo dal prossimo ascolto.
- **Elaborazione in diretta** (approccio 1, sotto): la riproduzione passa la registrazione dentro una seconda
  copia dell'elaborazione di Voce, che legge le regolazioni del momento.
- Le proposte del confronto dopo «Impara» e della sezione «Prova la tua voce» (sezioni 1 e 2) sono state
  presentate all'autore e approvate così («perfetto»).
- **In chiamata si può riascoltare, e intanto fixomic Mic manda silenzio** (scelta B, dopo la revisione):
  fixomic esclude i propri suoni dal riferimento della cancellazione dell'eco, quindi una riproduzione dagli
  altoparlanti arriverebbe al microfono e da lì alla chiamata. Scartate: riascolto spento mentre un'app usa
  fixomic Mic (A: inutilizzabile con un'app che tiene fixomic Mic sempre aperto) e riascolto solo in cuffia
  (C: riconoscere la cuffia costa e non è affidabile con tutte le cuffie USB).
- Niente ascolto dal vivo: «Ascoltati» è cancellato.

## Approcci considerati

| | **1. Elaborazione in diretta (scelto)** | 2. Ricalcolo a ogni modifica | 3. Riprendere «Ascoltati» |
|---|---|---|---|
| Come | Il lettore passa la registrazione in una seconda copia dei moduli di Voce, blocco per blocco, leggendo i parametri del momento | A ogni modifica la registrazione intera si rielabora in sottofondo (~0,1 s per 30 s) e un lettore semplice suona il risultato | Il codice cancellato di `feat/ascoltati` (ultimo commit `d930011`, recuperabile per circa un mese) suonava già in cuffia |
| Un cursore trascinato | Si sente entro un blocco, ~10 ms | Cambia a scatti ogni 0,1–0,2 s; ogni scambio di buffer va sfumato | Come 1 |
| Costo | Medio: i moduli di Voce devono poter girare in una seconda istanza che legge gli stessi parametri | Medio-basso, ma è la diretta di 1 fatta peggio | Alto: pensato per l'ascolto dal vivo, rifiuta altoparlanti e Bluetooth, insegue la deriva del clock del microfono |
| Scartato perché | — | Peggiore di 1 proprio nella cosa che l'autore ha scelto | Le sue regole non servono qui; adattarlo costa più che un lettore semplice |

Una seconda copia dei moduli costa poco: fixomic Voce usa lo 0,32% di un core M1 (`docs/acceptance.md`).

## Obiettivi

### 1. Il confronto alla fine di «Impara»

- Nella schermata del risultato di «Impara» (note, *Fatto*, *Annulla*), sopra *Fatto* e *Annulla*, una riga
  **Ascolta**: *Originale* e *Con fixomic Voce*, una barra della posizione e il tempo («0:04 / 0:10»).
- Suona solo la **lettura** (i 10 s dopo il silenzio), non i 3 s di silenzio iniziale.
- *Con fixomic Voce* usa le regolazioni appena calcolate da «Impara», cioè quelle che restano con *Fatto*.
- Dopo *Fatto*, e anche dopo *Annulla* (*scelta del builder*: la registrazione è comunque la voce
  dell'utente e serve per provare), la lettura diventa la registrazione di «Prova la tua voce».
- Se «Impara» fallisce non c'è confronto.

```
Impara la mia voce
  Regolato sulla tua voce · Microfono esterno · 12 dic
  · Livello alzato di 4 dB · ...
  Ascolta:  [▶ Originale]  [▶ Con fixomic Voce]   ━━━━○──── 0:04 / 0:10
  [Fatto]  [Annulla]
```

### 2. «Prova la tua voce»

Una sezione nuova della finestra di fixomic Voce, subito sotto «Impara la mia voce», con tre stati:

- **Vuota**: una riga di spiegazione («Registra una frase qualsiasi e ascolta la differenza mentre regoli»)
  e **Registra**.
- **Mentre registra**: **Stop**, il tempo sul massimo («0:07 / 0:30») e il livello d'ingresso (lo stesso
  indicatore della lettura di «Impara»). A 30 s la registrazione si ferma da sola.
- **Pronta**: *Originale* e *Con fixomic Voce*, la barra della posizione con il tempo, e **Nuova
  registrazione**, che sostituisce quella che c'è.

```
Prova la tua voce
  Registra una frase qualsiasi e ascolta la differenza mentre regoli.
  [● Registra]

  — mentre registri —
  [■ Stop]   0:07 / 0:30   ▮▮▮▮▮▯▯▯

  — dopo —
  [▶ Originale]  [▶ Con fixomic Voce]   ━━━○──── 0:03 / 0:12   [● Nuova]
```

- **Cosa registra**: lo stesso punto di «Impara», l'ingresso del plugin, cioè la voce dopo la cancellazione
  dell'eco e dopo gli eventuali plugin messi prima di Voce nella catena, prima di qualsiasi elaborazione di
  Voce.
- **Microfono**: se nessuna app usa fixomic Mic, *Registra* chiede al motore di aprire l'IO come fa
  «Impara» (compare il pallino arancione), e *Stop* lo rilascia con la stessa attesa di oggi. Se non arriva
  audio entro 5 s, la sezione lo dice con lo stesso messaggio di «Impara» (con il motivo, se l'app lo
  conosce) e non tiene niente.
- **Una registrazione per volta**: una nuova sostituisce la precedente, anche quella di «Impara». Mentre
  «Impara» ascolta non si può registrare, e viceversa. *Registra* ferma la riproduzione.

### 3. La riproduzione

Vale per entrambe le sezioni: c'è **un solo lettore e una sola registrazione** per fixomic Voce, e le due
righe di pulsanti comandano lo stesso lettore.

- **In loop**: la registrazione si ripete finché l'utente non la ferma. Il punto di ripresa è sfumato (pochi
  millisecondi) per non fare click.
- **Originale / Con fixomic Voce**: premendo l'altro pulsante mentre suona, la riproduzione passa all'altra
  versione **nello stesso punto** della frase, con una dissolvenza breve. Le due versioni sono allineate:
  l'originale è ritardato quanto la latenza di Voce (144 campioni), così lo scambio non salta indietro.
  Premendo il pulsante che sta suonando, la riproduzione si ferma.
- **Regolazioni in diretta**: ogni cambiamento dei parametri di Voce si sente entro un blocco: cursori,
  interruttori, *Ripristina*, cambio di preset, anche le regolazioni scritte da «Impara». L'elaborazione
  della riproduzione legge gli stessi parametri del plugin nella catena, quindi non deve inseguirli.
- **Volume**: nessun pareggio tra le due versioni. *Con fixomic Voce* di solito è più forte, ed è quello che
  ricevono gli altri: il volume fa parte di ciò che fa Voce. Solo il volume del Mac decide quanto forte si
  sente.
- **Dove si sente**: l'uscita attuale del Mac (cuffie o altoparlanti), in stereo con lo stesso segnale sui
  due canali. Se l'uscita cambia (cuffie staccate o collegate) la riproduzione la segue o si ferma, senza
  errori a schermo (*scelta del builder* quale delle due, purché senza colpi).
- **Quando si ferma da sola**: alla chiusura della finestra di Voce, a *Registra* e all'avvio di «Impara»,
  quando lo slot di Voce viene tolto dalla catena, all'uscita da fixomic, e quando fixomic smette di essere
  l'app in primo piano (*scelta del builder*: chi torna alla chiamata, per esempio cliccando su Discord, deve
  ritrovare il microfono senza pensarci).
- **Un solo lettore in tutta l'app** (*scelta del builder*): con più fixomic Voce nella catena, ognuno ha la
  sua registrazione, ma avviare la riproduzione in uno ferma quella dell'altro.
- **Quanto vive la registrazione**: solo in memoria, per ogni fixomic Voce della catena, finché non ne arriva
  una nuova, si toglie Voce dalla catena o si chiude fixomic. Non va mai su disco e non entra nello stato
  salvato del plugin.

### 3b. Mentre si riascolta, fixomic Mic è in silenzio

- Finché la riproduzione suona, fixomic Mic manda silenzio a tutte le app che lo leggono, con una
  dissolvenza breve all'inizio e alla fine (*scelta del builder*: circa 10–20 ms, come il silenzio di avvio
  che il grafo applica già all'uscita). Quando la riproduzione si ferma, la voce torna da sola.
- Vale sempre, anche senza chiamata: così non c'è un caso in cui la registrazione arriva a un'app.
- **Avviso ben visibile**, solo mentre la riproduzione suona:
  - nella finestra di Voce, accanto ai pulsanti di ascolto, una riga nel colore dei problemi: «Mentre
    ascolti, chi è in chiamata non ti sente» (se un'app usa fixomic Mic) oppure «Mentre ascolti, fixomic
    Mic è in silenzio» (se nessuna lo usa);
  - nel pannello, la riga di stato in alto dice che fixomic Mic è in silenzio per il riascolto, al posto
    dello stato normale; il misuratore *Uscita* scende a zero, perché misura ciò che va a fixomic Mic.
- La registrazione non è toccata: si può registrare durante una chiamata (chi ascolta continua a sentire
  la voce), solo il riascolto mette in silenzio.

### 3c. Quando fixomic Voce è disattivato (*scelte del builder*, dopo la revisione)

Un fixomic Voce disattivato nella catena (il suo interruttore, o il *Bypass* di tutto il pannello) non
riceve audio: la catena salta i plugin disattivati.

- *Registra* e *Impara la mia voce* sono disattivati, con una riga che dice perché e cosa fare («Attiva
  fixomic Voce nella catena per registrare»; con il Bypass globale, «Spegni Bypass nel pannello…»), invece
  di aspettare 5 s e dire che non arriva audio.
- Una registrazione che c'è già si può riascoltare. *Con fixomic Voce* applica comunque l'elaborazione di
  Voce, così l'utente sente cosa farebbe acceso; una riga ricorda che in chiamata Voce è spento.

## Non-obiettivi

- Ascolto dal vivo in cuffia (vedi *Perché*).
- Far passare la registrazione dagli altri plugin della catena: *Con fixomic Voce* è solo Voce. Servirebbero
  seconde copie dei plugin di terze parti.
- Salvare, esportare o condividere le registrazioni; più registrazioni tenute insieme.
- Forma d'onda, spettro o altri disegni della registrazione.
- Scegliere un'uscita diversa da quella del Mac.
- Confrontare due regolazioni salvate tra loro (A/B di preset): si confronta solo originale e Voce del
  momento.

## Anti-obiettivi

È un fallimento, anche se suona bene, se:

- la riproduzione arriva a fixomic Mic, cioè a chi ascolta in chiamata, anche passando dagli altoparlanti al
  microfono;
- cambia la voce inviata alle app, anche di un campione, fuori dal silenzio voluto durante il riascolto; o
  aggiunge al thread audio del motore più di un controllo atomico e di una dissolvenza, o allocazioni e lock;
- il silenzio di fixomic Mic dura più della riproduzione, o arriva senza l'avviso;
- fa click o colpi allo scambio tra le versioni, al punto di ripresa, all'avvio, allo stop o quando cambia
  l'uscita;
- cambia la frequenza di campionamento o il volume dell'uscita del Mac per le altre app;
- scrive la voce su disco, o la tiene dopo la chiusura di fixomic;
- accende il microfono da sola, o lo lascia acceso dopo *Stop*.

## Vincoli

- Quelli della v1 e di fixomic Voce: C++20, JUCE 8, thread audio real-time safe, solo 48 kHz nel motore,
  interfaccia in italiano, codice e commenti in inglese, nessuna finestra modale di sistema, stile di
  `DESIGN.md` in chiaro e scuro.
- **Elaborazione condivisa**: la catena dei moduli di Voce (gate, EQ, compressore, de-esser, protezione
  picchi, con il livello d'ingresso per il de-esser e la consegna dei parametri ai moduli solo quando
  cambiano) diventa un pezzo riusabile, usato sia da `processBlock()` sia dalla riproduzione. Le due istanze
  hanno stati separati (inviluppi, linee di ritardo) e leggono gli stessi parametri atomici. Un test verifica
  che l'uscita del plugin nella catena resti identica, campione per campione, a quella di oggi.
- **Registrazione**: lo stesso meccanismo di «Impara» (buffer allocato sul thread dei messaggi prima di
  partire, pubblicato con un puntatore atomico e protetto da un hazard pointer). Massimo 30 s a 48 kHz mono,
  circa 5,8 MB in float, allocati solo per la registrazione. La lettura di «Impara» (10 s, circa 1,9 MB) si
  tiene invece di liberarla dopo l'analisi.
- **Richiesta al motore**: la registrazione è una fonte di richiesta in `AppController` come «Impara»:
  `motore acceso = app che usano fixomic Mic || Impara in corso || registrazione in corso`. La riproduzione
  non chiede niente al motore: suona anche a motore fermo.
- **Uscita**: la riproduzione usa l'uscita predefinita di macOS, fuori dal motore e dal grafo, e non scrive
  mai in fixomic Mic. Il riferimento della cancellazione dell'eco **esclude i suoni di fixomic**
  (`SystemAudioTap.mm`, `initMonoGlobalTapButExcludeProcesses`): la cancellazione dell'eco non toglie la
  riproduzione dal microfono. Per questo fixomic Mic va in silenzio (3b).
- **Silenzio di fixomic Mic**: un flag atomico letto dal grafo e una dissolvenza applicata all'uscita finale
  prima del misuratore d'uscita, come `ProcessingGraph::armStartupMute()`. La cancellazione dell'eco e la
  catena continuano a girare sotto.
- **Avviso di audio di sistema muto**: `TapSilenceWatch` conta i secondi in cui l'uscita del Mac suona e il
  riferimento resta muto, e alla fine avvisa che il permesso potrebbe mancare. Una riproduzione di fixomic fa
  esattamente questo (suona, ed è esclusa dal riferimento): quei secondi non vanno contati, altrimenti
  compare un falso avviso.
- **Ciclo di vita**: il lettore si ferma e si chiude prima che il processore che legge venga distrutto.
- **CPU**: con la riproduzione attiva, il carico in più resta dell'ordine di una seconda istanza di Voce
  (sotto l'1% di un core M1).
- Le prove a orecchio spettano all'autore: di notte niente suoni in cuffia (vedi `.superpowers/PER-TE.md`).
- **Ramo**: `feat/prova-voce`, da `main`. La correzione dei sidechain (PR #3) tocca `PluginChain`, non Voce:
  si uniscono in qualsiasi ordine.

## Lasciato al builder

- Con cosa si suona sull'uscita del Mac. *Scelta del builder suggerita*: `AVAudioEngine` con un
  `AVAudioSourceNode` a 48 kHz mono, collegato al mixer, che converte alla frequenza dell'uscita e segue
  l'uscita predefinita (ripartendo alla notifica di cambio di configurazione).
- Dove vivono il lettore e la registrazione (nel processore, nell'editor o in `AppController`), purché
  valgano le regole di *Quanto vive la registrazione* e *Ciclo di vita*.
- Come si comportano gli stati di Voce nella riproduzione allo scambio, al punto di ripresa e quando parte
  (azzerati o lasciati scorrere), purché senza click.
- I tempi esatti delle dissolvenze, la durata minima di una registrazione utile e cosa dire se è troppo
  breve.
- L'aspetto delle due righe, con `DESIGN.md` e la skill di design; i testi esatti, in italiano.
- I nomi delle classi e dei file.
- Che cosa mostrano gli indicatori dei moduli (gate, riduzioni) durante la riproduzione: ciò che si sente o
  il microfono dal vivo.
- Se la chiusura della finestra durante una registrazione la ferma tenendo quanto registrato, o la scarta.

## Riferimenti

- Spec di fixomic Voce: `docs/superpowers/specs/2026-12-07-fixomic-voce-design.md` (sezioni 4 e 5:
  «Impara» e l'editor).
- Il ritardo dell'ascolto dal vivo: spec di «Ascoltati», sezione *Il ritardo atteso*, in
  `.superpowers/backup/ascoltati/2026-11-18-ascoltati-design.md`.
- Codice: `src/voice/VoiceProcessor.{h,cpp}` (`processBlock()`, `Capture`, «Impara»),
  `src/ui/VoiceEditor.{h,cpp}`, `src/app/AppController.cpp` (`learnDemand_`), `src/plugins/PluginWindows.cpp`,
  `src/dsp/ProcessingGraph.h` (`armStartupMute()`), `src/dsp/PluginChain.cpp` (i plugin disattivati non
  ricevono audio), `src/platform/mac/SystemAudioTap.mm`, `src/platform/mac/TapSilenceWatch.h`.
