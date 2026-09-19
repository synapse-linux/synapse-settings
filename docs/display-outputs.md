<!-- SPDX-License-Identifier: MIT -->
# Display: inventario delle uscite — introdotto in dev8

Motore e contratti Display invariati in dev9/dev10, che aggiungono [configurazione
del provider energetico](power-provider.md) e [inventario batterie](battery-inventory.md).
Dev11 affina la presentazione della protezione ricarica senza cambiare Display.
Qualifica corrente: `.work/battery-presentation/qualification/receipt.json`. I conteggi e i rilievi della
qualifica dev8 sotto sono storici e conservati, non prove hardware.

Incremento **soltanto sorgente**, nello stesso tab Display di Settings. Luminosità
logind/backlight resta separata e invariata. Nessuna installazione, attivazione,
connessione al compositor live o al target `.163` è autorizzata da questi test.

## Perimetro

`Controlla monitor` richiede uno snapshot al core C11 tramite il CLI pubblico:

```text
synapse-settings system display outputs-inventory [--format text|json]
```

Il comando è esplicito: aprire/navigare il tab non contatta Wayland. Non richiede
BlueZ, D-Bus o un backlight. Il core si collega a un **server Wayland già esistente**
e usa `zwlr_output_manager_v1`, versioni negoziate 1–4. Non avvia il compositor e
non ripiega su `hyprctl`, X11, DRM, DDC o file di configurazione. La disponibilità
del protocollo non dimostra conformità dell'implementazione né supporto fisico.

Uniche richieste: registry, bind del solo output manager, due barriere `sync`.
**Nessun oggetto configuration, test/apply, enable/disable, setter, reload o
persistenza.** Cleanup dei proxy locale e chiusura della propria connessione.
Non è un piano modificabile: non esistono `outputs-plan` o `outputs-apply`.

Lo snapshot mostra nomi delle uscite, attivazione riferita dal compositor,
modalità pubblicizzate, modalità corrente quando nota, frequenza fissa in mHz,
posizione nello spazio logico, trasformazione, scala fixed-point 1/256 e stato
adaptive-sync quando riferito. Non deduce mirror, HDR, ICC, DDC, luminosità,
identità del pannello o misura della frequenza/RF/segnale fisico. Non correla
automaticamente uscite, backlight e connettori DRM.

Nomi di uscita sono etichette, non selettori. Description, make/model e seriale
ricevuti dal protocollo vengono controllati dimensionalmente ma **non emessi**:
nessun seriale, PID, percorso socket o ambiente in JSON, testo o diagnostica.
IDs opachi hanno portata di snapshot/provider, non identificano persistentemente
hardware né autorizzano future transazioni. Assenza di un campo non vale zero:
mode, dimensioni, refresh, posizione, scala, trasformazione e adaptive-sync
possono essere ignoti. I campi correnti irrilevanti di un'uscita disabilitata
sono null; le modalità pubblicizzate restano visibili. Un modo privo di size è
rappresentato con entrambe le dimensioni null, non con una risoluzione inventata.

## Contratto e limiti

`outputs.schema.json`: `synapse.settings.display.outputs.inventory/v1`, campi
esatti `schema`, `available`, `reason`, `protocolVersion`, `items`.
Disponibile richiede reason `none`, protocollo 1–4 e almeno un'uscita. Unavailable
ha versione 0 e items vuoto. Exit 0 oppure 3; sintassi non valida exit 2.
Ragioni finite: provider-unavailable, session-unavailable, access-denied,
unsupported-provider, backend-error, protocol-error, limit-exceeded,
identity-unavailable, state-conflict, timeout, no-devices.

Massimi: 8 uscite, 64 modi per uscita e 128 complessivi, 256 globali registry,
2048 eventi, 512 byte per metadata ignorato, nome ASCII alfanumerico/trattino
1–63 byte. Dimensioni 1–65535, refresh 1–2000000 mHz, scale256 1–8192;
coordinate int32, trasformazioni 0–7. Dimensioni nulle e coordinate nulle sono
sempre coppie. Modalità corrente deve appartenere alla propria uscita; nomi e
IDs non possono duplicarsi. Eventi invalidi, perdita di head/mode/manager o
snapshot non terminato da `done` falliscono senza lista parziale. `done` è un
confine di osservazione del provider, non un lock o una misura fisica.

Deadline monotona 2 s, alarm esterno 12 s del helper, runner Qt 4 s e output
128 KiB. Il client Wayland ha buffer massimo 128 KiB; i limiti non attestano
latenza hardware o arresto di un compositor/driver. Nessun polling/retry dopo
lo snapshot. Compilazione `SYSTEM_WAYLAND_OUTPUTS=OFF`: risposta unavailable
esplicita senza Wayland; altrimenti libwayland-client >=1.23 e wayland-scanner.
Le altre funzioni System restano headless; nessun server grafico richiesto.

Sessione produzione: UID/eUID e GID/eGID uguali, directory canonica
`/run/user/<uid>` owner 0700, `XDG_RUNTIME_DIR` esattamente uguale, nome
`WAYLAND_DISPLAY` come singolo componente bounded. Nessun default indovinato,
path assoluto o `WAYLAND_SOCKET` ereditato. Socket Unix stream owner verificato,
no symlink, connessione nonblocking tramite directory mantenuta aperta,
SO_PEERCRED stesso UID e ricontrollo identità del nodo. Non è un'attestazione
dell'eseguibile del compositor né una prova di seat/logind. Un altro processo
con lo stesso UID rimane entro il confine di fiducia. Runtime non canonici
restano indisponibili, non vengono cercati percorsi alternativi.

Il runner Qt dedicato trasmette soltanto il contesto Wayland bounded e locale
C.UTF-8; non amplia l'ambiente o l'autorità del runner Audio. Argv di sola
lettura fissi, stdin/stderr nulli, process group, PDEATHSIG, limiti e cleanup.
Nessun SBP1, dumpability o stato segreto viene modificato. Busy/pending vietano
concorrenza e hide; unload resta vietato. Snapshot e draft luminosità persistono
alla navigazione; un refresh monitor non cancella uncertainty preesistente.

## Perché i cambi di monitor restano disabilitati

Esame statico del checkout Synapse Hyprland al commit
`f8504d06631de232571eb5859ac72bb860bd6b73`, non del compositor target:

- `src/managers/ProtocolManager.cpp` registra OutputManagement v4.
- `src/protocols/OutputManagement.cpp::applyTestConfiguration(true)` è uno stub
  che ritorna true, non una validazione hardware.
- Il callback `setDisableHead` scrive immediatamente `m_monitorStates` del
  manager e chiama `scheduleReload()`, prima di `test`/`apply`. Pertanto costruire
  un cosiddetto piano tramite configuration **non è non-mutante nel pin**.
- `create_configuration` riceve il serial ma non lo valida in questo percorso.
- Apply salva override per manager e programma reload; `getOutputStateFor`
  sceglie il primo manager con uno stato per quel nome. Ordine, altri client e
  durata della connessione incidono sull'ownership: non è una lease esclusiva.
- `MonitorRuleManager::ensureMonitorStatus()` può loggare un fallimento e
  continuare; lo scope guard emette comunque `stateReloaded`. L'handler invia i
  successi pendenti. La reply da sola non dimostra l'applicazione richiesta.
- La distruzione del manager rimuove gli override, ma in questo percorso non
  pianifica un ripristino. Chiudere il client non è rollback qualificato.

Sono **rilievi sorgente**, non bug riprodotti live. Protocollo XML e sorgenti
osservati/hash sono conservati in `.work/display-outputs/upstream/`; nessun codice
C++ Hyprland è copiato nel runtime C MIT. Il solo XML redistribuito in
`system/protocols/` resta byte-identico con copyright/licenza upstream integra.

Per abilitare risoluzione/scala/layout servono un provider esatto qualificato,
piano realmente locale/read-only, identità e concorrenza, apply/test e readback
conservativi, più recupero **indipendente dal timer QML e dalla vita della GUI**.
Il recuperatore deve possedere deadline e snapshot originale prima di mutare,
resistere a GUI crash/hang/EOF e negare conferme tardive; non deve sovrascrivere
una scelta terza/hotplug né riprovare alla cieca. Morte del recuperatore,
compositor/driver bloccato, logout/suspend e guasti fisici richiedono limiti e
percorso di emergenza dichiarati. Un watchdog con la stessa autorità difettosa
non risolve da solo questi gate. Nessun nuovo servizio è introdotto qui.

## Qualifica

14 test C con sottocasi, 24 scenari renderizzati en_US/it_IT/ar e decoder Qt:
fixture privata del protocollo wire Wayland e pipeline QML→Qt→CLI C pubblico→
helper C; non un compositor/hardware reale. Totale con Bluetooth/rfkill: 174
scenari/522 risultati Qt inclusi lifecycle. Contratti e motori precedenti invariati.

LSan ha rilevato proxy Wayland orfani nei rami di rifiuto: distruggere un proxy
prima di consumare gli eventi già demarshallati può perdere i figli o riferimenti
ancora accodati. Corretto conservando proxy e listener fino al termine del dispatch
pendente; nessun nuovo read dopo l'errore. Lo spazio di cleanup è fisso e derivato
da 128 KiB / 12 byte minimi per evento new_id, distinto dai limiti del modello
8/64/128. I proxy rifiutati non diventano righe né capacità. Gli intermedi LSan
sono conservati, senza esclusioni/soppressioni. Questo non è un fuzzing completo
del parser libwayland o una qualifica di tutti i percorsi di errore della libreria.

Riferimento documentale API: `wayland-client.c` tag upstream 1.23.0, scaricato
con limiti da GitLab freedesktop e hashato in `.work/display-outputs/upstream/`.
Non è il sorgente attestato della libwayland locale 1.26.0 né del target. Specifica
ownership fd anche su errore di connect, distruzione manuale dei proxy, buffer
massimo e new_id creati prima dei callback. Nessun codice della libreria è copiato. Build GCC/Clang, sanitizer, decoder,
locale, lifecycle, regressioni Bluetooth/rfkill e Audio sono raccolti in una
nuova directory; le ricevute dev1–dev7 e la staging storica restano intatte.
Vedere `.work/display-outputs/qualification/receipt.json` per prove effettivamente
completate. Produzione socket/seat, implementazione target, rendering nativo,
ISA/closure, packaging e tutti i cambi monitor/recupero restano non qualificati.
