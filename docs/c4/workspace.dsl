// SPDX-License-Identifier: MIT
workspace "Synapse Settings" "Architecture model for Synapse Settings (Audio Alpha 11 + System dev11)" {

    !identifiers hierarchical

    model {
        user = person "Desktop User / Operator" "Configures Audio devices, application routing policies, GoXLR popup controls, Bluetooth, Display backlight/inventory, and Power settings via CLI or Qt Quick GUI."
        shellHost = softwareSystem "Synapse Desktop Shell" "Optional host compositor/shell embedding Synapse.Settings.Audio and Synapse.Settings.System QML modules and injecting host theme tokens." "External"

        synapseSettings = softwareSystem "Synapse Settings" "CLI-first C11 settings backend, separate C11 new-stream Audio route broker, C11 system-controls helper, and lazy presentation-only Qt Quick / QML surfaces." {
            cliCore = container "synapse-settings CLI Core" "Authoritative C11 executable owning section registry v3, layer/Docker inventory, PipeWire-Pulse guarded transactions, private policy persistence, GoXLR popup mediation, and fixed execv dispatch to system-controls." "C11 / libsynapse-core / json-c" {
                audioEngine = component "Audio Inventory & Control Core" "audio.c, audio_control.c, audio_profile_port.c — opaque identities, double preflight, postflight, and guarded compensation." "C11"
                policyStore = component "Audio Route Policy Engine" "audio_policy.c — mode-0600 atomic canonical JSON rules and deterministic precedence resolution." "C11"
                brokerClient = component "Broker Status Client" "audio_broker_status.c — bounded read-only status-v1 AF_UNIX client with SO_PEERCRED check." "C11"
                goxlrBridge = component "GoXLR Mediation Bridge" "audio_goxlr_status.c — fixed-path provider-status/v3 decoder, read-only USB presence probe, and 11-control popup plan/apply translator." "C11"
                systemDispatch = component "System Controls Dispatcher" "synapse_settings.c — validates root-owned non-setuid helper and delegates via execv preserving PID/PGID/PDEATHSIG." "C11"
            }
            routeBroker = container "synapse-audio-route-broker" "Separate C11 user process subscribing to PipeWire-Pulse new-stream events post-baseline and serving read-only status-v1 over an owner-private AF_UNIX socket." "C11 / AF_UNIX / systemd user unit"
            systemHelper = container "system-controls Helper" "Headless C11 executable under /usr/lib/synapse-settings/system-controls owning Bluetooth (D-Bus, ephemeral pairing agent + SBP1 fd, /dev/rfkill), Display (logind backlight + read-only Wayland outputs), and Power (PowerProfiles + read-only UPower batteries)." "C11 / libsystemd / json-c / OpenSSL / libwayland-client"
            standaloneGui = container "synapse-settings-gui" "Standalone Qt 6 Quick host embedding AudioSettings, AudioAdapter, localization (64 locales), and SettingsTheme (strict live synapse.theme.current/v3 loader)." "C++17 / Qt 6 Quick / QQuickStyle::Basic"
            audioQmlModule = container "Synapse.Settings.Audio QML Module" "Reusable Qt 6 QML plugin (libsynapse_settings_audio_qml.so) exporting AudioBackend singleton, AudioSettings, AudioShellHost, AudioPopupHost, and Synapse-owned controls." "C++17 / Qt 6 QML"
            systemQmlModule = container "Synapse.Settings.System QML Module" "Optional Qt 6 QML plugin (libsynapse_settings_system_qml.so) exporting SystemSection and SystemPairingCard over fixed /usr/bin/synapse-settings system dispatch." "C++17 / Qt 6 QML"
            policyFile = container "Audio Route Policy Store" "User-private canonical JSON policy file ($XDG_CONFIG_HOME/synapse/audio-route-policy-v1.json, mode 0600, O_NOFOLLOW, atomic replace)." "Local File"
        }

        pipewire = softwareSystem "PipeWire-Pulse (/usr/bin/pactl)" "Session audio graph and endpoint/stream server accessed strictly via fixed absolute argv." "External"
        goxlrProvider = softwareSystem "Synapse GoXLR (/usr/bin/synapse-goxlr)" "Independent USB mixer provider queried read-only and mediated for 11 popup controls; never auto-started by Settings." "External"
        themeProvider = softwareSystem "Synapse Theme Provider (/usr/bin/synapse-theme)" "Optional standalone theme state provider emitting synapse.theme.current/v3 JSON." "External"
        systemDbus = softwareSystem "System D-Bus Services" "Existing BlueZ (org.bluez), systemd-logind, PowerProfiles, and UPower services contacted on fixed /run/dbus/system_bus_socket with auto-start disabled." "External"
        kernelRfkill = softwareSystem "Linux Kernel rfkill & Backlight" "/dev/rfkill character device and sysfs backlight/rfkill metadata checked under strict openat2/beneath guards." "External"
        waylandCompositor = softwareSystem "Wayland Compositor" "Existing Wayland display server queried read-only via zwlr_output_manager_v1 (v1–v4) without configuration mutation." "External"

        user -> synapseSettings.cliCore "Runs CLI queries and explicitly acknowledged plans/applies" "CLI / JSON / text"
        user -> synapseSettings.standaloneGui "Interacts with standalone Audio Settings window" "Qt Quick GUI"
        shellHost -> synapseSettings.audioQmlModule "Loads AudioShellHost / AudioPopupHost and injects theme tokens" "QML / Qt properties"
        shellHost -> synapseSettings.systemQmlModule "Loads SystemSection for Bluetooth, Display, and Power tabs" "QML / Qt properties"

        synapseSettings.standaloneGui -> synapseSettings.cliCore "Spawns fixed /usr/bin/synapse-settings (no shell, single-flight)" "QProcess / JSON"
        synapseSettings.standaloneGui -> themeProvider "Reads synapse.theme.current/v3 without PATH lookup" "Fixed-path process / JSON"
        synapseSettings.audioQmlModule -> synapseSettings.cliCore "Spawns fixed /usr/bin/synapse-settings audio ..." "QProcess / JSON"
        synapseSettings.audioQmlModule -> goxlrProvider "Launches /usr/bin/synapse-goxlr gui on explicit user click" "C++ fixed launcher"
        synapseSettings.systemQmlModule -> synapseSettings.cliCore "Spawns fixed /usr/bin/synapse-settings system ... (plus SBP1/cancel fds)" "QProcess / JSON / fd"

        synapseSettings.cliCore -> synapseSettings.systemHelper "Dispatches system subcommands after ownership/mode check" "execv"
        synapseSettings.cliCore -> synapseSettings.policyFile "Reads and atomically updates mode-0600 rules" "POSIX O_NOFOLLOW / fsync"
        synapseSettings.cliCore -> synapseSettings.routeBroker "Queries read-only status-v1 (same-UID peer verified)" "AF_UNIX socket"
        synapseSettings.cliCore -> pipewire "Reads inventory and applies guarded single-target setters" "Fixed-argv /usr/bin/pactl"
        synapseSettings.cliCore -> goxlrProvider "Queries provider-status/v3, inventory probe, and popup plan/apply" "Fixed-argv /usr/bin/synapse-goxlr"

        synapseSettings.routeBroker -> pipewire "Subscribes to new-stream events and executes post-baseline moves" "Fixed-argv /usr/bin/pactl"
        synapseSettings.routeBroker -> synapseSettings.policyFile "Reloads canonical route rules per unseen new stream" "POSIX O_NOFOLLOW"

        synapseSettings.systemHelper -> systemDbus "Queries/mutates BlueZ, logind backlight, PowerProfiles; reads UPower" "sd-bus (no autostart)"
        synapseSettings.systemHelper -> kernelRfkill "Reads Bluetooth rfkill switches and issues single-index soft unblock" "/dev/rfkill + openat2 sysfs"
        synapseSettings.systemHelper -> waylandCompositor "Reads output heads and advertised modes only" "zwlr_output_manager_v1 (read-only)"

        deploymentEnvironment "UserSession" {
            deploymentNode "Synapse Linux Desktop Host (x86-64-baseline)" "Linux / systemd user session + system bus" {
                deploymentNode "/usr/bin & /usr/lib/synapse-settings" "Read-only system binaries (staged via make install / CMake)" {
                    containerInstance synapseSettings.cliCore
                    containerInstance synapseSettings.routeBroker
                    containerInstance synapseSettings.systemHelper
                    containerInstance synapseSettings.standaloneGui
                }
                deploymentNode "/usr/lib/qt6/qml/Synapse/Settings" "Reusable Qt 6 QML modules" {
                    containerInstance synapseSettings.audioQmlModule
                    containerInstance synapseSettings.systemQmlModule
                }
                deploymentNode "$XDG_CONFIG_HOME/synapse & $XDG_RUNTIME_DIR/synapse" "Owner-private state (0700 dirs, 0600 files/sockets)" {
                    containerInstance synapseSettings.policyFile
                }
            }
        }
    }

    views {
        systemContext synapseSettings "SystemContext" "System context of Synapse Settings and external OS/provider boundaries." {
            include *
            autoLayout
        }
        container synapseSettings "Containers" "Container architecture separating C11 authority, broker, system helper, and lazy Qt/QML presentation." {
            include *
            autoLayout
        }
        component synapseSettings.cliCore "CliCoreComponents" "Internal C11 modules inside synapse-settings." {
            include *
            autoLayout
        }
        deployment synapseSettings "UserSession" "Deployment" "Runtime process, filesystem, and IPC deployment layout." {
            include *
            autoLayout
        }
    }
}
