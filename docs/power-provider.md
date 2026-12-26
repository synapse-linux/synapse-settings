<!-- SPDX-License-Identifier: MIT -->
# Risparmio energetico: provider esistente e adattamento alla batteria — dev9

Candidato **sorgente**, interno al tab Risparmio energetico già presente. Non è
installato o attivato. Nessun provider reale, target `.163`, dispositivo rfkill o
compositor è stato contattato per queste prove. Audio/GoXLR, i motori Bluetooth,
rfkill e inventario Wayland restano invariati.

## Funzioni e distinzione dall'automazione della sessione

`Controlla gestione energia` legge esplicitamente il provider PowerProfiles già
attivo. Mostra l'adattamento del provider agli eventi alimentatore/batteria,
limitazioni delle prestazioni e numero di hold. Dati mancanti restano ignoti:
non sono false, zero o assenza di limitazioni. Ragioni sconosciute sono generiche;
ApplicationId/Reason degli hold, descrizioni delle azioni, driver, bus e owner non
vengono emessi. I profili manuali mantengono inventario e contratto separati.

Il pulsante attiva/disattiva **BatteryAware del provider esistente**, dopo piano
e conferma fresca. Nessun nuovo daemon, watcher AC o gestore concorrente. Non è
una coppia di profili selezionabili AC/batteria: il provider adatta i propri
backend all'interno del profilo secondo hardware, driver e azioni disponibili.
La proprietà true non prova che UPower sia presente, che ci siano batterie o
monitor UPower effettivamente connessi, né che un driver reagisca correttamente.

Idle, coperchio, blocco, suspend/ibernazione/resume e selezione personalizzata di
profili AC/batteria **non sono implementati da questa funzione**. Non è un owner
lock/idle e non scrive logind.conf, sysfs o configurazioni del compositor.
L'assenza di TLP/tuned/DMS o altri autori di policy non è attestata dal nome D-Bus
PowerProfiles: serve una qualifica separata prima di installazione/attivazione.

## API C e contratti separati

```text
synapse-settings system power provider-inventory [--format text|json]
synapse-settings system power battery-plan ID <enable|disable> [--format text|json]
synapse-settings system power battery-apply ID <enable|disable> --confirm TOKEN [--format text|json]
```

Autorità C11 in `system/power.c`, invocata dal dispatcher pubblico e dal helper
fisso. Nessun `powerprofilesctl`, shell, percorso/provider selezionabile, alias
`--json`, descriptor credenziali o modifica dumpability. Python è solo tooling.

- `power-provider.schema.json`: `synapse.settings.power.provider.inventory/v1`.
  Otto campi esatti: schema, available, reason, id, activeProfile, holds,
  degradation, batteryAware. Available non implica autorizzazione di scrittura.
  Holds può essere null; BatteryAware può essere null su provider precedenti.
  Degradation: unknown/none/lap-detected/high-operating-temperature/other.
- `power-battery.schema.json`: `synapse.settings.power.battery.plan/v1` e
  `synapse.settings.power.battery.result/v1`. Id, requested, original/observed
  booleani o null, status, reason, attempted, applied; confirmation solo piano.
- Exit 0 per inventario/planned/applied, 1 uncertain, 2 sintassi, 3 unavailable,
  4 conflict. Famiglie precedenti inventory/transaction v1 non reinterpretate.

Bus produzione fisso `/run/dbus/system_bus_socket`, senza autostart o polkit
interattivo. GetNameOwner univoco, GetConnectionUnixUser root, GetId del bus,
GetAll sullo stesso owner e ricontrollo owner. UID/eUID e GID/eGID uguali. Test
hook compilato separatamente: bus assente/vuoto va a `/nonexistent`, mai all'host.
Il nome owner e Version auto-dichiarata **non attestano il binario del provider**.

Snapshot doppio e watch su PropertiesChanged/NameOwnerChanged prima del setter;
eventi intermedi, valori cambiati, identità/topologia cambiata o hold non nullo
impediscono apply. Il token lega UID/bus/owner/versione/topologia profili e la
proiezione di stato alla scelta richiesta. Non è segreto, CAS, lock esclusivo o
nonce globale monouso; esiste una finestra check/write e cambi away-and-back tra
invocazioni possono non essere osservabili. Non si annullano hold altrui.

Una sola Properties.Set(BatteryAware, bool). Nessun ActiveProfile, HoldProfile,
ReleaseProfile o SetActionEnabled implicito. Dopo il tentativo un nuovo snapshot
verifica identità, profilo e assenza di hold, più BatteryAware richiesto. Un hold
positivo osservato nei segnali dopo l'invio invalida il risultato anche se poi
scompare. Un hold arrivato nella finestra finale può comunque essere rilasciato
dal provider: il controllo client non rende atomico un backend senza CAS.

Applied richiede reply corretta e readback coerente dallo stesso provider.
Errore/timeout dopo il tentativo resta uncertain **anche se il valore richiesto
è osservato**. Nessun retry, compensazione, ripristino hardware o garanzia di
persistenza. Il piano rifiuta un valore già selezionato; il readback non è una
misura di consumo, frequenza CPU, comportamento fisico o stato durevole.

Limiti: 3 profili, 32 hold, 32 proprietà, 16 campi per profilo, stringhe ignorate
512 byte, valore sconosciuto 1024 nodi/profondità8, 128 eventi watch. Sono limiti
semantici aggiuntivi ai limiti di trasporto libsystemd, non una promessa su ogni
allocazione interna della libreria. RPC<=1s, budget monotono11s, alarm12s,
runner Qt14s/output128KiB. Non sono un limite fisico del driver o daemon.

## Semantica studiata nel provider 0.30

Riferimento upstream Power Profiles Daemon tag0.30, commit
`5b4994c8a91290481bef87a5bae95391d0ec677f`; tag object
`4165f4e99b154bc0b8216eac0248f27522adee41`. Fonte GitLab freedesktop via HTTPS
bounded, file confrontati con Git blob SHA1 e SHA256. Firma del tag conservata
**non verificata**; versione/provider target non qualificati. Fonte e manifest
sotto `.work/power-provider/upstream/`. Nessun codice GPL del provider copiato
nel runtime MIT; non viene invocato il programma Python upstream.

Rilievi su `power-profiles-daemon.c`, XML API e driver:

1. BatteryAware e ActionsInfo/SetActionEnabled sono esposti dalla 0.30 studiata.
   BatteryAware abilita il monitoraggio UPower solo quando backend/azioni ne
   hanno bisogno; un'opzione debug può disabilitarlo comunque.
2. `set_battery_support()` aggiorna lo stato in memoria e **riavvia internamente
   i driver di profilo**. Non è un innocuo bit UI né un semplice StartUnit.
3. `stop_profile_drivers()` invia UNKNOWN al percorso power-changed, rilascia
   **tutti gli hold**, distrugge azioni/driver e monitor. `start_profile_drivers()`
   riprova i driver, riattiva il profilo e collega i monitor necessari. Errori
   di inizializzazione possono essere loggati senza rendere falsa la proprietà.
4. Driver Intel/AMD possono adattare le preferenze energetiche all'alimentazione;
   azioni AMDGPU possono cambiare il risparmio del pannello. Il campo non seleziona
   automaticamente un profilo chiamato power-saver: non inventare tale semantica.
5. Configurazione salvata dal provider: errori di save sono loggati, non una
   ricevuta durevole. Il setter non offre commit persistente verificabile al
   chiamante; altri percorsi possono salvarne lo stato successivamente.
6. Polkit nel pin usa FLAGS_NONE e policy active-local, non un nuovo agente.
   `ReleaseProfile(cookie)` nel pin non verifica il proprietario del cookie:
   non va trasformato in un controllo per cancellare hold altrui.

Le conseguenze condivise sono esplicitate prima della conferma. Altri driver,
azioni e versioni possono differire: questa è analisi sorgente, non una prova
hardware del comportamento o dell'assenza di gestori concorrenti.

## Qt, lifecycle e qualifica

Decoder rigoroso nel bridge esistente, presentazione senza JSON/IPC in QML,
runner ordinario bounded invariato. Nessun probe dettagli all'apertura: pulsante
esplicito. Snapshot dettagli indipendente dai profili manuali e dagli altri tab.
Busy/pending vietano concorrenza/hide; unload resta negato. Navigazione e tema
preservano snapshot e stato di sicurezza. Conferma richiede un nuovo press;
refresh non consuma piani né cancella uncertainty. Nessun SBP1 o dumpability.

14 test C con sottocasi: schema, nullable, 64 locale, getter/setter timeout,
malformati/limiti, hold, token/identità/stato, eventi intermedi, errore con effetto,
hold concorrente, topologia/profilo/owner cambiati. Qt aggiunge decoder, consenso,
no replay e preservazione dei dati. Pipeline reale QML→Qt→CLI pubblico C→helper
C→**PPD sintetico**: 24 scenari, enable/disable/cancel/held/legacy/late-error/
hold-race/ignored ×en_US/it_IT/ar. Non avvia PPD/UPower né tocca driver reali.

Qualifica dev9 conservata: `.work/power-provider/qualification/receipt.json`.
Coorte corrente dev11: `.work/battery-presentation/qualification/receipt.json`, che
conserva la [telemetria batterie UPower in sola lettura](battery-inventory.md) dev10
e distingue supporto ignoto/non supportato nella presentazione della ricarica, senza
cambiare questo motore o confondere BatteryAware con soglie di ricarica. Contiene solo
gate effettivamente passati, sorgenti/artefatti/evidenze hashati e confini aperti.
Le ricevute dev1–dev8 e l'unica staging dev1 non vengono aggiornate o promosse.
Provider reale, sessione/permessi/owner, effetti fisici/persistenza, CPU baseline,
closure e packaging rimangono gate distinti. Il completamento complessivo dei
Settings resta aperto: Display mutante/recupero, pairing in ingresso e owner
lock/idle/suspend non sono risolti da BatteryAware.
