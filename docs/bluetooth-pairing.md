<!-- SPDX-License-Identifier: MIT -->
# Pairing Bluetooth — contratto del candidato sorgente

Estensione del tab Bluetooth, non dell'Audio. Nessuna installazione o attivazione
live autorizzata, nessuna qualifica hardware. Questo contratto riguarda il
pairing introdotto in dev2; i nuovi controlli separati connect/trust/radio dev3
sono descritti in [bluetooth-controls.md](bluetooth-controls.md). Dev4 aggiunge
[forget](bluetooth-forget.md) come operazione distruttiva separata, mai come
cleanup automatico del pairing. Le ricevute precedenti restano conservate.

In dev3 `BluetoothPairing.inhibited` impedisce nuovi piani/conferme/risposte e
rifiuta frame quando il backend System è busy/pending/uncertain. Un'inibizione
sopraggiunta disarma e cancella il proprio flusso. La notifica è distinta
(`inhibitionChanged`) dall'attività: evita il binding loop della prima bozza
bidirezionale, senza rilassare i veto hide/unload o la protezione dei segreti.
Le regressioni dev3 ripetono i 30 scenari end-to-end di seguito e aggiungono
una prova del gate tipizzato. I click di fixture attendono un frame polished e
verificano `clicked` sul bottone previsto, senza catturare il framebuffer segreto.
Evidenze correnti dev11: `.work/battery-presentation/qualification/`; ripete gli stessi
30 scenari pairing, senza modificare agente, protocollo SBP1 o protezione dump.
Dal dev5 l'inventario/core nega pair-plan/pair-apply per device noto bloccato, prima
di RegisterAgent; la UI consuma questa eligibility. Il nuovo [block/unblock](bluetooth-block.md)
è una transazione separata, non cleanup automatico del pairing.
Dev6 aggiunge la [ricerca interrompibile](bluetooth-scan.md), senza usare il
canale segreti o cambiare dumpability. Dev7 aggiunge [rfkill separato](bluetooth-rfkill.md),
ancora senza SBP1 o cambi dumpability. Le prove dev6 in
`.work/bluetooth-scan/qualification/` e dev5 in
`.work/bluetooth-block/qualification/`, dev4 in `.work/bluetooth-forget/qualification/` e dev3 in
`.work/bluetooth-controls/qualification/` restano storiche.

## Autorità e ownership

Il core C11 usa BlueZ `Device1.Pair` sul dispositivo opaco selezionato, dopo
`pair-plan` e `pair-apply --confirm`. Pair include connessione per autenticazione
e service discovery: non si promette assenza di connessione radio. Non vengono
chiamati Connect, setter Trusted, codec, profili Audio o AuthorizeService.
BlueZ può connettere/sondare servizi e le policy esistenti possono reagire alla
comparsa di un dispositivo Audio: non si promette assenza di effetti indiretti.

L'agente `KeyboardDisplay` dura una sola operazione (massimo 120 secondi), sulla
stessa connessione D-Bus di Pair. Nessun daemon first-party aggiuntivo. Non chiama
RequestDefaultAgent. **Questo non rende RegisterAgent privato**: BlueZ 5.87
inserisce ogni agente nella coda default, scegliendo il primo se la coda è vuota;
può diventare fallback quando un altro agente scompare. Prima del live occorre
qualificare questo comportamento e l'owner sul target, non avviare/disabilitare
altri agenti come scorciatoia. Il candidato rifiuta tutti i dispositivi estranei,
RequestAuthorization (incoming/cable pairing) e AuthorizeService, anche per il
dispositivo selezionato. Non gestisce associazioni in ingresso.

Riferimento: BlueZ 5.87, commit `65d11edee469c24dcc8d075b8be9c040cebaaf98`,
Agent/AgentManager/Device API, `src/agent.c::agent_get/agent_create` e
`src/device.c::pair_device/cancel_pairing/create_bond_req_exit`. Snapshot
consultati e SHA in `.work/bluetooth-pairing/upstream/`, nessun sorgente BlueZ
copiato nel runtime first-party. BlueZ conserva la propria licenza.

## CLI e JSON non segreto

```
synapse-settings system bluetooth pair-plan ID [--format text|json]
synapse-settings system bluetooth pair-apply ID --confirm TOKEN [--channel-fd 3] [--format text|json]
```

Plan non registra agenti e non cambia dispositivi. Il token lega revisione,
identità, owner e operazione; non è una credenziale o un CAS/nonce monouso globale.
Apply ricontrolla il token, registra il solo agente dell'operazione, ricontrolla
l'identità e invia Pair una volta. Sender univoco BlueZ, path e adapter devono
restare identici. Rimozione/hotplug o perdita owner invalidano l'operazione.
Successo richiede reply Pair e readback Paired del dispositivo identico: non
certifica Bonded persistente, reboot/resume, connessione servizi o radio fisica. Nessun
trust, retry o compensazione RemoveDevice automatica; incertezza resta latched
nella presentazione. Le altre sezioni mantengono il proprio contratto.

**Cancellazione:** `Device1.CancelPairing` in questo pin BlueZ non verifica il
caller e può agire su bonding altrui (anche rimuoverlo se non trova una richiesta
attiva). Il candidato non lo chiama. Rifiuta il proprio prompt pendente, rimuove
il proprio agente e chiude la propria connessione: BlueZ ha un disconnect watch
legato al sender della richiesta Pair, rimosso quando quel bonding termina.
La chiusura può disconnettere il dispositivo oggetto di autenticazione. Nessun
rollback delle chiavi o rimozione automatica; il risultato annullato resta
incerto e non è una promessa di pairing fisico annullato. Un cancel già ricevuto
prima del dispatch impedisce Pair; rimane la normale finestra asincrona fra
ultimo controllo e invio. Anche cancellare un plan in-flight impedisce che una
risposta tardiva ricrei la conferma nella GUI.

Schemi `synapse.settings.bluetooth.pair.plan/v1` e
`synapse.settings.bluetooth.pair.result/v1`: ID opaco, label bounded, stato,
reason, attempted e pairedObserved; il piano aggiunge confirmation. Nessun PIN,
passkey, indirizzo o path D-Bus in JSON, stdout/stderr, argv o ambiente.

## Eccezione segreti: descriptor protetto SBP1

Questo è il contratto specifico del descriptor segreto richiesto dalla policy,
non un'eccezione generale al confine JSON. I prompt non segreti sono JSON
versionato. PIN/passkey sono byte su descriptor protetto **mai campi JSON**.
La GUI crea un socketpair AF_UNIX/SOCK_SEQPACKET anonimo, CLOEXEC; soltanto il
lato figlio diventa fd 3 durante spawn. Il core verifica tipo, socket anonimo e
SO_PEERCRED del genitore/same UID. Nessun socket di ascolto, file credenziali,
path selezionabile o endpoint condiviso. Senza fd 3, il core può usare il TTY
controllante in foreground: input segreto con echo disabilitato, ripristinato a
fine operazione e su SIGINT/SIGTERM/SIGALRM gestiti; SIGKILL/crash non permettono
il ripristino del terminale. Mai fallback a stdin/log in assenza di terminale.

Pacchetto massimo 1024 byte, header di 12 byte: `SBP1`, opcode (u8), riservato
zero (u8), sequenza (u32 big-endian), lunghezza payload (u16 big-endian).
Un pacchetto troncato, fuori ordine, duplicato o inatteso annulla l'operazione.

- core→UI opcode 1: JSON `synapse.settings.bluetooth.prompt/v1`, campi `kind`
  (`none|pin|passkey|confirmation|display-pin|display-passkey`) e `entered` 0–6.
- core→UI opcode 2: byte ASCII del PIN/passkey da mostrare, stessa sequenza del
  prompt display/confirmation; massimo 16 byte, passkey sempre sei cifre.
- UI→core opcode 16: risposta, byte PIN ASCII stampabili 1–16 o passkey 1–6 cifre;
  payload vuoto per conferma numerica. Vale solo per il prompt attuale.
- UI→core opcode 17: rifiuto del prompt attuale, payload vuoto.
- UI→core opcode 18: annulla l'operazione, sequenza zero, payload vuoto.

Massimo 32 prompt/cambiamenti e 120 secondi per operazione; timeout prompt 30
secondi. Pacchetti/risposte non vengono registrati. Nessun auto-accept o replay.
Il core marca sensibili i messaggi D-Bus contenenti credenziali, disabilita core
dump e ripulisce i buffer propri. Anche il frontend disabilita dump e ptrace
ordinario con RLIMIT_CORE=0 e PR_SET_DUMPABLE=0 **al primo apply esplicito**, non
all'apertura del tab. Questa protezione resta per tutta la vita del processo
host (quindi anche Quickshell); non viene riabilitata al termine del pairing.
Se non è possibile applicarla, l'operazione non parte. È parte del profilo da
qualificare prima dell'attivazione, non un flag per aggirare lifecycle Audio.
La compatibilità di questo stato non dumpabile con l'intero host e i percorsi
Audio/GoXLR/diagnostici che leggono `/proc` resta da qualificare: le regressioni
C isolate non la certificano.
Il frontend cancella campo/undo, codice e latch
su prompt nuovo, terminale, disattivazione e distruzione. Per TextField viene
assegnato `text = ""`: `clear()` era un edit annullabile in Qt 6.11.2, trovato
con test RED e corretto verificando testo vuoto, canUndo/canRedo falsi e undo
senza ripristino. Le prove del vecchio greeter non sostituiscono questo test. Non si afferma wiping
perfetto di Qt, driver, kernel, BlueZ o memoria fisica; logging BlueZ esterno e
accessibilità/debugger restano parte della qualifica del target.

## Gate richiesti

Bus sintetico fresco con coda default modellata e un'entry preesistente: PIN, passkey, confronto
numerico, display con progressione, rifiuto, timeout, Cancel/Release, owner perso,
dispositivo rimosso, foreign sender/path, dati invalidi, peer morto, readback
incoerente, nessuna promozione predefinita/trust/servizi. Verificare assenza di
segreti in stdout/stderr/argv/ambiente/JSON e catena Qt→vero core su bus privato.
QML: azioni legate a press e sequenza, cancellazione campo/undo, nessun accesso
transport; pending/busy vietano hide/unload. Driver/hardware, agent ownership,
ABI/ISA baseline, packaging e attivazione restano gate distinti. Non rietichettare
la nota ISA v4 del linker locale per dichiarare portabilità a `.163`.

## Prove eseguite sul candidato dev2

- 16 test C pairing (con sottocasi), più i 24 preesistenti System: GCC e Clang;
  ASan/UBSan senza disabilitare la protezione dump. Pairing con detect_leaks=0;
  LSan separato sulle 24 operazioni non segrete. Analisi GCC del nuovo core agente
  senza diagnostiche. Non dichiarato leak-check completo di pairing/Qt/driver.
- 12 risultati Qt per il decoder SBP1 e 14 per le regressioni del bridge System;
  regressioni bridge en_US/it_IT/ar, lint dei QML costruiti senza warning.
- 30 scenari QML→Qt→wrapper descriptor solo test→**CLI pubblico C→helper C→BlueZ
  sintetico** (10 per en_US/it_IT/ar), 90 risultati Qt inclusi init/cleanup.
  PIN/passkey, confronto, display/progresso, annulla plan in-flight, annulla piano,
  annulla pairing, disattivazione/nuovo press, timeout, refresh senza replay e
  input/undo/redo; protezione dump verificata nel processo Qt privato.
- CLI pairing attraverso il dispatcher pubblico verificato anche separatamente;
  piano locale-neutral nelle 64 locale. PTY privato: input senza echo, stdout
  JSON privo di PIN, ripristino termios su fine normale e SIGTERM.
- Regressioni Audio/GoXLR/broker e host esistente; codice/controlli Audio e guard
  storici non riscritti. Popup/seat Quickshell rimangono stub, non live.

Evidenze sotto `.work/bluetooth-pairing/`; ricevuta aggregata e manifest in
`.work/bluetooth-pairing/qualification/`. La staging precedente dev1 è conservata,
non aggiornata né promossa. Le copie runtime di test non sono installabili.

### Riproduzione end-to-end senza installazione

Dal worktree Settings, con SDK rilasciato già estratto/verificato in `$SDK`:

```sh
cmake -S system -B .work/pair-core -DSYSTEM_BUILD_GUI=OFF
cmake --build .work/pair-core
ctest --test-dir .work/pair-core --output-on-failure
make BUILD_DIR=.work/pair-public CORE_ROOT="$SDK" BUILD_GUI=0 \
  CPPFLAGS="-DSYNAPSE_SYSTEM_DISPATCH_TEST_HELPER='\"$PWD/.work/pair-core/system-controls-test\"'" \
  .work/pair-public/synapse-settings-test
cmake -S system -B .work/pair-gui \
  -DSYSTEM_PAIR_PUBLIC_CORE="$PWD/.work/pair-public/synapse-settings-test" \
  -DSYSTEM_PAIR_LIBDIR="$SDK/usr/lib"
cmake --build .work/pair-gui
ctest --test-dir .work/pair-gui --output-on-failure
```

Senza entrambi i parametri SYSTEM_PAIR il test end-to-end non viene registrato;
i test core/decoder/bridge restano disponibili. Il runner crea bus e directory
privati, usa import Qt senza Quickshell/servizi e driver Python esclusivamente di
test; non lancia BlueZ, agenti, servizi o sessioni reali. Il bus GUI è impostato a
un path inesistente: soltanto il wrapper di test conosce il bus sintetico.
