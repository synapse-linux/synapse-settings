<!-- SPDX-License-Identifier: MIT -->
# Synapse Settings

[![License: MIT](https://img.shields.io/badge/license-MIT-blue.svg)](LICENSE)

CLI-first C11 settings backend, separate C11 new-stream Audio route broker, and lazy Qt Quick / QML presentation modules for Synapse Linux (`1.1.0-alpha.1` Audio Alpha 11 + `0.1.0-dev11` System controls candidate).

> **Maturity & Qualification:** Offline-qualified source candidate (`584cdf7`). All Audio, broker, GoXLR native-fixture, and System (`bluetooth`, `display`, `power`) test suites pass in isolated offline environments without host devices, buses, or live mutations. Installation, canonical packaging, service enablement, native rendering, and physical hardware acceptance remain separate gates.

## Key Features

- **Authoritative C11 Audio core (`synapse-settings audio`)** — bounded PipeWire-Pulse inventory, guarded default-device selection, one-target volume (0–100%) and mute, existing-stream moves, and card-profile / endpoint-port transactions with double preflight, software-model postflight, and guarded exact-original compensation.
- **Dedicated new-stream route broker (`synapse-audio-route-broker`)** — enforces private per-application output/input rules (exact executable > longest directory prefix > system default) only for post-baseline new streams; publishes read-only status over an owner-private `AF_UNIX` socket.
- **Mediated GoXLR popup boundary** — fixed-path read-only `provider-status/v3` inspection, separate read-only USB presence probe (never starts the provider), and eleven separately planned/acknowledged popup controls (`synapse-settings/audio-goxlr-popup/v1`).
- **System controls candidate (`system/`, `dev11`, `sections/v3`)** — headless C11 `system-controls` helper over `libsystemd`, `json-c`, OpenSSL, and `libwayland-client` for Bluetooth (interruptible 5 s discovery, outgoing pairing via ephemeral agent + `SBP1` fd, connect/trust/radio, forget, block/unblock, `/dev/rfkill` diagnostics/unblock), Display (logind backlight + explicit read-only `zwlr_output_manager_v1` monitor inventory with mode/layout changes disabled), and Power (PowerProfiles manual profiles, `BatteryAware`, and explicit read-only UPower battery inventory).
- **Reusable Qt 6 / QML modules** — presentation-only `Synapse.Settings.Audio` and `Synapse.Settings.System` modules over `QQuickStyle::Basic` with Synapse-owned controls, explicit host theme tokens, and strict standalone `synapse.theme.current/v3` live reload.
- **64-locale GUI coverage** — all 64 pinned Synapse release locales embedded and validated (`en_US` and `it_IT` complete; 62 alpha catalogues fall back deterministically per-message to `en_US` with RTL mirroring); CLI text output is deterministic `en_US`.

## Quick Start

### Prerequisites

- **Core & broker:** C11 compiler (GCC/Clang), `pkg-config`, `libsynapse-core.so.0`, `json-c`.
- **System helper (`system/`):** CMake >= 3.24, `libsystemd`, `json-c`, OpenSSL Crypto, `wayland-client >= 1.23`, `wayland-scanner`.
- **Optional GUI & tests:** Qt 6 (`Core`, `Gui`, `Qml`, `Quick`, `QuickControls2`, `Widgets`, `Test`), `moc`, `rcc`, `lrelease6`, `lupdate6`, `qmllint`, `qmltestrunner`, Python 3 (`PyGObject`, `jsonschema`), `dbus-run-session`.

### Build and Test

```bash
# Build and run the full offline gate (Audio core, broker, GUI, System CTests, ISA & license checks)
make CORE_ROOT=/path/to/staged-core clean all test-all

# Stage the reusable Audio QML module (does not install or activate anything)
make qml-module

# Build and test the System CMake subproject independently (headless or with Qt GUI)
make system-core test-system
make system-gui test-system-gui

# Verify SPDX and first-party MIT license gates
make license-check
```

### Common CLI Commands

```bash
build/synapse-settings sections --format json
build/synapse-settings audio inventory --format json
build/synapse-settings audio profile-port-inventory --format json
build/synapse-settings audio broker-status --format json
build/synapse-settings audio goxlr-status --format json
build/synapse-settings audio policy show --format json
build/synapse-audio-route-broker --probe --format json
build/synapse-settings-gui --locale it_IT
```

## Documentation

- **[User Manual](docs/usermanual/index.adoc)** — end-user guide for the `synapse-settings` CLI, Audio & broker policies, GoXLR popup controls, Bluetooth/Display/Power tabs, and troubleshooting.
- **[Architecture Documentation (arc42)](docs/arc42/arc42-template.adoc)** — system context, C4 views, runtime transactions, deployment boundaries, ADRs, ISO/IEC 25010 quality requirements, risks, glossary, and **Appendices** indexing all 16 domain, contract, and qualification documents.

## Contributing & Governance

- Engineering invariants, boundary rules, and test gates are defined in [AGENTS.md](AGENTS.md).
- Release and increment history is tracked in [CHANGELOG.md](CHANGELOG.md).

## License

First-party Synapse Settings source is licensed under the MIT License; see [LICENSE](LICENSE) and [docs/LICENSE-AUTHORITY.md](docs/LICENSE-AUTHORITY.md). Third-party libraries, protocols (including `system/protocols/wlr-output-management-unstable-v1.xml`), and external executables retain their own licenses and notices.
