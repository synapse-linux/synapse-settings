<!-- SPDX-License-Identifier: MIT -->
# Batteria nel tab Risparmio energetico — dev11

**Candidato sorgente, non installato.** Estensione additiva del Settings esistente;
Audio/GoXLR, popup informativo della shell, motori Bluetooth/Display e BatteryAware
restano invariati. Dev11 affina soltanto la presentazione della protezione ricarica;
motore C, schema batterie e adapter Qt sono identici a dev10. Nessun nuovo accesso
remoto o contatto con provider/hardware reali durante questa qualifica. L'audit
read-only separato è descritto sotto, non è una prova live del candidato.
Non aggiunge servizi, agenti, regole polkit o un gestore di policy.

## Funzione e separazione delle autorità

`Controlla batterie` richiede un'istantanea esplicita di UPower **già attivo**.
Nessuna lettura batterie all'apertura del tab, polling o cronologia implicita.
Sono mostrati separatamente fino a otto oggetti di tipo Battery e PowerSupply:
percentuale, stato, energia attuale/piena/di progetto, salute stimata, cicli,
potenza di carica/scarica in modulo, tempi stimati, timestamp del provider e
supporto/stato/soglie configurate di protezione della ricarica.

`OnBattery` è un'informazione di sistema del provider, non un rilevatore fisico
indipendente dell'alimentatore. `GetDisplayDevice` identifica l'aggregato virtuale
che viene **escluso dalle batterie fisiche**; non si sommano percentuali e non si
sceglie il primo nome contenente BAT. UPS, alimentatori e periferiche sono
classificati ed esclusi, non presentati come batterie di portatile. Questa prima
iterazione non pubblica metriche dell'aggregato/UPS né aggiunge un monitor generico.
Un provider disponibile con lista vuota è diverso da un provider non verificabile.
Le etichette «Batteria 1», «Batteria 2» sono ordinali dello snapshot, non nomi OEM.

Tre famiglie rimangono distinte:

- profili manuali e `BatteryAware` configurano il provider energetico già esistente;
- il nuovo inventario legge telemetria e capacità di UPower, anche con PPD assente;
- la protezione della ricarica è qui **solo informativa**. Non esistono nuovi
  `batteries-plan/apply`, slider percentuali o setter `EnableChargeThreshold`.

Nessun sysfs, sudo/pkexec, comando `upower`, shell, Quickshell.Services.UPower,
nuovo daemon o fallback TLP/OEM. Nessun profilo AC/batteria personalizzato,
Quick Dim, Travel Mode, avviso critico, idle/coperchio/lock/suspend/resume.

## CLI e contratto

```text
synapse-settings system power batteries-inventory [--format text|json]
synapse-settings system power batteries-inventory --help
```

Testo deterministico en_US; JSON locale-neutral, senza float o dati privati.
Il nome plurale distingue questa famiglia da `power battery-plan/battery-apply`
dev9, che significano **BatteryAware**, non protezione di ricarica.
Exit0: snapshot disponibile, anche vuoto; exit3: snapshot non disponibile, anche
se cambiato durante la lettura; exit2: sintassi. Nessuna opzione `--json`, bus,
percorso o eseguibile selezionabile dall'utente.

Schema `synapse.settings.power.batteries.inventory/v1`, in
`system/batteries.schema.json`: esattamente `schema`, `available`, `reason`,
`onBattery` (bool|null), `items` (massimo8). Unavailable implica lista vuota e
OnBattery null, mai dati parziali. Reasons: `none`, `provider-unavailable`,
`access-denied`, `backend-error`, `protocol-error`, `limit-exceeded`,
`state-conflict`, `timeout`.

Ogni batteria ha esattamente18 campi:

```text
id, present, state, updatedAt,
percentageMilliPercent, energyMilliWh, fullMilliWh, designMilliWh,
healthMilliPercent, rateMilliW, cycles, timeToEmptySeconds, timeToFullSeconds,
thresholdSupported, thresholdEnabled, thresholdStartPercent,
thresholdEndPercent, thresholdSettings
```

ID SHA256 opaco, con namespace, UID, GUID bus, owner univoco e object path.
Non espone seriale, NativePath, vendor/model, nome bus, object path o identificatore
firmware. È un'identità **provider/oggetto**, non hardware durevole: un path
riusato tra richieste può produrre lo stesso ID; non è valido come target di una
futura scrittura. Anche lo stesso UID/root non attesta il binario del provider.

Semantica numerica e ignoti:

- percentuali in millesimi di punto percentuale, energia in mWh, potenza in mW;
  GUI converte in %/Wh/W. Wh non è W e nessuno dei due misura il consumo alla presa;
- decimali finiti arrotondati al millesimo; NaN/infinito/tipo errato o valori fuori
  limite fanno fallire l'intera lettura, non diventano zero;
- `state`: unknown/charging/discharging/empty/fully-charged/pending-charge/
  pending-discharge. Enum futuri diventano unknown, non una diagnosi;
- proprietà opzionali mancanti diventano null. Present=false elimina tutte le
  misure/flag precedenti e impone state=unknown. Type/PowerSupply/IsPresent devono
  consentire una classificazione rigorosa, altrimenti lo snapshot è rifiutato;
- percentuale ed energia0 restano0; capacità piena/di progetto0, salute0, rate0,
  timestamp0, tempi0 e cicli-1/0 diventano null. Salute non pubblicata senza
  capacità piena e di progetto note; nessuna soglia di «batteria guasta»;
- rate è il modulo del valore UPower, esposto solo in charging/discharging.
  Direzione ricavata dallo stato, mai dal segno. Il pin può stimare il rate e la
  sua convenzione non è una misura fisica indipendente;
- tempi positivi soltanto nello stato pertinente. TimeToFull non è il tempo
  alla soglia di arresto. In pending-charge non si deduce una protezione attiva;
- soglie uint0–100 o null per G_MAXUINT/assenza; settings è bitmask0–7, null se
  sconosciuta/futura. I flag support/enabled sono nullable e letti indipendentemente;
  modalità firmware possono supportare protezione senza percentuali fisse.

`updatedAt` è epoch del provider (1..253402300799), mostrato in UTC, **non una
prova di attualità**. La UI indica sempre che i dati possono essere obsoleti.
Timestamp vecchi/futuri/regressivi non diventano freschezza, salute o cronologia.
Non esiste una politica nascosta che scade i dati dopo un intervallo indovinato:
anche un valore appena letto può essere cached dal provider. Navigazione e tema
preservano lo snapshot; solo un controllo esplicito lo sostituisce. Il fallimento
di tale controllo svuota la proiezione batterie, non gli altri inventari.

## Presentazione della protezione — dev11

La GUI usa soltanto il supporto nullable già proiettato dal bridge, per ciascuna
batteria; non inferisce capacità dal modello, dalla carica o dal nome del metodo:

- `thresholdSupported=false`: **«Protezione ricarica: non supportata dal provider.»**,
  senza la riga dei limiti configurati né un flag enabled apparentemente operativo;
- `thresholdSupported=null`: **supporto non noto**, senza limiti presentati come
  configurati, anche se altri campi grezzi contengono numeri;
- `thresholdSupported=true`: mantiene stato riferito e valori configurati noti,
  compreso uno zero valido. Le soglie assenti rimangono «non noto», anche nelle
  modalità firmware senza percentuali.

Il contratto C e la proiezione Qt conservano i valori grezzi indipendenti: false
con soglie0/0 non viene riscritto in null o trasformato in un limite operativo0%.
La UI non aggiunge controlli mutanti. Supporto dichiarato e valori configurati
**non attestano autorizzazione, applicazione fisica, persistenza o freschezza**.

Il rilievo che ha motivato la correzione è conservato nel workspace in
`.audits/battery-readonly-163-20260910T211622Z/REPORT.md`: sullo stack osservato
UPower1.91.3 riferiva support=false e soglie0/0, senza attributi kernel standard
per le soglie. Il metodo pubblicizzato non è stato invocato. Quell'audit in
lettura e il replay locale dev10 restano distinti; nessun candidato è stato
trasferito/eseguito sul target. Le nuove fixture sono sintetiche e riusano il
caso dei flag/soglie osservati, non costituiscono una nuova sessione remota.

## Trasporto, limiti e coerenza

Autorità in `system/batteries.c`, C11 headless. Produzione usa esclusivamente
`unix:path=/run/dbus/system_bus_socket`; UID/eUID e GID/eGID devono coincidere.
GetNameOwner, GetConnectionUnixUser (root), GetId e richieste al medesimo owner
univoco, senza autostart o richiesta di autorizzazione interattiva.

Sole letture del provider: Properties.GetAll, EnumerateDevices e GetDisplayDevice.
Nessun Refresh, GetHistory, Properties.Set o metodo di ricarica. Anche read-only
non significa «il servizio non può avere effetti interni»; si delimita ciò che
il client richiede, non ogni implementazione del provider.

Watch prima della raccolta su proprietà, DeviceAdded/Removed e NameOwnerChanged;
seconda enumerazione/aggregate path/owner alla fine e drain degli eventi.
Ogni modifica osservata invalida la lettura completa, anche se il valore torna
all'originale. Ordine diverso della stessa enumerazione non è drift. Nessun retry.
Questi controlli **non offrono snapshot atomico, CAS o identità fisica**: resta
una finestra dopo l'ultima verifica; un provider che omette segnali o un riuso
silenzioso del path non è risolto da una doppia lettura.

Limiti: 64 oggetti enumerati,8 batterie,64 proprietà/oggetto, chiavi63 byte,
path255 byte, stringhe ignorate512 byte, valore sconosciuto1024 nodi/profondità8,
128 eventi, percentuale<=100%, energia<=10000Wh, rate<=10000W, tempi<=365 giorni,
cicli<=INT32_MAX. Sono limiti semantici sopra il trasporto libsystemd, non una
promessa sulle sue allocazioni interne. RPC<=1s, budget monotono11s, alarm12s;
runner esistente Qt14s/output128KiB. Nessun FD segreto o cambio dumpability.

Hook bus presente solo nella build separata di test: assente/vuoto va a
`unix:path=/nonexistent`, mai al bus host. **Non eseguire il comando di produzione
per una prova offline confidando in DBUS_SYSTEM_BUS_ADDRESS**: il bus è fisso.

## Provenienza e protezione della ricarica rinviata

API e semantica studiate nel pin UPower v1.91.4,
`af22b0bb6a97fff89b0e11101de9fc4937832864`, conservato nell'assessment del workspace
`.audits/battery-management-20260910T191536Z/`. File verificati Git blob/SHA256;
firma e versione target non qualificate. Nessun codice GPL copiato nel runtime
first-party MIT; l'integrazione usa API pubbliche del servizio.

`EnableChargeThreshold(bool)` non accetta percentuali arbitrarie. Nel pin la
preferenza può essere salvata prima dell'hardware, in uno state file condiviso;
le scritture possono essere parziali e le percentuali riferite possono provenire
da configurazione udev. Reply positiva e flag Enabled non certificano entrambi
i limiti fisici. Nessuna promessa «80% universale» o toggle temporaneo per-device.
Servono qualifica provider/build/policy/seat/hardware, persistenza/coldplug,
concorrenza TLP/OEM e fallimenti parziali prima di aggiungere mutazioni.

## Qualifica sorgente

Coorte dev11: `.work/battery-presentation/qualification/receipt.json`; dev10 e dev9
conservate rispettivamente in `.work/battery-inventory/qualification/` e
`.work/power-provider/qualification/`. Resta l'unica staging privata dev1,
non aggiornata; nessun commit, installazione, attivazione o pubblicazione.

- 20 test C batterie con sottocasi; ripetuti attraverso il dispatcher pubblico,
  GCC/Clang/ASan+UBSan, LSan attivo per le famiglie non segrete;
- 21 CTest GUI,11 GCC,11 Clang; 17 gate sorgente e168 risultati bridge per locale;
- 45 scenari batterie QML→Qt→dispatcher C→helper C→UPower sintetico, en_US/it_IT/ar:
  i30 dev10 più support=false con0/0 o valori residui, supporto ignoto con valori
  noti, zero supportato e firmware senza percentuali. Verifica della stringa
  effettivamente renderizzata e della seconda batteria indipendente;
  PPD indipendentemente assente. Totale243 scenari nativi/729 risultati Qt con
  lifecycle, senza dedurne compatibilità popup/seat o hardware;
- schema/type/bounds/sentinel/nonfinite, owner loss, hotplug/segnali intermedi,
  ordine enumerazione, dati privati, 64 locale CLI e test bus assente/vuoto;
- GUI64: en_US/it_IT completi, altri62 unfinished con fallback; lint senza warning,
  analyzer C,143 test C non segreti con LSan, regressioni Audio/GoXLR/broker e
  host/lifecycle serializzate. RED conserva la vecchia riga errata «0 % / 0 %»;
  GREEN verifica che scompaia solo nei casi non supportati o ignoti.

Restano distinti e aperti: provider/hardware reali, costo risorse sul target,
ISA/QEMU/closure/packaging, protezione ricarica mutante, cronologia bounded,
Display modificabile con recupero indipendente, pairing in ingresso e policy di
sessione. Questa ricevuta non dichiara completata l'intera gestione energetica.
