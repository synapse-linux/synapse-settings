<!-- SPDX-License-Identifier: MIT -->
# Ricerca Bluetooth interrompibile — candidato sorgente dev6

Nel tab Bluetooth esistente, «Cerca per 5 secondi» propone una ricerca e richiede
un nuovo press di conferma; durante l'operazione «Interrompi ricerca» chiede al
core di rilasciare **solo la propria sessione**. Non è uno stop globale della
radio. Il guard hide/unload e l'inibizione del pairing restano fino all'esito;
interrompere non autorizza chiusura anticipata, retry o altre mutazioni.

## Autorità e semantica

BlueZ 5.87, pin `65d11edee469c24dcc8d075b8be9c040cebaaf98`, documentazione
Adapter1 e `src/adapter.c`: `start_discovery`, `get_discovery_client`,
`stop_discovery`, `discovery_stop`, `discovery_disconnect`, `discovery_remove` e
`update_discovery_filter`. Snapshot/hash privati in `.work/bluetooth-scan/`.
Nessun codice BlueZ è copiato nel runtime MIT.

StartDiscovery crea una sessione per sender e controller. StopDiscovery cerca
il **sender chiamante** nella lista del controller, a differenza di
Device1.CancelPairing. La disconnessione del sender attiva il cleanup BlueZ.
Discovery e filtri restano risorse condivise: aggiungere/rimuovere un client può
ricombinare filtri, riavviare scanning, variare discoverability o pulire device
temporanei secondo il provider. Nessuna promessa di parametri radio immutati per
altri client, silenzio RF, inventario completo o periferiche fisicamente trovate.
`Discovering` è globale: può restare true dopo il rilascio della nostra sessione;
false da solo non prova che StopDiscovery sia riuscito. Scanning passivo/kernel
può continuare. Nessuna prova di stato fisico o persistenza.

## CLI e contratti separati

```
synapse-settings system bluetooth scan-plan ID [--format text|json]
synapse-settings system bluetooth scan-apply ID --confirm TOKEN [--cancel-fd 3] [--format text|json]
```

`scan.schema.json`: `synapse.settings.bluetooth.scan.plan/v1` e `.result/v1`.
Campi esatti: schema, id, label, status, reason, durationMs (5000), attempted,
started, stopAttempted, sessionReleased, cancelRequested, discovering (bool|null);
confirmation soltanto nel piano. Le sei azioni control/v1, forget/v1, block/v1 e
il vecchio transaction/v1 rimangono invariati. Il vecchio `plan/apply ID 1` CLI
resta bounded e non riceve il nuovo descriptor; il frontend dev6 usa scan/v1.
Inventory/v1 aggiunge `scanAvailable` opzionale (assente=false, true solo adapter
Bluetooth acceso/stabile e identificato) e `discovering` opzionale solo adapter.

- planned/complete: exit0/reason none. Complete richiede reply Start e Stop valide,
  controller/owner ancora identici e snapshot finale valido.
- cancelled: exit0/reason cancelled; prima del dispatch non tenta nulla, dopo
  Start richiede comunque Stop accettato e verifica identità. Non significa che
  la radio abbia smesso di cercare o che nessun dispositivo sia stato scoperto.
- unavailable (exit3) e conflict (exit4): nessun Start tentato.
- uncertain (exit1): Start tentato ma completamento/rilascio non verificati;
  anche una reply d'errore con Discovering=false resta incerta. Nessun retry,
  Stop su altra connessione/controller o compensazione.

Token specifico della famiglia, UID/bus/owner/identità/revisione/durata; doppio
snapshot e watch filtrati su owner/rimozione/aggiunta controller. Radio già
accesa/stabile, controller univoco; nessun Powered, rfkill, filtro, Pair, agente,
trust, blocco, rimozione o routing Audio richiesto. Una StartDiscovery; una sola
StopDiscovery dopo Start riconosciuto e identità nuovamente verificata. Se queste
prove mancano, si chiude soltanto la propria connessione prima del risultato;
la chiusura non è una ricevuta di cleanup completato nel provider. Nessun CAS,
nonce globale monouso o esclusività causale; resta una finestra check/call.

Attesa <=5s dopo la reply di Start, interrotta dal consenso di stop. Verifiche e
rilascio richiedono tempo aggiuntivo: 5s non è un limite fisico dell'attività RF.
RPC e match
<=1s; budget core25s/alarm27s/Qt28s. Errori o timeout dopo dispatch restano incerti;
le operazioni del provider possono continuare dopo uscita del core. La UI non
mostra «radio ferma», né usa Discovering=false come prova di rilascio.

## Cancellazione senza credenziali

`--cancel-fd 3` accetta soltanto un socket AF_UNIX/SOCK_SEQPACKET anonimo,
nonblocking, entrambi gli endpoint anonimi, peer dello stesso UID e PID del padre immediato. Un unico datagramma
JSON canonico (senza newline), descritto da `scan-cancel.schema.json`:

```
{"schema":"synapse.settings.bluetooth.scan.cancel/v1"}
```

Contratto ristretto, senza argomenti, massimo64 byte. Una lettura di zero byte
(chiusura o record vuoto) significa interrompere la propria attesa/sessione;
un record non vuoto diverso/troncato/oversized è errore, non successo.
Prequeued cancel evita Start. Nessun fallback stdin, file, socket nominato o
SBP1; nessun segreto o cambio dumpability del frontend. Il Qt runner possiede
solo il proprio subprocess group, con argv fissi, descriptor chiusi, PDEATHSIG,
stdout<=4096 e stderr/stdin nulli. In assenza del descriptor la CLI riconosce
SIGINT/SIGTERM durante scan-apply; i signal handler pongono solo un flag.

Lo stop è idempotente nella UI: un click, niente replay, busy fino alla risposta.
Un click troppo tardo può ricevere complete, senza inventare un cancelled.
Refresh e navigazione non cancellano l'incertezza. L'eventuale protezione dump
persistente introdotta dal pairing non viene rimossa.

## Gate

Solo sorgenti e fixture private; non BlueZ/kernel reali, hardware, popup/seat
Quickshell, baseline ISA, packaging, installazione o attivazione. Audio/GoXLR,
protocollo segreti e host runtime preservati. Le ricevute dev1–dev5 e la staging
dev1 restano storiche, non attestano automaticamente questa nuova coorte.

## Prove isolate dev6

- 14 test C con sottocasi: stop per sender/adapter, altro client conservato,
  prequeued/duplicato/record vuoto/cancel durante Start/EOF/SIGINT/SIGTERM,
  errori prima e dopo rilascio, timeout Start/Stop, owner/controller persi o
  riaggiunti, sender estranei, doppio snapshot/stale/cross-family, fd invalido,
  file/socket nominato/stream/blocking/wrong-parent, CLI e 64 locale.
- 15 scenari GUI→Qt→CLI pubblico C→helper C→BlueZ sintetico, con una seconda
  connessione indipendente attiva: completa, annulla piano, interrompi,
  errore Stop e timeout Start ×en_US/it_IT/ar. Frame/click sincronizzati, una
  Start e una Stop sullo stesso sender (zero dopo annulla piano), nessun replay,
  veto hide/unload, inibizione pairing e dumpability invariata. Screenshot senza
  segreti; lo sfondo della finestra di test è stato allineato ai token del root.
- Ripetuti 105 scenari precedenti: totale120/360 risultati Qt includendo
  lifecycle. GUI CTest13/13; GCC/Clang headless7/7; 12 gate sorgente; 67 risultati
  bridge per locale e13 protocollo Qt. ASan/UBSan PASS, LSan sui79 test C non
  segreti; leak-check completo pairing/Qt/driver e compatibilità host non
  dumpabile rimangono non qualificati.
- Audio/GoXLR/broker:336 check privati,354 osservazioni/110 transazioni. Host
  assente/incompatibile/nativo e guard Audio/logout statici senza mutazioni.
  Il runner host è aggiornato alla traccia **esatta** scan-plan non mutante;
  il precedente controllo che accettava solo plan è conservato come RED.
  Nessun cambiamento runtime Audio, OS, pairing/SBP1 o schema preesistente
  di controllo/rimozione/blocco/transazione.

Ricevuta dev6 e hash storici: `.work/bluetooth-scan/qualification/receipt.json`.
Dev7 conserva la ricerca e aggiunge [rfkill separato](bluetooth-rfkill.md);
dev8 conserva gli stessi motori e aggiunge inventario Display in sola lettura.
Dev9 conserva i motori e integra l’adattamento energetico del provider esistente.
Qualifica corrente dev11: `.work/battery-presentation/qualification/receipt.json`.
RED sul helper dev5, errori/intermedi e ricevute precedenti preservati. Non sono
state create nuove staging, installazioni, attivazioni, commit o pubblicazioni.
