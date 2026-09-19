<!-- SPDX-License-Identifier: MIT -->
# Tre tab System nel Settings esistente — candidato sorgente

## Requisito e stato

Settings è il contenitore. **Bluetooth, Display e Risparmio energetico** si
aggiungono a Layers, Input, Audio e Template. Audio/GoXLR non è duplicato né
trasformato in un altro contenitore. I controlli sono interni ai tab, non launcher
per altre applicazioni. L'host è nel worktree fratello `synapse-os-system-tabs`.

Questa è una **prima implementazione parziale, qualificata in isolamento**.
Non è installata, non è una composizione canonica e non autorizza attivazioni.
Non è stato contattato il target `.163` per questa implementazione.

| Tab | Implementato | Non implementato/qualificato |
|---|---|---|
| Bluetooth | Inventario bounded; ricerca 5s con stop della sola propria sessione; pairing in uscita PIN/passkey/confronto/display e cancellazione; connect/disconnect, trust/untrust e radio on/off con piani separati; rimozione esplicita con verifica dell'assenza; blocca/sblocca dispositivo con conferma; diagnostica soft/hard rfkill su richiesta e sblocco software esplicito | rfkill/kernel/permessi reali; discovery/concorrenza reali; owner/agenti reali, pairing in ingresso, persistenza trust e hardware |
| Display | Backlight esposti dal kernel, slider in bozza, applicazione via logind e readback del driver; inventario monitor Wayland esplicito e separato, modalità/posizione/scala/trasformazione riferite e valori ignoti | Cambi layout, risoluzione, scala, refresh, mirror, HDR/ICC, gamma, DDC/CI; provider reale e recupero indipendente dalla GUI |
| Risparmio energetico | Profili manuali standard pubblicati; hold bloccanti; dettagli di degradazioni e BatteryAware; configurazione confermata dell’adattamento del provider esistente a batteria/alimentatore; inventario batterie UPower esplicito, stime e protezione ricarica in sola lettura | Modifica soglie di ricarica; cronologia; profili personalizzati AC/batteria, idle/coperchio/suspend/ibernazione, lock/resume; effetti reali, persistenza, owner concorrenti e misura del risparmio |

Nessun daemon DMS, Blueman o policy energetica viene aggiunto od avviato.
Il pairing esplicito usa un **agente temporaneo per operazione**, non un daemon;
RegisterAgent può diventare fallback default in BlueZ: vedere il
[contratto pairing e ownership](bluetooth-pairing.md) prima di qualunque live.
Il riuso riguarda **BlueZ, logind, PowerProfiles e UPower già attivi**, tramite libsystemd.
Dev8 aggiunge l'[inventario monitor in sola lettura](display-outputs.md), tramite
libwayland-client e output-management v1–v4. Nessun `configuration/test/apply`:
nel pin Hyprland studiato test è uno stub e disable-head può programmare reload
prima di apply. Il recupero indipendente non è implementato/qualificato; perciò i
cambi restano disabilitati. Nessun probe del compositor reale è stato eseguito.
Non viene importata l'interfaccia DMS.
Dev9 aggiunge [dettagli energetici e BatteryAware](power-provider.md), con comandi
e schemi propri: riusa il provider già attivo, non un secondo daemon. Nel pin
PPD0.30 il setter reinizializza driver e rilascia hold: piano bloccato con hold
noti/ignoti, watch, una Set, readback e uncertainty conservativa. Non è scelta
personalizzata di profili AC/batteria né gestione di idle/coperchio/suspend.
Dev10 aggiunge [batterie UPower in sola lettura](battery-inventory.md), su pulsante
esplicito, separate da BatteryAware: misure/stime e protezione ricarica informativa,
nessun setter, polling o avvio del provider. UPS/periferiche/aggregato non sono
confusi con batterie fisiche; PPD può essere assente indipendentemente.
Il candidato dev3 aggiunge [controlli dispositivo/radio](bluetooth-controls.md):
nessun agente aggiuntivo per questi comandi, nessun trust automatico. Il readback
resta un modello BlueZ, non una prova di persistenza o funzionamento fisico.
Radio off può interrompere anche input, discovery e pairing di altre applicazioni.
Dev4 aggiunge [rimozione esplicita](bluetooth-forget.md): radio già accesa,
conferma distruttiva separata, una RemoveDevice e verifica dell'assenza nel
medesimo controller. Non è un blocco né una prova di cancellazione durevole.
Dev5 aggiunge [blocca/sblocca dispositivo](bluetooth-block.md): un setter Blocked,
nessun trust o cambio radio/rfkill implicito. Il readback del provider non
certifica rifiuto nel kernel, disconnessione o persistenza; i profili possono
cambiare anche prima di un errore. Un device noto bloccato non avvia il pairing.
Dev6 aggiunge [ricerca interrompibile](bluetooth-scan.md): una StartDiscovery,
poi al massimo una StopDiscovery sullo stesso sender/controller. Stop riguarda
solo la propria sessione: Discovering può restare true per altri client e non
certifica silenzio RF. Nessun setter radio/filtro/agente. Il rilascio non verificato
resta incerto anche dopo un errore o timeout con Discovering=false.
Dev7 aggiunge [diagnostica rfkill e sblocco software](bluetooth-rfkill.md), separati
anche da BlueZ assente. «Controlla blocchi radio» non parte implicitamente aprendo
il tab: l'apertura del device può completare una policy kernel pendente. Nessuna
write dal check/piano; apply invia una sola CHANGE con tipo Bluetooth e un indice
verificato. Soft/hard distinti, hard read-only; niente sblocco globale, elevazione
o Powered implicito. Successo richiede readback kernel, non prova RF fisica.

## Confini e build

- `src/synapse_settings.c`: il core pubblico aggiunge il comando `system` e il
  registro sezioni v3. Il codice Audio non cambia. Il dispatcher valida il helper
  regolare root-owned/non-scrivibile da altri/non-setuid e usa `execv`, senza shell,
  mantenendo PID, process group e parent-death signal.
- `system/core.c`, `system/pairing.c` e `system/rfkill.c`: autorità C11 finita/headless. Dipende da libsystemd, json-c e
  OpenSSL Crypto, non da Qt. Non accetta JSON arbitrario, percorsi eseguibili o
  comandi liberi dalla presentazione. Il descriptor scan accetta un solo record
  JSON canonico di cancellazione; non è un canale credenziali.
- `system/bridge.{h,cpp}`: adapter tipizzato Qt. La GUI esegue esclusivamente
  `/usr/bin/synapse-settings` con prefisso argv `system`; niente ricerca su PATH.
  Il core inoltra a `/usr/lib/synapse-settings/system-controls`.
  `pair_bridge`/`pair_command` aggiungono il canale protetto per PIN/passkey,
  senza autorità D-Bus nel frontend. Al primo apply pairing rendono il processo
  host non dumpabile per il resto della sua vita: gate esplicito del profilo.
  `scan_command` gestisce invece solo il subprocess di ricerca e il descriptor
  JSON di cancellazione, senza cambiare dumpability o usare SBP1.
- `system/SystemSection.qml`: presentazione senza JSON, D-Bus, Process o autorità
  esterna. `Synapse.Settings.System 1.0` espone tre domini dello stesso componente.
- CMake copia in output, sotto nomi System, gli esatti AudioButton/Card/Slider
  già presenti. Non modifica o genericizza i sorgenti dei controlli Audio.

Sono necessari **core pubblico aggiornato + helper + modulo + patch host**.
Il normale install del progetto storico non installa automaticamente l'add-on:
la promozione nel packaging canonico rimane aperta. Build e test senza installare:

```sh
# Dal worktree synapse-settings-system-tabs; un SDK core rilasciato e staged
# serve solo al progetto padre, non al helper C11 indipendente.
make BUILD_DIR=.work/check CORE_ROOT=/absolute/released-sdk BUILD_GUI=0 test
make BUILD_DIR=.work/check system-core
make BUILD_DIR=.work/check test-system-gui

# Configurazione esplicita dell'add-on, anche senza Qt:
cmake -S system -B .work/headless -DSYSTEM_BUILD_GUI=OFF -DCMAKE_INSTALL_PREFIX=/usr
cmake --build .work/headless
ctest --test-dir .work/headless --output-on-failure
```

Tool di test: Python, PyGObject/Gio, jsonschema, dbus-run-session; per la GUI
Qt 6 Core/Gui/Qml/Quick/QuickControls2/Test e lrelease6. Python non è installato
come autorità runtime. Non usare i helper/plugin di test come artefatti prodotto.
Gli override di endpoint, sysfs ed eseguibili esistono solo in build di test;
il helper li dichiara con `(test-hooks)` in `--version`.

CMake impone `/usr`; per una staging privata si usa **DESTDIR**, mai un prefisso
alternativo che rompa la discovery. Non eseguire un install reale per provare.

## CLI e contratti

```text
synapse-settings system <bluetooth|display|power> inventory [--format text|json]
synapse-settings system <domain> plan <opaque-id> <value> [--format text|json]
synapse-settings system <domain> apply <opaque-id> <value> --confirm <token> [--format text|json]
synapse-settings system bluetooth pair-plan <opaque-id> [--format text|json]
synapse-settings system bluetooth pair-apply <opaque-id> --confirm <token> [--channel-fd 3] [--format text|json]
synapse-settings system bluetooth control-plan <opaque-id> <action> [--format text|json]
synapse-settings system bluetooth control-apply <opaque-id> <action> --confirm <token> [--format text|json]
synapse-settings system bluetooth forget-plan <opaque-id> [--format text|json]
synapse-settings system bluetooth forget-apply <opaque-id> --confirm <token> [--format text|json]
synapse-settings system bluetooth block-plan <opaque-id> <block|unblock> [--format text|json]
synapse-settings system bluetooth block-apply <opaque-id> <block|unblock> --confirm <token> [--format text|json]
synapse-settings system bluetooth scan-plan <opaque-id> [--format text|json]
synapse-settings system bluetooth scan-apply <opaque-id> --confirm <token> [--cancel-fd 3] [--format text|json]
synapse-settings system bluetooth rfkill-inventory [--format text|json]
synapse-settings system bluetooth rfkill-plan <opaque-id> [--format text|json]
synapse-settings system bluetooth rfkill-apply <opaque-id> --confirm <token> [--format text|json]
```

Display: valore percentuale 1–100. Bluetooth e power: valore fisso `1`, cioè
richiedere una scansione finita/selezionare il profilo identificato. `plan` non
muta; solo `apply` può richiedere un cambiamento. Nessun alias `--json` nel nuovo
comando. Output testuale deterministico en_US, indipendente dalla locale GUI.

Schemi in `system/`: `inventory.schema.json`, `transaction.schema.json` (plan e
apply), `pairing.schema.json`, `prompt.schema.json`, `control.schema.json`, `forget.schema.json`, `block.schema.json`,
`scan.schema.json`, `scan-cancel.schema.json`, `rfkill-inventory.schema.json`,
`rfkill.schema.json` e `manifest.schema.json`. Le nuove action sono `connect`, `disconnect`, `trust`,
`untrust`, `radio-on`, `radio-off`, non reinterpretazioni dell'apply scansione.
L'inventario v1 aggiunge il bool opzionale `pairable` (assente=false), `controls`
(assente=nessuna nuova capacità), `trusted` solo se noto e `radioState` opzionale.
Dev4 aggiunge `forgettable` opzionale (assente=false); le sei action control/v1
restano congelate, forget ha comandi e schemi propri. Dev5 aggiunge `blocked`
solo se noto e `blockControls` opzionale (vuoto di default, max una fra block e
unblock): stato ignoto non equivale a sbloccato. I nuovi schemi block/v1 non
modificano control/v1 o forget/v1. Dev6 aggiunge `scanAvailable` opzionale,
assente=false, e `discovering` globale, solo per adapter. Il frontend usa
scan-plan/scan-apply; vecchio transaction/v1 e CLI scan non cambiano.
Dev7 ha inventario/piano/esito rfkill separati, non ampliamenti del vecchio
inventory/v1: massimo32 voci Bluetooth su64 kernel, soft/hard booleani separati,
ragione hardware esplicita/unknown, nessuna corrispondenza BlueZ indovinata.
Permessi mancanti e hard=true impediscono lo sblocco. Readback via nuovo snapshot
e identità verificata; errori anche dopo effetti restano incerti. CLI senza D-Bus.
L'assenza del PowerState sperimentale BlueZ non significa rfkill sbloccato.
Il pairing ha schemi propri e non cambia la semantica del vecchio `apply` scan.
PIN/passkey viaggiano soltanto sul descriptor SBP1 o sul TTY, mai in JSON/argv.
 Il manifest è un profilo congelato specifico,
non un'API universale per plugin. `validate-manifest.py` rifiuta schema/major,
percorsi, campi extra, tipi, duplicati o symlink non previsti. I decoder runtime
rifiutano schemi maggiori ignoti, tipi errati e stati incoerenti.

`sections/v3` sostituisce il registro v2 perché quest'ultimo fissava esattamente
quattro ID. Lo schema v2 resta conservato, invariato. I quattro ID originari,
l'ordine relativo e i contratti Audio restano invariati. `available` nel registro
è una dichiarazione dell'implementazione: **non prova installazione del modulo,
provider, permessi o successo**. Il pannello verifica separatamente la superficie
e la disponibilità del dominio.

## Sicurezza, limiti e significato del risultato

- Indirizzo del system bus fisso; verifica `NameHasOwner`/owner univoco; chiamate
  senza D-Bus autostart e senza autorizzazione interattiva. Nessun toggle automatico
  della radio o trust automatico; nessuna configurazione monitor o daemon policy.
  Radio e trust sono disponibili solo come nuove azioni esplicitamente pianificate.
  Solo `pair-apply` può registrare l'agente temporaneo dopo conferma fresca;
  niente RequestDefaultAgent o CancelPairing globale. Vedere il contratto dedicato.
- Massimo 48 righe Bluetooth, otto backlight e tre profili standard. Inventari
  incompleti/malformati/eccessivi diventano indisponibili, non liste parziali
  arbitrariamente azionabili. Etichette fino a 255 byte UTF-8, plain text;
  MAC riconoscibili, controlli e override bidi vengono esclusi/sanitizzati.
- Il canale Qt riceve al massimo 128 KiB: UTF-8, JSON completo, chiavi decodificate
  uniche, profondità 16, 32 chiavi per oggetto e 2048 stringhe. NUL e surrogati
  isolati sono respinti anche nei campi sconosciuti. D-Bus usa sd-bus e i suoi
  limiti di trasporto, con ulteriori limiti semantici su oggetti/proprietà.
- Inventario/plan/vecchio apply: RPC fino a un secondo, budget monotonic undici
  secondi, alarm dodici, subprocess quattordici. Pairing: operazione fino a 120
  secondi, prompt 30, budget complessivo 130/alarm 132/subprocess 135; RPC fino a
  un secondo. Nuovi control-apply/forget-apply/block-apply Bluetooth: singola chiamata fino a 10s,
  budget 25s/alarm 27s/subprocess 28s. Non esistono retry automatici
  delle mutazioni. Scan/v1 attende fino a cinque secondi dopo Start; verifiche e
  rilascio richiedono altro tempo. RPC<=1s, budget25s/alarm27s/Qt28s, cancellazione
  scoped via descriptor o SIGINT/SIGTERM per la CLI. Chiudere la connessione
  richiede cleanup del singolo client, non certifica rilascio già completato o
  spegnimento della radio.
- Identità opache e token SHA-256 legano il piano a UID, bus, owner, inventario,
  dispositivo/stato e valore; per display anche identità della sessione e dati
  del backlight. Nuove verifiche precedono la scrittura; un readback segue.
  Il token **non è una credenziale, un nonce monouso generale o un CAS atomico**:
  backend senza compare-and-set mantengono una finestra check/write.
- Luminosità: la percentuale viene quantizzata sul massimo reale e verificata
  come livello del driver. Profilo: viene verificata la selezione dichiarata dal
  provider, non il consumo, la frequenza CPU o l'effetto fisico del profilo.
  `applied` non è una certificazione dell'hardware o un risparmio misurato.
- Errori dopo un tentativo, timeout e readback incoerenti producono incertezza.
  L'adapter la conserva anche dopo refresh/navigazione, senza replay o auto-retry.
  Un errore/conflict non viene immediatamente nascosto da un refresh automatico.

## Lifecycle e localizzazione

Caricamento lazy per dominio. Una superficie inattiva, invisibile, disabilitata,
senza dimensioni o con API/catalogo incompatibile non avvia operazioni. Le bozze
rimangono in memoria passando ad altri tab; il modello non viene ricreato a ogni
movimento dello slider o cambio dei token grafici. Piano pendente e busy negano
`requestHide()`. La conferma richiede un nuovo press armato; nascondere/disattivare
cancella tale autorizzazione, non converte la bozza in un'operazione.
Per il pairing già avviato la disattivazione richiede anche cancellazione,
azzera input/undo/codice e attende la chiusura bounded senza replay. L'incertezza
rimane anche su refresh read-only; non viene trasformata in successo o retry.
Il pairing è inibito quando il backend è busy/pending/uncertain; la notifica
`inhibitionChanged` è separata dall'attività per evitare cicli nei binding lazy.
Durante pairing il backend non ammette nuove operazioni. Il modulo dev11 va
qualificato come insieme QML/Qt/core, senza mescolare file con versioni precedenti.

La superficie non concede unload; l'host conserva i loader già attivati.
Il veto storico `!audioActivated` resta parte della barriera esterna, compreso
il primo caricamento Audio fallito. Nessun aggiramento di watchFiles/CanUnload,
nessuna risoluzione implicita dell'incertezza mediante reload. Un nuovo normale
processo richiede inventario fresco: non esiste journal di replay.

64 cataloghi pinned, rigenerabili offline: en_US e it_IT completi per questi
nuovi messaggi; **62 unfinished con fallback en_US**, non 64 traduzioni complete.
ID `synapse.settings.system.*`, fallback locale regionale/base e mirroring RTL
nel contenuto nuovo. I cataloghi sono risorse del modulo, senza installare un
traduttore globale che alteri Audio. I titoli host hanno fallback anche se il
modulo manca.

## Prove e gate aperti

Test C su bus fresco privato (GCC, Clang, ASan/UBSan), JSON schema, 64 locale
CLI, owner perso, lease di scansione interrotta, identity/session drift,
quantizzazione, hold, errori e readback. Test Qt verificano JSON, press/conferma,
bozze, hide/unload, timeout e incertezza; esecuzioni en_US/it_IT/ar. Test dell'host
coprono sette tab, modulo assente/incompatibile e modulo nativo con core sintetico.
Le regressioni C Audio/GoXLR/broker e il vecchio host Audio restano separate.

Il pairing include ora il percorso **QML → Qt → wrapper descriptor solo test →
CLI pubblico C → helper C → BlueZ sintetico**, 10 scenari per en_US/it_IT/ar.
Questo non qualifica BlueZ/hardware reale: coda default e cleanup sono modellati.
PIN/codici sintetici non compaiono nei log; campo, undo e redo vengono verificati.
LSan rimane valido per le precedenti operazioni non segrete; il nuovo pairing è
provato con ASan/UBSan e `detect_leaks=0`, senza indebolire PR_SET_DUMPABLE=0 per
consentire il tracing LSan. Nessuna qualifica leak completa del nuovo flusso.
I controlli dev3 hanno altri 27 scenari QML→Qt→CLI pubblico C→helper C→BlueZ
sintetico (nove per en_US/it_IT/ar), incluso timeout e cancellazione del piano.
I 14 test C dei controlli includono sei azioni, drift/owner/removal, readback,
rfkill opzionale e separazione degli adattatori; ASan/UBSan e LSan sono abilitati
per questi flussi non segreti. Le prove native sincronizzano i click con un frame
polished e verificano il segnale del bottone effettivamente cliccato, senza
catturare framebuffer contenenti codici.
Dev4 aggiunge 13 test C di rimozione (anche timeout, riapparizione, riuso path,
owner/controller persi e assenza non durevole) e 18 scenari QML→BlueZ sintetico:
apply connesso/disconnesso, annulla piano, readback incerto, timeout e riapparizione
per en_US/it_IT/ar. In totale 75 scenari nativi sintetici, 225 risultati Qt
includendo lifecycle; 38 risultati bridge per locale e 10 gate sorgente.
LSan dev4 sui 51 test C non segreti; protezione dump del pairing invariata.
Dev5 aggiunge 14 test C e 30 scenari GUI→BlueZ sintetico per block/unblock,
anche offline/rfkill e con errore dopo effetti. Totale dev5: 105 scenari
nativi sintetici/315 risultati Qt includendo lifecycle, 55 risultati bridge per
locale, 11 gate sorgente, LSan sui 65 test C non segreti. I test del pairing,
della rimozione e dei sei controlli precedenti sono ripetuti.
Dev6 aggiunge 14 test C e 15 scenari GUI→core pubblico→BlueZ sintetico con un
secondo client indipendente mantenuto attivo: completamento, annulla piano,
interrompi ricerca, errore Stop e timeout Start. Totale dev6: 120 scenari,
360 risultati Qt includendo lifecycle, 67 bridge per locale, 12 gate sorgente;
LSan sui 79 test C non segreti. Schema/tipi/descriptor/owner/identità/consenso e
SIGINT/SIGTERM sono verificati senza hardware.
Dev7 aggiunge16 test C rfkill e30 scenari GUI→CLI pubblico→helper C→ABI rfkill
sintetica, sempre con BlueZ assente: apply, annulla piano, hard signal/not-owner,
v1 senza ragione, permessi mancanti, accesso negato, errore dopo effetti, timeout
e riapparizione. Totale150 scenari/450 risultati Qt includendo lifecycle;
86 risultati bridge per locale,13 gate sorgente, CTest GUI15/15 e headless8/8.
LSan sui95 test C non segreti; pairing completo/Qt/driver restano non qualificati.
La prima build Clang rfkill ha rifiutato un macro json-c con estensione GNU:
corretto con l'iteratore C portabile, senza disabilitare warning; RED conservato.

**I popup/seat nativi sono stub nei test host.** Offscreen/software non qualifica
Quickshell fisico, BlueZ reale, hardware, PAM/lock, consumi, target o packaging.
Il cleanup BlueZ in caso di morte del client è simulato, non osservato su hardware.

Sul linker della workstation è stata osservata una nota `ISA needed` fino a
**x86-64-v4 nel helper locale**, nonostante `-march=x86-64`; il modulo riporta ISA
used baseline. Gli artefatti locali **non sono candidati installabili sul target
.163**. Non basta rietichettare la nota: servono build baseline/nativa e qualifica
QEMU della coppia esatta e della sua closure, oltre alle prove hardware.

Prima della promozione: inventario senza attivazioni degli owner/provider e
hardware target; nessuna concorrenza PPD/TLP/tuned o agenti Bluetooth; completare
le funzioni dichiarate mancanti; build/ABI/ISA, packaging canonico e dipendenze,
coorte Audio/GoXLR/logout, autorizzazione di installazione e di attivazione distinta.
Dev9 aggiunge14 test C e24 scenari GUI→CLI pubblico→helper C→PPD sintetico,
con supporto mancante, hold, enable/disable, annulla, errori con effetto e concorrenza.
Totale198 scenari/594 risultati Qt con lifecycle,141 bridge per locale e15 gate
sorgente. LSan sui123 test C non segreti; le limitazioni pairing restano invariate.
Dev10 aggiunge19 test C batterie e30 scenari UPower sintetici: totale228/684
risultati Qt con lifecycle,168 bridge per locale,16 gate sorgente,142 test C non
segreti con LSan. GUI21/21, GCC11/11, Clang11/11.
Dev11 affina esclusivamente la presentazione della protezione ricarica: supporto
non dichiarato o falso non mostra limiti configurati, mentre zero con supporto
vero rimane visibile. Motori C e adapter invariati, nessuna nuova capacità mutante.
Totale243 scenari/729 risultati Qt,45 scenari batterie,20 test C batterie,
17 gate sorgente e143 test C non segreti con LSan. GUI21/21, GCC11/11, Clang11/11;
168 risultati bridge per locale. Nessun nuovo accesso remoto o provider reale.
Prove correnti dev11: `.work/battery-presentation/qualification/`.
Dev10 è conservata in `.work/battery-inventory/qualification/`.
La coorte dev9 è conservata in `.work/power-provider/qualification/`.
`.work/display-outputs/qualification/` (dev8), `.work/bluetooth-rfkill/qualification/` (dev7), `.work/bluetooth-scan/qualification/` (dev6), `.work/bluetooth-block/qualification/` (dev5), `.work/bluetooth-forget/qualification/` (dev4), `.work/bluetooth-controls/qualification/` (dev3), `.work/bluetooth-pairing/` (dev2)
e `.work/system-final/` (dev1) restano storiche:
non descrivono automaticamente i nuovi sorgenti. La staging privata dev1 è
preservata, non aggiornata; nessuna nuova staging/installazione/attivazione.
La base WIP isolata è registrata in `.audits/system-settings-tabs-20260909T224903Z/` del workspace.
