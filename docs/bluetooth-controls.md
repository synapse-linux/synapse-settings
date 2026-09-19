<!-- SPDX-License-Identifier: MIT -->
# Controlli Bluetooth dev3 — candidato sorgente

Estensione dello stesso tab Settings, senza launcher esterni o modifica di
Audio/GoXLR. Source/build/test sono separati da installazione, attivazione,
packaging e qualifica hardware. Nessun contatto `.163` o mutazione live.

## Operazioni e contratto

```
synapse-settings system bluetooth control-plan ID ACTION [--format text|json]
synapse-settings system bluetooth control-apply ID ACTION --confirm TOKEN [--format text|json]
```

ACTION è uno fra `connect`, `disconnect`, `trust`, `untrust`, `radio-on`,
`radio-off`; non è testo shell, UUID o nome di metodo libero. Il core C11 è
l'autorità e resta headless. Nessun `--json`, autostart, agente aggiuntivo,
chiamata Pair, trust implicito o modifica al routing Audio da questi comandi.

- Connect: solo dispositivo già associato, non bloccato, disconnesso e su radio
  accesa. BlueZ connette i profili auto-connectable: successo significa reply
  e Connected osservato, **non tutti i profili, audio udibile o rete utilizzabile**.
  Policy/agent esistenti possono reagire o richiedere nuova autenticazione;
  Settings non assume né sostituisce la loro ownership.
- Disconnect: esplicito sull'intero dispositivo, non solo un profilo. Può
  interrompere tastiera/mouse/audio e connessioni di altre applicazioni;
  per LE non trusted BlueZ può disabilitare incoming fino al prossimo Connect.
  Non viene usato per annullare automaticamente altre operazioni.
- Trust: scelta separata potenzialmente persistente, solo su dispositivo già
  associato e non bloccato. Può influenzare future autorizzazioni di servizi.
  Il readback Trusted certifica solo il modello in memoria di BlueZ: il pin
  rinvia il salvataggio con g_idle_add, lo omette per dispositivi temporanei/con
  indirizzo privato e non propaga errori di scrittura alla reply del setter.
  **Non certifica persistenza su disco/reboot**; Paired non implica Bonded.
- Untrust: stessa limitazione di persistenza, **non disconnette**, non blocca e non rimuove
  l'associazione. Non equivale a revocare una connessione già attiva.
- Radio: setter Powered sull'adattatore esatto. Off può scollegare tutti i suoi
  dispositivi, inclusi input; on può causare riconnessioni gestite dalle policy
  esistenti. Nessuna persistenza inventata: BlueZ dichiara Powered non persistente.
  Settings non invia setter Pairable/Discoverable, richieste rfkill/servizi o
  controlli ad altri adattatori. Tuttavia il setter Powered di BlueZ può fermare
  discovery/pairing, rimuovere dispositivi temporanei e cambiare discoverability:
  **non si promette che questi stati restino invariati**. Il pin usa
  MGMT_OP_SET_POWERED; un errore RFKILLED diventa un errore D-Bus, non uno sblocco.

Identità opache, revisione SHA-256 e conferma legata ad azione/stato/UID/bus/owner.
Inventario fresco due volte prima del setter; monitor owner/removal per target e
adapter; readback sulla stessa identità, inclusi indirizzo/tipo e identità del
controller privati. Non è CAS: resta una finestra fra verifica e chiamata.
Nessun retry o compensazione automatica. Un timeout/errore dopo il tentativo
produce `uncertain`, anche quando il provider dichiara lo stato richiesto.
La richiesta BlueZ può proseguire dopo timeout/uscita del core: non si invia
Disconnect per cancellare Connect e non si promette arresto o rollback fisico.

Schemi dedicati `synapse.settings.bluetooth.control.plan/v1` e
`...control.result/v1`: id, action, kind, label, status, reason, requested/original
booleani (original non significativo se observed è null prima del tentativo),
observed booleano o null, connectedDevices (quelli noti nel perimetro iniziale),
attempted/applied; il piano aggiunge confirmation. `connectedDevices` non è una
misura esaustiva degli effetti: periferiche non osservate e policy possono reagire.
Gli effetti di ciascuna action sono fissi nel presente contratto e nella CLI/UI.

L'inventario System v1 aggiunge `controls` (lista limitata di action), `trusted`
solo se noto e `radioState` per gli adattatori. Assenza di controls significa
nessuna nuova capacità. PowerState BlueZ è sperimentale/opzionale: assenza →
`unknown`, non "rfkill libero"; transizioni/off-blocked impediscono nuove richieste
radio. Non viene dichiarata diagnosi rfkill completa o stato radio fisico.

## Limiti e lifecycle

RPC inventario fino a 1 secondo, chiamata del controllo fino a 10 secondi entro
budget complessivo 25 secondi, alarm 27, adapter Qt 28. Gli esiti non vengono
accettati prima del readback. JSON bounded e schema/versione/tipi rigorosi.
Il token resta in C++ e serve un nuovo press dopo il piano. Nessun replay da
refresh, tema, nascondimento o riattivazione. Pending/busy negano hide; unload
resta negato e il veto Audio è invariato. Durante pairing non sono disponibili
queste azioni; durante un controllo non parte il pairing. L'incertezza blocca
nuove mutazioni, ma permette refresh read-only senza azzerare il latch.

Riferimenti: API BlueZ Device/Adapter al commit
`65d11edee469c24dcc8d075b8be9c040cebaaf98` (5.87); src/adapter.c
`property_set_mode[_complete]`, `clear_discoverable`, `remove_temporary_devices`
e src/device.c `set_trust`, `btd_device_set_trusted`, `store_device_info`.
Snapshot e hash nelle prove
locali. Nessun codice BlueZ copiato; licenza della dipendenza invariata.
Dev4 aggiunge [forget con contratto separato](bluetooth-forget.md), senza estendere
l'enum delle sei action control/v1. Dev5 aggiunge [block/unblock separati](bluetooth-block.md).
Dev6 aggiunge [ricerca interrompibile scoped](bluetooth-scan.md).
Dev7 aggiunge [diagnostica rfkill e sblocco software separati](bluetooth-rfkill.md).
Restano aperti rfkill/kernel/permessi reali, discovery reale/concorrenza, pairing in ingresso,
owner reali, host non dumpabile dopo pairing, ABI/ISA baseline, packaging e live.

## Prove e ricevuta dev3 storiche

I numeri seguenti riguardano dev3. Qualifica corrente della coorte dev11:
`.work/battery-presentation/qualification/receipt.json`; ripete le sei azioni, pairing,
rimozione e blocco oltre alla ricerca interrompibile. Le ricevute precedenti non attestano
automaticamente i nuovi sorgenti.

- 14 test C controlli (con sottocasi per tutte le sei azioni), 24 System e 16
  pairing: GCC/Clang e ASan/UBSan. LSan attivo sui 38 test C non segreti;
  pairing mantiene detect_leaks=0 senza aggirare la protezione dump.
- 9 gate sorgente/schema/cataloghi, 13 risultati Qt pairing/decoder e 27 bridge
  per en_US/it_IT/ar. Analisi GCC del core e lint QML senza diagnostiche.
- 27 scenari nuovi QML→Qt→wrapper di test→CLI pubblico C→helper C→BlueZ
  sintetico, oltre ai 30 scenari pairing ripetuti. Le nuove azioni non cambiano
  il dumpability del processo Qt e non aprono il canale di credenziali.
- Regressioni Audio/GoXLR/broker: 336 check privati, 354 osservazioni/110
  transazioni; license gate PASS. Host sette tab, assenza/incompatibilità/modulo
  sintetico, guard Audio e logout statico: nessuna mutazione host.
- Le prime prove hanno rilevato un binding loop fra attività dei controller,
  corretto con la notifica di inibizione separata. È conservato anche un esito
  pairing incerto nel test di click sul confronto numerico: il runner ora attende
  un frame polished e verifica clicked sul bottone previsto. Non cattura frame
  contenenti codici; le prove successive complete passano senza warning.

Ricevuta `.work/bluetooth-controls/qualification/receipt.json`, manifest sorgenti,
archivio e hash di prove/artefatti. Le ricevute e la staging precedenti non sono
sovrascritte. Il helper locale dichiara ancora ISA needed fino a x86-64-v4: non
è trasferibile al target come build baseline. Nessuna nuova staging, installazione,
attivazione, contatto `.163`, commit/merge/push o pubblicazione.

Per riprodurre, usare una directory di build **nuova** e la procedura SDK/CLI
pubblico in [bluetooth-pairing.md](bluetooth-pairing.md). Con entrambi i parametri
SYSTEM_PAIR CTest registra anche `system-controls-native`; i due runner nativi
sono serializzati perché condividono il config del wrapper esclusivamente di test.
