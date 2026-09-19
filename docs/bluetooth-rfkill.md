<!-- SPDX-License-Identifier: MIT -->
# Blocchi radio Bluetooth — contratto candidato dev7

Nel **tab Bluetooth esistente**, «Controlla blocchi radio» richiede una lettura
esplicita, indipendente dalla disponibilità di BlueZ. Non viene effettuato un
probe rfkill al caricamento del modulo o alla semplice apertura del tab.
Sono elencate le voci che il kernel classifica Bluetooth, incluse quelle di
piattaforma; non si indovina una corrispondenza con un controller BlueZ da nome
o indice. Lo stato di un'altra voce, di Powered o di Device1.Blocked non viene
usato come sostituto. Assenza/inaccessibilità non significano radio sbloccata.

## Semantica verificata nelle fonti

Linux v6.12, commit `adc218676eef25575469234709c2d87185ca223a`: rfkill core,
ABI sysfs, documentazione driver-api; snapshot e SHA256 in
`.work/bluetooth-rfkill/upstream/` e `upstream.sha256`. Il pin è documentale,
non una qualifica del kernel target. Nessun codice GPL del kernel è copiato
nel runtime MIT; l'header UAPI Linux conserva la propria licenza.

- `soft` e `hard` sono bit distinti, possono essere entrambi veri. Il vecchio
  sysfs `state` perde questa distinzione e non viene utilizzato.
- Il blocco hardware è read-only: non viene rimosso dal software. Può dipendere
  dal segnale hardware/firmware oppure dalla mancata ownership della NIC;
  non si promette che esista sempre un interruttore fisico. Ragione sconosciuta
  resta tale sui kernel senza estensione o con nuovi bit.
- `/dev/rfkill` è l'interfaccia userspace raccomandata: apertura read-only per
  inventario/piano, una scrittura `RFKILL_OP_CHANGE`, tipo Bluetooth e **un solo
  indice**, per apply. Mai CHANGE_ALL, TYPE_ALL, NOINPUT, scrittura sysfs,
  cambio default hotplug, chmod, sudo/pkexec, setuid, agente o servizio nuovo.
- `RFKILL_IOCTL_MAX_SIZE` configura soltanto la dimensione letta/scritta dal
  descriptor; l'argomento è un puntatore alla dimensione. Si accettano eventi
  ABI v1 (8 byte) e l'estensione (9 byte), non strutture arbitrarie.
- La write del kernel restituisce il numero di byte anche se il driver non
  cambia stato o l'indice non esiste più. Non è una ricevuta di successo driver:
  serve readback fresco della **stessa identità**. Errori, short write, perdita
  d'identità o verifica fallita dopo il tentativo restano `uncertain`, anche
  quando un successivo readback osserva soft=false. Nessun retry/compensazione.
- **Lettura non significa zero effetti del provider**: sia l'apertura di
  `/dev/rfkill` sia la lettura sysfs soft possono chiamare `rfkill_sync`, che
  completa una policy globale già pendente. Inventario/piano non richiedono
  setter, ma non promettono assenza assoluta di effetti kernel su altre radio.
- Uno sblocco può consentire trasmissioni e reazioni di BlueZ/policy esistenti,
  riconnessioni audio/input e cambi del driver/hardware condiviso. Non si richiede
  Powered=true, Pair, trust, unblocking Device1, routing Audio o nuova discovery.
  Il filtro tipo/indice non dimostra isolamento fisico da una radio combinata.
- Il modello kernel non prova RF fisico, audibilità, profili, storage, reboot,
  resume o persistenza. Non viene modificato systemd-rfkill né acquisita la
  proprietà della policy energetica/radio.

## Identità e consenso

ID opachi legati a UID, boot, device rfkill e nodo sysfs (identità/inode/tempo),
indice e tipo. Nome bounded è solo presentazione. Il core apre sysfs con
openat2/beneath/no-magiclinks e verifica filesystem, tipi e proprietà; gli
attributi metadata sono no-follow. Il descriptor originale resta aperto fino
all'esito; il nodo target viene mantenuto aperto durante apply. Niente path,
indice raw o scelta backend in JSON/Qt/QML. I percorsi fixture esistono soltanto
nel helper compilato per test, senza fallback ai device reali.

Piano read-only, conferma deterministica legata a famiglia/identità/stato,
seconda verifica e drain degli eventi prima di una sola write. Rimozione,
riaggiunta, modifica intermedia o sostituzione dell'identità impediscono il
setter. Dopo il tentativo un nuovo snapshot, metadata e descriptor originale
verificano l'esito. Non è CAS, nonce globale monouso né esclusività causale:
resta una finestra check/write. Nel pin gli indici crescono durante la vita del
modulo e l'open lo mantiene referenziato; non viene promesso un indice eterno.

Sblocco disponibile solo con soft=true, hard=false, identità verificata e
permesso write. Hard=true impedisce la richiesta, anche con soft=true: rimuovere
il vincolo esterno e ottenere un nuovo piano. Nessuna elevazione implicita.
La UI usa un nuovo press, consuma la conferma prima del dispatch, inibisce
pairing/altre operazioni e mantiene busy/hide/unload fino all'esito. Refresh e
navigazione non cancellano l'incertezza. Nessun SBP1 o cambio dumpability Qt.
Le istantanee kernel e BlueZ hanno refresh separati: dopo apply si rilegge rfkill;
«Aggiorna» permette di rileggere anche lo stato BlueZ, senza avviarlo.

## CLI e JSON separati

```
synapse-settings system bluetooth rfkill-inventory [--format text|json]
synapse-settings system bluetooth rfkill-plan ID [--format text|json]
synapse-settings system bluetooth rfkill-apply ID --confirm TOKEN [--format text|json]
```

`rfkill-inventory.schema.json`: `synapse.settings.bluetooth.rfkill.inventory/v1`.
Campi esatti schema/available/reason/items. Massimo32 voci Bluetooth su64 voci
kernel; massimo256 eventi per descriptor/operazione. Una voce ha id, label,
softBlocked, hardBlocked, hardBlockReason, unblockAvailable e reason.
Ragioni hardware: none, signal, not-owner, signal-and-not-owner, unknown.

`rfkill.schema.json`: `synapse.settings.bluetooth.rfkill.plan/v1` e `.result/v1`.
Campi schema/id/label/status/reason/attempted/applied/softBlocked/hardBlocked/
hardBlockReason; confirmation soltanto piano. Soft/hard possono essere null
quando non verificabili; non vengono convertiti in false. Il requested è fisso:
rimuovere **solo il blocco software** del target, senza argomenti liberi.

Exit: 0 planned/applied, 1 uncertain dopo tentativo, 2 usage, 3 unavailable senza
write, 4 conflict senza write. Applied richiede write intera e snapshot fresco
soft=false/hard=false della stessa voce, non la sola notifica né write positiva.
I contratti inventory/v1 System, transaction/v1, control/v1, forget/v1, block/v1,
scan/v1 e pairing/SBP1 non vengono ampliati o reinterpretati.

Limiti userspace: RPC fixture<=1s, alarm core12s/Qt14s, input/eventi/output bounded.
Il readback è uno snapshot fresco immediato, senza polling o nuovi tentativi. O_NONBLOCK e i timer non garantiscono un limite
fisico alle callback driver o ai mutex kernel; una richiesta può proseguire
oltre timeout/uscita e non viene ritentata.

## Qualifica

Lavoro sorgente e fixture private. Kernel/rfkill/permessi reali, hardware,
concorrenza con policy, ISA baseline, packaging e installazione restano gate
separati. Nessun probe live sull'host o sul target, nessuna staging nuova,
installazione, attivazione, commit o pubblicazione autorizzati da questo lavoro.
Le ricevute dev1–dev6 e la staging dev1 restano storiche e preservate.
Il ramo di I/O su device reale (validazione char/sysfs/ioctl), sincronizzazione
kernel e permessi uaccess/seat non sono certificati dalle fixture che sostituiscono
le syscall. Si verifica la registrazione misc rfkill prima dell'open e non si
richiede il caricamento di moduli; una gara con unregister/open rimane un gate
kernel reale, non una garanzia assoluta contro l'autoload interno al kernel.

## Prove sorgente dev7 (storiche)

Dev8 mantiene rfkill e i contratti Bluetooth invariati, aggiungendo soltanto
[inventario Display in sola lettura](display-outputs.md). Ricevuta corrente:
`.work/battery-presentation/qualification/receipt.json` (dev9 aggiunge BatteryAware,
dev10 telemetria UPower in sola lettura, dev11 ne affina la presentazione, senza
modificare rfkill); i numeri sotto restano dev7.

- 16 nuovi test C, con sottocasi soft/hard indipendenti, hardware signal/not-owner,
  ABI v1/estesa/bit ignoti, permessi, token/stato/boot/device/sysfs/metadata,
  eventi intermedi, rimozione/riaggiunta, tipi diversi, write errore/short/ignorata/
  timeout/errore dopo effetti, readback, limiti/frame malformati e CLI64 locale.
- 30 nuovi scenari QML→Qt→CLI pubblico C→helper C→rfkill sintetico, dieci per
  en_US/it_IT/ar: sempre senza BlueZ, altre due radio sintetiche conservate;
  fresh press, annulla piano, no replay, veto hide/unload, pairing inhibition,
  latch dopo entrambi i refresh e dumpability invariata. Screenshot italiani
  distinguono soft/hard; il messaggio di assenza identifica ora esplicitamente
  BlueZ, senza negare la disponibilità del controllo rfkill indipendente.
- Ripetuti120 scenari precedenti: totale150/450 risultati Qt inclusi lifecycle.
  CTest GUI15/15, GCC/Clang headless8/8,13 gate sorgente,86 risultati bridge per
  locale e13 protocollo Qt. LSan sui95 test C non segreti, pairing separato con
  ASan/UBSan e detect_leaks=0: nessuna nuova qualifica leak completa Qt/driver.
- Prima build Clang rifiutata per macro json-c con estensione GNU: sostituito
  con iteratore C portabile, senza sopprimere warning. RED/intermedi conservati.
- Audio/GoXLR/broker e host/guard/logout regressionati separatamente; runtime
  Audio e OS, pairing/SBP1 e tutti gli schemi Bluetooth precedenti invariati.

Ricevuta e manifest della coorte: `.work/bluetooth-rfkill/qualification/receipt.json`.
