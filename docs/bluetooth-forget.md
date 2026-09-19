<!-- SPDX-License-Identifier: MIT -->
# Rimozione Bluetooth dev4 — candidato sorgente

Nello stesso tab Bluetooth, separata da disconnessione e revoca della fiducia.
Nessuna installazione, attivazione, contatto `.163` o mutazione live.

```
synapse-settings system bluetooth forget-plan ID [--format text|json]
synapse-settings system bluetooth forget-apply ID --confirm TOKEN [--format text|json]
```

## Consenso ed effetti

Il piano è in sola lettura. Solo apply ricontrollato chiama **una volta**
`Adapter1.RemoveDevice(target)` sull'adattatore che possiede quel dispositivo.
Non invia prima Disconnect, CancelPairing, Untrust o cambi radio, non registra
agenti, non accede a file/chiavi Bluetooth e non riprova automaticamente.

La richiesta può rimuovere associazione locale e cache, interrompere tutte le
connessioni, input/audio, ricerca servizi e pairing di altre applicazioni sul
**dispositivo selezionato**. Per tornare a usarlo può servire una nuova
associazione. Non è un blocco: BlueZ può rimuovere anche Blocked; non si promette
che il dispositivo resti escluso, non venga riscoperto o non si riconnetta.
Non elimina le informazioni conservate dal dispositivo remoto e non offre undo,
backup delle chiavi, rollback, nuova associazione o ripristino automatici.

Il profilo studiato BlueZ 5.87 richiede **radio già accesa**, anche se la periferica
non è connessa. Settings non accende la radio per rimuoverla. Identità complete,
univoche nel controller, inventario bounded, owner e adattatore verificati sono
prerequisiti; anche un dispositivo solo in cache può essere rimosso.

## Risultato e limiti

Un risultato applied richiede reply valida dal medesimo owner e inventario fresco
completo con lo stesso controller ancora acceso e assenza del target. Perdita
owner/controller, riapparizione segnalata del target, riuso del suo path o stesso
indirizzo su un nuovo path nello stesso controller non sono successo.
La rimozione dell'interfaccia Device1 è attesa **solo dopo il dispatch**; se
osservata dal monitor prima è conflitto. La sparizione di Battery1 da sola non prova né impedisce la rimozione.
Una seconda periferica o un altro controller non vengono selezionati in fallback.

**Assenza Device1 non certifica eliminazione durevole di ogni chiave/cache** nel
kernel o su disco, secure erase o reboot. Nel pin BlueZ il percorso connesso può
rispondere prima del cleanup; gli errori di storage/unpair non sono una ricevuta
transazionale esposta da RemoveDevice. Reply senza assenza, timeout, errore dopo
tentativo o readback non verificabile → uncertain, anche se lo stato poi cambia.
La richiesta può proseguire dopo uscita/timeout del core. Nessun poll mutante,
retry o compensazione; il latch UI sopravvive a refresh e navigazione.

Token SHA-256 legato a operazione/UID/bus/owner/revisione/target, doppio preflight e
monitor dei segnali owner/removal/addition. Non è CAS né nonce monouso globale;
resta una finestra check/call e non si rivendica causalità esclusiva sul provider.
RPC inventario ≤1s, RemoveDevice ≤10s, budget core 25s/alarm 27s/Qt 28s.

## Contratti e presentazione

Schemi dedicati `synapse.settings.bluetooth.forget.plan/v1` e
`...forget.result/v1`; lo schema control/v1 delle sei azioni dev3 resta congelato.
L'inventario v1 aggiunge solo `forgettable` booleano opzionale, assente=false,
consentito true soltanto per un device Bluetooth. Le vecchie controls non cambiano.

Il documento usa action=forget, kind=device (vuoto se target non disponibile),
id/label bounded, status/reason, requested=false, original (presenza iniziale),
observed (presenza nell'ultima osservazione verificata, quella iniziale quando
non è stato tentato l'apply: booleano o null se non verificabile),
connectedDevices iniziali 0–1, attempted/applied; solo il piano ha confirmation.
Original non è significativo se observed è null prima del tentativo.
Applied significa **rimozione osservata nel modello del provider**, non cancellazione
forense/persistenza certificata. Nessuna credenziale o identità raw in JSON.

Il backend tipizzato riusa pending/busy, conferma con press fresco, incertezza e
inibizione reciproca del pairing. QML presenta il pulsante e l'avviso distruttivo;
non compone argv o accede al bus. Il veto Audio/CanUnload resta invariato.
CLI deterministica en_US; GUI en_US/it_IT e altri 62 cataloghi pinned con fallback.

## Provenienza e gate

BlueZ 5.87, commit `65d11edee469c24dcc8d075b8be9c040cebaaf98`: Adapter API
RemoveDevice; src/adapter.c `remove_device`, `btd_adapter_remove_device`,
`adapter_remove_connection`; src/device.c `device_request_disconnect`,
`device_remove_connection`, `device_remove`, `device_remove_stored`.
Snapshot/hash conservati nelle evidenze private, nessun codice BlueZ copiato nel
runtime MIT. Hardware/provider reali, agent ownership, compatibilità del processo
host non dumpabile dopo pairing, baseline ISA/closure e packaging restano aperti.

## Prove isolate dev4 (storiche)

Dev5 aggiunge [block/unblock separati](bluetooth-block.md), mantenendo la
rimozione e il suo schema invariati. Le prove sotto sono storiche; la qualifica
corrente della coorte dev11 è `.work/battery-presentation/qualification/receipt.json` e
ripete tutti i test di rimozione, oltre alla [ricerca interrompibile](bluetooth-scan.md). Il blocco non è rimozione né viceversa.

- 13 test C di rimozione con sottocasi: piano senza mutazioni, conferma stale o
  di un'altra operazione, rimozione/riaggiunta prima del dispatch senza cambio
  snapshot, radio/identità indisponibili, reply senza assenza, errore dopo assenza,
  timeout, owner/controller persi, path riusato e riapparizione anche transitoria.
  Stesso indirizzo su un altro controller resta intatto; segnali di un altro
  sender e interfacce estranee non sono prove di rimozione.
- 18 nuovi scenari QML→Qt→CLI pubblico C→helper C→BlueZ **sintetico**:
  rimozione connessa/disconnessa, annulla piano, readback incerto, timeout,
  riapparizione, ciascuno in en_US/it_IT/ar. Verificati conferma distruttiva,
  una sola chiamata (zero dopo annulla), assenza di replay, hide/unload e
  dumpability del processo Qt invariato. Screenshot it_IT senza credenziali.
- Ripetuti 27 scenari dei controlli e 30 pairing: totale 75 scenari/225 risultati
  Qt includendo lifecycle. CTest GUI 9/9, Clang headless 5/5; 10 gate sorgente,
  38 risultati bridge per locale e 13 protocollo Qt. ASan/UBSan; LSan sui 51
  test C non segreti, non qualifica leak completa pairing/Qt/driver.
- Audio/GoXLR/broker: 336 check privati, 354 osservazioni/110 transazioni; guard
  host e logout statici senza mutazioni. Sorgenti runtime Audio/OS/pairing e
  control/v1 invariati rispetto a dev3. Nessuna nuova staging.

Ricevuta, manifest sorgenti/artefatti/evidenze e archivio:
`.work/bluetooth-forget/qualification/receipt.json`. RED su helper dev3 e risultati
intermedi conservati; nessuna nuova installazione, attivazione, commit o pubblicazione.
