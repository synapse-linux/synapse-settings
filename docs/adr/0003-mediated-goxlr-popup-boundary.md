<!-- SPDX-License-Identifier: MIT -->
# ADR-0003: Mediated GoXLR Popup Boundary Without Direct USB Ownership

- **Status:** Accepted
- **Date:** 2026-09-19
- **Supersedes:** Historical Alpha 9 read-only GoXLR v1 status contract (retired in `1.1.0-alpha.1`)

## Context

Users expect quick popup access to core mixer faders, mutes, cough mute, headphones, and Line Out from Audio Settings, while hardware USB protocol handling, profile ownership, and full mixer UI belong to the separate `synapse-goxlr` project. Giving Settings direct USB access or implicit provider-start authority would duplicate hardware ownership and violate independent activation gates.

## Decision

1. Retain `synapse-goxlr` as the sole hardware/provider authority. Settings interacts exclusively via fixed absolute `/usr/bin/synapse-goxlr` invocations in `src/audio_goxlr_status.c` (no shell, isolated process group, 3 s deadline for status/presence/plan, 12 s for apply, 65 536-byte cap).
2. Decode only the strict `synapse.goxlr.provider-status/v3` contract and emit the redacted Settings-owned `synapse.settings.audio-goxlr-status/v2` projection (at most one ready device, four assigned faders, two-state mute, toggle-mode cough mute, headphones, Line Out, and eleven independent capability booleans; stripping device token, generation, profile identity, and routing state).
3. Keep USB presence distinct from provider activity: after `Inactive` or `Failed` status only, Settings may run a separate read-only `inventory --format json` probe to populate `presenceKnown` and `devicePresent`. Opening or refreshing Settings never starts `provider-serve`.
4. Mediate the eleven fixed popup controls through `plan-goxlr-control` and `set-goxlr-control`, requiring `synapse-settings/audio-goxlr-popup/v1` and translating to `synapse-goxlr/popup-control/v1` strictly inside C11. Preserve `provider-profile-model` authority and explicitly declare `hardwareReadback=false` and `hardwareExactRollback=false`; never retry an uncertain write.
5. Keep launching the full mixer UI (`/usr/bin/synapse-goxlr gui`) inside C++ (`AudioAdapter::openGoxlrMixer`), never from QML; omit the GoXLR bridge entirely from `synapse-audio-route-broker`.

## Consequences

- **Positive:** Single hardware owner, zero USB protocol duplication in Settings, explicit capability gating per control, and clean typed degradation when `synapse-goxlr` is absent or inactive.
- **Negative / Trade-offs:** Requires coordinated contract versioning between Settings and GoXLR (`provider-status/v3` + popup control contracts); conservative Settings decoders reject unknown exceptional provider receipt variants without retrying.
- **Verification:** Covered by `tests/audio-goxlr-status-run.sh`, `tests/audio-goxlr-production-boundary.sh`, Qt/QML popup tests (`tst_audio_popup_host.qml`), and 29 cross-project C-to-C fixture cases in `tests/goxlr-native-contract-run.py` (offline qualification only; live USB and audibility remain separate gates).
