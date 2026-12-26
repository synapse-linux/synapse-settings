<!-- SPDX-License-Identifier: MIT -->
# ADR-0005: Reusable QML Modules Over `QQuickStyle::Basic`

- **Status:** Accepted
- **Date:** 2026-09-19
- **Supersedes:** None

## Context

Synapse Settings must run both as a standalone Qt Quick desktop application (`synapse-settings-gui`) and embedded inside a desktop shell host (full Settings panel sections and Audio popup surface) without coupling feature QML to Quickshell-specific imports, desktop-style variability, or backend transport logic.

## Decision

1. Package presentation-only QML and thin typed C++/Qt adapters as two reusable Qt 6 QML modules:
   - `Synapse.Settings.Audio 1.0` (`libsynapse_settings_audio_qml.so`, engine-owned `AudioBackend` singleton, `AudioSettings`, `AudioSettingsSection`, `AudioShellHost`, `AudioPopupHost`, plus six internal retained views).
   - `Synapse.Settings.System 1.0` (`libsynapse_settings_system_qml.so`, `SystemSection`, `SystemPairingCard`, `SystemStrings`, `BluetoothPairing`, governed by the frozen `system/manifest.json` integration profile).
2. Keep `QQuickStyle::Basic` as the deterministic Qt Controls substrate and build the visible product surface from Synapse-owned controls (`AudioCard`, `AudioButton`, `AudioSlider`, `AudioComboBox`, `AudioSectionHeading`, `AudioDialog`, `AudioSpinBox`, and System equivalents) using injected host-neutral theme tokens. Standalone Settings owns `SettingsTheme` (`synapse.theme.current/v3` via trusted fixed paths, 16 KiB / 1.2 s bounds, WCAG relative-luminance accent foregrounds, live repaint without backend recreation).
3. Keep feature QML strictly presentation-only: allow only `QtQuick*` and the module's own import; prohibit `Quickshell*`, `JSON.parse`, `QProcess`, `/proc`, `pactl`, `D-Bus`, cohorts, acknowledgements, and raw provider names. Production plugins hardcode `/usr/bin/synapse-settings`; fixture overrides exist solely in separately compiled test plugins.
4. Use lazy first-activation loading, retained content on hide, and explicit surface permission queries (`surfaceApi`, `contentLoaded`, `contentReady`, `requestHide()`, `canUnload`, `requestUnload()`) so navigation and theme updates preserve selection, scroll/focus, drafts, and active confirmation/uncertainty latches.
5. Embed all 64 pinned Synapse GUI locale catalogues as module-owned Qt resources (`en_US` and `it_IT` complete; 62 unfinished catalogues falling back deterministically per-message to `en_US`, with RTL mirroring and no global translator interference between modules).

## Consequences

- **Positive:** One feature QML codebase serves standalone and shell-hosted surfaces identically; deterministic styling across environments; strict compile-time and static boundary enforcement (`qml-module-boundary.sh`, `qmllint --max-warnings 0`, `system/test-source.py`).
- **Negative / Trade-offs:** Retaining instantiated content across tab switches has an unmeasured target-host memory/GPU cost; cooperative `requestHide()` / `requestUnload()` queries cannot prevent forced external host reload or process termination; full shared Synapse graphical plugin manifest/discovery remains separate future work.
- **Verification:** Covered by `qmllint --max-warnings 0`, `tests/qml-module-boundary.sh`, `tests/qml-module-run.sh`, `tests/localization-run.py`, `test-audio-adapter`, `test-settings-theme`, `tst_audio_popup_host.qml`, and 21/21 GUI-enabled System CTests (offscreen Qt qualification; native rendering remains a separate gate).
