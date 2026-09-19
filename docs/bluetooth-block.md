<!-- SPDX-License-Identifier: MIT -->
# Blocco dispositivo Bluetooth dev5 — candidato sorgente

Nel tab Bluetooth esistente, separato da radio/rfkill, trust e rimozione. Nessuna
installazione, attivazione o mutazione live; nessun contatto `.163`.

```
synapse-settings system bluetooth block-plan ID ACTION [--format text|json]
synapse-settings system bluetooth block-apply ID ACTION --confirm TOKEN [--format text|json]
```

ACTION è esattamente `block` oppure `unblock`. Il core C11 emette un piano non
mutante, ricontrolla due inventari e il token, poi invia una sola
`Properties.Set(org.bluez.Device1, Blocked, boolean)` sul device selezionato.
Nessun setter Trusted/Powered, Pair, Disconnect, RemoveDevice, agente aggiuntivo,
accesso alle chiavi o comando shell. I contratti control/v1 e forget/v1 restano
congelati; non viene reinterpretato l'apply scansione.

## Effetti, successo e limiti

- **Blocca dispositivo**: BlueZ richiede il rifiuto delle connessioni entranti,
  disconnette i bearer e rimuove driver/profili del dispositivo. Può interrompere
  input/audio e attività di altre applicazioni. Questi effetti possono cominciare
  **anche prima di un errore del setter**. Non è rimozione dell'associazione né
  cancellazione delle chiavi: il blocco può rendere non temporanea una voce in
  cache e provocare salvataggi del provider.
- **Sblocca dispositivo**: rimuove la richiesta di blocco locale. Nel pin BlueZ
  riattiva il probing dei profili; driver/policy possono reagire e riconnettersi.
  Non richiede né garantisce connessione, nuova associazione, trust o ripristino
  del precedente instradamento Audio. Non è sblocco rfkill.
- **Readback onesto**: applied significa reply valida e `Blocked` richiesto
  osservato nella stessa identità BlueZ. Non prova rifiuto effettivo nel kernel,
  disconnessione completata, funzionamento dei profili o persistenza su disco/
  reboot. Il pin accoda MGMT_OP_BLOCK_DEVICE/UNBLOCK_DEVICE senza callback di
  completamento; i due bearer possono avere esiti diversi e store_device_info
  è differito. `Blocked=true` con `Connected=true` non è una prova di isolamento.
- Non serve radio accesa o pairing preesistente: questo profilo agisce sul
  modello di policy Device1 anche a radio spenta/rfkill bloccato. Non accende né
  sblocca la radio. Servono owner/controller/indirizzo/tipo verificati, proprietà
  Blocked nota, target non ambiguo nel controller e stato diverso dal richiesto.
- Errore/timeout dopo il tentativo, proprietà mancante, perdita owner/controller,
  rimozione/riapparizione osservata o identità cambiata → uncertain, anche se
  Blocked poi coincide. Nessun retry, sblocco compensativo o riconnessione
  automatica; la richiesta BlueZ può proseguire dopo timeout/uscita.

Il token lega operazione/stato/UID/bus/owner/revisione/target. Non è un CAS né un
nonce monouso globale; i cambiamenti non osservabili e la finestra check/call
restano limiti. Watch owner e interfacce del target/controller, snapshot completo,
nessun fallback su altri device/controller (anche con lo stesso indirizzo).
RPC accessorie ≤1s, setter ≤10s, budget core 25s/alarm 27s/Qt 28s.

## Contratto e GUI

`block.schema.json`: `synapse.settings.bluetooth.block.plan/v1` e
`...block.result/v1`, campi id/action/kind/label/status/reason, requested/original/
observed (Blocked; observed booleano o null), connectedDevices noti iniziali 0–1,
attempted/applied; confirmation solo nel piano. Original non è significativo
quando observed è ignoto prima del tentativo. L'osservazione pre-tentativo è
quella iniziale, non una promessa che lo stato rimanga fermo.

L'inventario v1 aggiunge `blocked` soltanto quando noto e `blockControls`, lista
opzionale di zero o una action. Assenti → stato ignoto/nessuna nuova capacità,
non «sbloccato». Il decoder tipizzato controlla tipi, enum, stato e major; il
piano richiede un nuovo press. QML presenta stato, effetti e conferma, senza
trasporto o autorità. Il pairing di un device **noto bloccato** è ora disabilitato
anche nel core prima di RegisterAgent. Nessuna modifica all'agente o a SBP1.

Si riusano pending/busy/uncertainty, inibizione pairing e veto hide/unload; nessun
reset dell'incertezza tramite refresh/navigazione, nessun bypass Audio. Queste
azioni non aprono il canale credenziali e non cambiano il dumpability del processo
Qt (inclusa la protezione persistente eventualmente applicata dal pairing).
CLI en_US deterministica, GUI en_US/it_IT complete e altre 62 locale pinned con
fallback, non 64 traduzioni complete.

## Provenienza e gate

BlueZ 5.87, commit `65d11edee469c24dcc8d075b8be9c040cebaaf98`: Device API Blocked;
src/device.c set_blocked/device_block/device_unblock/store_device_info;
src/adapter.c btd_adapter_block_address/btd_adapter_unblock_address e callback
MGMT. Snapshot/hash privati, nessun codice BlueZ copiato nel runtime MIT.

Provider/kernel reali, ingress rejection, persistenza, owner/agenti, compatibilità
Audio del processo non dumpabile, ISA baseline/closure, popup/seat e packaging
rimangono gate separati. I binari workstation non sono promossi a build target.

## Prove isolate dev5 (storiche)

Dev6 aggiunge [Interrompi ricerca](bluetooth-scan.md) e ripete tutti i test del
blocco. Dev7 aggiunge [rfkill separato](bluetooth-rfkill.md), non Device1.Blocked.
Dev8 mantiene i motori Bluetooth invariati e aggiunge solo inventario Display.
Dev9 mantiene questi motori e aggiunge configurazione energetica del provider.
Qualifica corrente dev11: `.work/battery-presentation/qualification/receipt.json`.
I numeri e la ricevuta sotto descrivono dev5, non automaticamente i nuovi sorgenti.

- 14 test C con sottocasi per entrambe le azioni: token errato/stale/cross-family,
  doppio snapshot, segnali senza drift finale, stato/identità mancanti, owner e
  controller persi, riapparizione, adattatori diversi con stesso indirizzo,
  errore prima/dopo effetti, readback ancora connesso e timeout senza compensazione.
  Verificati anche pair-plan/pair-apply negati su device noto bloccato, CLI invalida
  e output deterministico sulle 64 locale pinned.
- 30 nuovi scenari QML→Qt→wrapper solo test→CLI pubblico C→helper C→BlueZ sintetico:
  block/unblock, connesso, offline/rfkill, annulla piano, incertezza, timeout e
  riapparizione, in en_US/it_IT/ar. Conferma con press fresco, una sola richiesta,
  nessun replay, stato/latch, veto hide/unload e dumpability invariati.
- Ripetuti 75 scenari precedenti (pairing, sei controlli, rimozione): totale 105
  scenari/315 risultati Qt includendo lifecycle. CTest GUI 11/11, Clang headless
  6/6, 11 gate sorgente, 55 risultati bridge per locale e 13 protocollo Qt.
  ASan/UBSan e LSan su 65 test C non segreti; pairing leak-check completo resta
  non qualificato, senza indebolire la protezione dump per facilitarlo.
- Audio/GoXLR/broker: 336 check privati, 354 osservazioni/110 transazioni; host,
  guard Audio e logout statico senza mutazioni. Sorgenti runtime Audio/OS e
  agente/SBP1 conservati. Lint QML e analisi GCC del core senza diagnostiche finali.

Ricevuta dev5, archivio sorgenti e manifest con hash:
`.work/bluetooth-block/qualification/receipt.json`. RED sul helper dev4 conservato;
il primo lint ha rilevato un separatore non valido nel nuovo metodo di
system.qmltypes, corretto senza ignorare warning. Le ricevute dev1–dev4 e la
staging privata dev1 sono preservate. Nessuna nuova staging, installazione,
attivazione, commit/merge/push o pubblicazione.
