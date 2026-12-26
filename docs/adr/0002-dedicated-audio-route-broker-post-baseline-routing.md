<!-- SPDX-License-Identifier: MIT -->
# ADR-0002: Dedicated Audio Route Broker for Post-Baseline New-Stream Routing

- **Status:** Accepted
- **Date:** 2026-09-19
- **Supersedes:** None

## Context

Per-application output and input routing policies must persist cleanly without requiring an always-running GUI and without unexpectedly hijacking already active audio streams when settings change, devices hotplug, or a daemon restarts. Mixing policy persistence with ambient stream reconciliation also blurs what a policy write actually proved.

## Decision

1. Split runtime new-stream enforcement into a separate headless C11 executable (`synapse-audio-route-broker`, compiled without `audio_profile_port.c` or GoXLR bridges) backed by a hardened, disabled-by-default systemd user unit (`data/synapse-audio-route-broker.service`).
2. Persist rules privately in `$XDG_CONFIG_HOME/synapse/audio-route-policy-v1.json` (mode `0600`, `O_NOFOLLOW`, atomic write/fsync/rename/dir-fsync, capped at 128 rules). Persist only canonical exact executable paths or component-safe directory prefixes (never unstable PIDs or process-name strings), resolving deterministically per direction: exact executable > longest matching directory prefix > current system default.
3. On broker startup (`--foreground`), subscribe via fixed `/usr/bin/pactl subscribe`, capture the active-stream baseline, and act exclusively on later unseen `new` sink-input / source-output events. Baseline streams, `change` events, policy edits, endpoint hotplug, and broker restarts never migrate active streams; system-default resolution issues no move.
4. Keep existing-stream movement completely outside the broker as an explicit, one-stream Settings transaction (`plan-stream-move` / `move-stream`) that never creates a durable rule.
5. Publish broker runtime state strictly read-only over an owner-private `AF_UNIX` socket (`$XDG_RUNTIME_DIR/synapse/audio-route-broker-v1.sock`, mode `0600` in a mode-`0700` directory, serialized with a mode-`0600` advisory lock, verifying same-UID peers with `SO_PEERCRED`). Accept only `status-v1\n` and expose no mutation or raw provider data. Policy write receipts continue to report `routingApplied=false`.

## Consequences

- **Positive:** Strict separation between policy persistence, active-stream consent, and new-stream automation; Settings can show honest `Active`, `Inactive`, and `Unavailable` states without gaining daemon control authority; broker runs under `ProtectSystem=strict`, `RestrictAddressFamilies=AF_UNIX`, `MemoryDenyWriteExecute=yes`, and `UMask=0077`.
- **Negative / Trade-offs:** Users who expect saving a rule to immediately move an already playing stream must either restart the stream or use the explicit per-stream move confirmation.
- **Verification:** Covered by `tests/broker-run.sh` (baseline, race, PID reuse, stale/symlink/loose-mode socket, timeout, partial compensation) and `tests/elf-isa-boundary.sh`; service enablement and live activation remain separate deployment gates.
