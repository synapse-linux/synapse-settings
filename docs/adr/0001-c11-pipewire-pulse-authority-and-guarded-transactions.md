<!-- SPDX-License-Identifier: MIT -->
# ADR-0001: C11 PipeWire-Pulse Authority and Double-Preflight Compensated Transactions

- **Status:** Accepted
- **Date:** 2026-09-19
- **Supersedes:** None

## Context

Desktop audio settings span default device selection, per-endpoint/per-stream volume and mute controls, existing-stream moves, and card profile / endpoint port switching. Exposing raw PipeWire-Pulse names, backend indexes, or unrestricted setters to GUI presentation layers creates drift, cross-owner retargeting, shell-injection, and silent partial-mutation hazards.

## Decision

1. Keep all PipeWire-Pulse inspection and mutation authority inside the headless C11 `synapse-settings` core (`src/audio.c`, `src/audio_control.c`, `src/audio_profile_port.c`), invoking only fixed absolute `/usr/bin/pactl` argv in isolated process groups (`PDEATHSIG=SIGKILL`, null stdin/stderr, 2 s capture deadline, 1 MiB strict JSON ceiling, whole-group cleanup on exit/error/timeout).
2. Publish only stable opaque identities (`output-…`, `input-…`, `card-…`, owner-scoped `profile-…`/`port-…`, bounded `playback-N`/`recording-N` stream tokens); never expose raw PipeWire names, PIDs, command lines, or setter argv to QML.
3. Enforce a two-step read-only `plan-*` and explicitly acknowledged apply model across every mutation family (`synapse-settings/audio-default/v1`, `audio-control/v1`, `audio-existing-stream-move/v1`, `audio-profile-port/v1`):
   - Bind each plan to an opaque cohort capturing target identity, backend index, exact original/requested state (and same-UID process executable + `/proc/PID/stat` start time for streams).
   - Cap requested volume at `0–100%` (no software amplification), carrying originals up to `999%` solely for exact rollback.
   - Repeat preflight twice before issuing at most one fixed setter (never retry an uncertain write).
   - Require fresh software-model postflight verification before claiming `Applied`.
   - Attempt at most one exact-original compensation only after freshly re-proving the same target identity and unchanged observed postflight value; never overwrite an external restoration, an intervening third state, or an unavailable original choice.
4. Keep transaction families separate without introducing a generic callback registry or mutation engine; state `stateAuthority=pipewire-pulse-model`, `hardwareReadback=false`, and `hardwareExactRollback=false` explicitly.

## Consequences

- **Positive:** CLI and GUI share identical safety invariants; partial or raced mutations cannot silently report success or overwrite external changes; every contract is validated with strict Draft 2020-12 JSON schemas before `json-c` and Qt decoding.
- **Negative / Trade-offs:** Higher per-transaction subprocess capture latency (requiring transaction-aware outer Qt timeouts up to 2 minutes) and explicit refusal on stale cohorts requiring user re-confirmation.
- **Verification:** Covered by `tests/audio-units-run.py`, `tests/run.sh`, `tests/audio-control-run.sh`, `tests/audio-profile-port-run.sh`, `tests/audio-profile-port-production-boundary.sh`, and `tests/elf-isa-boundary.sh` (offline fixture qualification only; live hardware acceptance remains a separate gate).
