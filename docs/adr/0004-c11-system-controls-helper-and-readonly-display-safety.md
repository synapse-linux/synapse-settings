<!-- SPDX-License-Identifier: MIT -->
# ADR-0004: C11 `system-controls` Helper and Read-Only Display Mode Safety

- **Status:** Accepted
- **Date:** 2026-09-19
- **Supersedes:** None (`sections/v2` schema retained as frozen legacy; runtime emits `sections/v3`)

## Context

Extending Settings from four sections to seven (`layers`, `audio`, `input`, `themes`, `bluetooth`, `display`, `power`) requires integrating BlueZ, systemd-logind, PowerProfiles, UPower, Linux `/dev/rfkill`, and Wayland output state without introducing new background policy daemons, weakening Audio boundaries, or risking unrecoverable display blackouts.

## Decision

1. Advance the section registry to `synapse.settings.sections/v3` (seven lazy sections) while preserving `sections/v2` unchanged as a historical schema and keeping Audio code/contracts untouched.
2. Implement System domain authority as an isolated CMake subproject (`system/`) producing a headless C11 helper at `/usr/lib/synapse-settings/system-controls` (`libsystemd`, `json-c`, OpenSSL Crypto, `libwayland-client`). The public `synapse-settings system ...` dispatcher validates helper ownership/permissions (regular file, root-owned, non-group/world-writable, non-setuid/setgid, executable) and delegates via `execv`, preserving PID, process group, and `PDEATHSIG`.
3. Reuse existing OS services on fixed `/run/dbus/system_bus_socket` with `auto_start=0` and `allow_interactive_authorization=0` — adding no BlueZ/power/rfkill background daemons:
   - **Bluetooth:** Separate typed contracts for inventory, caller-scoped interruptible 5 s scan (`scan-cancel/v1` fd), outgoing pairing (ephemeral per-operation `KeyboardDisplay` agent, protected `SBP1` fd with `SO_PEERCRED` PID/parent check, `sd_bus_message_sensitive`, and `PR_SET_DUMPABLE=0`), connect/trust/radio controls, explicit destructive `forget`, device `block/unblock`, and independent `/dev/rfkill` diagnostics + single-index software unblock (`openat2` with `RESOLVE_BENEATH | RESOLVE_NO_MAGICLINKS | RESOLVE_NO_XDEV`; never `CHANGE_ALL`/`TYPE_ALL`).
   - **Display:** Keep logind/sysfs backlight separate from monitor inventory. Query Wayland outputs strictly read-only via `zwlr_output_manager_v1` (v1–v4, `wl_display_connect_to_fd`, `SO_PEERCRED`). **Disable all mode, layout, scale, refresh, and enable/disable mutations** because the studied compositor pin stubs `configuration.test` and can schedule reloads prior to `apply`, and GUI-independent recovery is not yet qualified.
   - **Power:** Keep manual PowerProfiles selection, confirmed `BatteryAware` toggling (refused when holds are present/unknown), and explicit read-only UPower physical battery inventory (excluding `GetDisplayDevice` aggregate and UPS/peripherals; distinguishing unsupported vs unknown charge-protection thresholds) in separate contracts.
4. Keep mutation uncertainty conservative: errors after an attempted write, timeouts, or incoherent readbacks latch an `uncertain` state across refreshes without auto-retry or silent clearing.

## Consequences

- **Positive:** Prevents GUI-induced display blackouts, avoids daemon sprawl and conflicting policy owners, isolates secret pairing handling, and keeps Audio completely decoupled from System evolution.
- **Negative / Trade-offs:** Monitor layout/resolution/scale configuration remains unavailable until a GUI-independent rollback/restore gate is qualified; pairing's `PR_SET_DUMPABLE=0` prevents LSan leak tracing on the pairing path; `system-controls` currently exhibits a workstation linker `ISA needed` note up to `x86-64-v4` and requires a baseline build before target packaging.
- **Verification:** Covered by `system/test-source.py`, 11/11 headless and 21/21 GUI-enabled isolated `dbus-run-session` / synthetic-Wayland / synthetic-rfkill CTests in `system/CMakeLists.txt` (offline qualification only).
