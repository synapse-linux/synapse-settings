<!-- SPDX-License-Identifier: MIT -->
# ADR-0006: Per-Session Network Isolation Without Global Routing Mutation

- **Status:** Accepted
- **Date:** 2026-12-26
- **Supersedes:** None (extends S1.1 NetworkManager authority under `synapse-settings network session ...`)

## Context

Users of Synapse Linux need to run concurrent shells or application windows over distinct network transports in parallel — for example, one shell over a corporate VPN, another over Tor (`SOCKS5h` / `.onion`), and a third over the direct host link — without altering the host's global routing table (`table main`) or causing silent clearnet fallback when a selected transport disconnects.

Linux offers several isolation primitives with different privilege, compatibility, and leak-prevention properties:

1. **Per-process `SOCKS5h` proxy environment + RFC 1929 stream isolation + fail-closed `exec` wrapper (unprivileged):**
   - Requires zero root privileges and makes zero changes to host routing tables.
   - Enforces Tor remote DNS resolution (`ATYP = 0x03`, `socks5h://`) and per-session RFC 1929 credentials (`IsolateSOCKSAuth`) for proxy-aware tools and shells.
   - Cannot intercept raw sockets from non-proxy-aware binaries on its own.
2. **Linux network namespaces (`ip netns`) (requires `CAP_NET_ADMIN`):**
   - Moves or creates dedicated interfaces (`wg*`, `veth*`, virtual bridges) inside an isolated network namespace with its own routing table and DNS resolver.
   - Strongest kernel-level isolation against raw socket and DNS leaks, but requires a privileged broker/helper and namespace-aware VPN lifecycle integration.
3. **cgroup v2 + `fwmark` policy routing (`BPF_CGROUP_INET_SOCK_CREATE` / `SO_MARK` + `ip rule` + alternate routing tables) (requires `CAP_NET_ADMIN` / `CAP_BPF`):**
   - Marks sockets of a session's cgroup and routes them through per-profile policy tables without mutating `table main`, paired with `nftables` kill-switch rules to block clearnet egress if the target interface drops.
4. **Interface binding (`SO_BINDTODEVICE` / `IPV6_PKTINFO` / zone-qualified link-local) (unprivileged for link-local scope IDs; `CAP_NET_RAW`/`CAP_NET_ADMIN` for `SO_BINDTODEVICE`):**
   - Binds Thunderbolt point-to-point or VPN tunnel traffic explicitly to a target interface without adding host-wide default routes.

## Decision

1. **Bounded C11 session-network authority (`src/session_network.c`):**
   - Persist per-profile and per-session/window assignments privately in canonical JSON (`session-network.json`, mode `0600`, `O_NOFOLLOW`, atomic `fsync` + `rename`).
   - Support four explicit profile kinds: `direct`, `vpn`, `thunderbolt`, and `tor`.
   - Enforce **`failClosed: true` by default**: if the selected VPN service/interface, Thunderbolt interface, or Tor SOCKS5 proxy is disconnected or unavailable at resolution or launch time, `synapse-settings network session resolve` / `check-dest` / `exec` **fail closed** (exit status `3`, `admitted: false`) instead of falling back silently to clearnet.
   - Always surface live availability (`connected` | `disconnected` | `unavailable`) and an explicit machine-readable `reason` code.
2. **Honest, layered isolation mechanism (distinguishing Implemented vs Planned):**
   - **Implemented & tested (Phase 1 — unprivileged, zero host routing mutation):**
     - **Tor profiles:** real non-blocking TCP + SOCKS5 RFC 1928 read-only probe against loopback `127.0.0.1` / `::1` (e.g., ports `9050` / `9150`) verifying RFC 1929 (`0x02`) or No-Auth (`0x00`) readiness; mandatory remote DNS (`ATYP = 0x03`, `socks5h://`); deterministic per-session RFC 1929 credentials derived from `(sessionId, profileId)` via SHA-256 for Tor `IsolateSOCKSAuth`; `.onion` destinations permitted **only** on `tor` profiles; loopback, RFC 1918 LAN, link-local, ULA, `localhost`, and `.local` (mDNS) destinations blocked fail-closed unless an explicit per-profile `allowLocalException` opt-in is configured.
     - **VPN profiles:** read-only discovery of NetworkManager VPN/WireGuard/TUN connections over `sd-bus` (`auto_start=0`, conceptual parity with `nmcli -t -f NAME,TYPE connection show` on Linux and `scutil --nc list` on macOS) combined with live kernel interface inspection (`getifaddrs` + `/sys/class/net` for `wg*`, `tun*`, `tap*`, `tailscale*`, `ppp*`); optional explicit interface binding; connected state required; never mutates system VPN credentials.
     - **Thunderbolt profiles:** read-only discovery of `thunderbolt*`, `tb*`, and `bridge*` interfaces with live link state and MTU; optional peer validation restricted to link-local IPv4 (`169.254.0.0/16`) or IPv6 (`fe80::/10`) with a **mandatory explicit zone ID** (`%<iface>`); optional `mtuHint` (`1280..65535`). Explicit contract invariant: physical proximity never substitutes for service-level authentication or pairing (`physicalProximityAuthenticates: false`).
     - **Fail-closed `exec` wrapper:** validates live transport availability, exports only session-scoped environment variables (`ALL_PROXY`/`HTTPS_PROXY`/`HTTP_PROXY` with `socks5h://` + RFC 1929 auth and empty `NO_PROXY` for Tor; `SYNAPSE_NET_*` metadata/interface hints for VPN/Thunderbolt/Direct), and invokes an absolute binary directly via `execv` (never `/bin/sh`).
   - **Implemented & Offline-Tested (Phase 2 — privileged kernel enforcement helper `synapse-session-net-helper`):**
     - Dedicated C11 helper (`src/session_net_helper.c`, schema `synapse.settings.session-net-kernel/v1`) deriving isolated routing tables (`52000..52999`, never `254`/`main`), `fwmark` (`0x5300..0x53FF`), `blackhole` kill-switch fallback rules, and per-profile `nftables` `cgroupv2` confinement tables (VPN egress confinement, Thunderbolt link-local confinement, and Tor loopback-only SOCKS5 kill-switch blocking direct clearnet/DNS leaks even from non-proxy-aware processes).
     - Enforces anti-TOCTOU `planSha256`, exact `--ack synapse-settings/session-net-kernel/v1`, live `CAP_NET_ADMIN` check via `/proc/self/status` `CapEff`, and shell-free `fork+execv` to allowlisted `ip`/`nft` binaries.
     - Live execution with real `CAP_NET_ADMIN` on a target kernel remains a separate target qualification gate; Phase 1 unprivileged sessions continue to report `kernelEnforced: false` until attached to a live Phase 2 helper cgroup.
3. **Thin typed Qt6 boundary (`gui/session_network_adapter.{h,cpp}`):**
   - Follows `AGENTS.md`: exposes bounded projections of profiles, live availability, discovered VPN/Thunderbolt/Tor endpoints, and session assignments while keeping raw RFC 1929 proxy credentials and argv construction outside QML.

## Consequences

- **Positive:** Parallel shells can operate concurrently on VPN, Tor, Thunderbolt, and Direct profiles without altering host-wide routing; fail-closed behavior prevents silent clearnet leaks on transport drop; `.onion` and LAN/mDNS leak policies are strictly enforced in C11 and tested end-to-end; zero root privileges or new background daemons are required for Phase 1.
- **Negative / Trade-offs:** Phase 1 unprivileged mode enforces proxy routing only for proxy-respecting tools (`ALL_PROXY` / `socks5h://`) and launch-time fail-closed admission for VPN/Thunderbolt; kernel-level packet confinement for arbitrary raw-socket binaries awaits Phase 2 (`ip netns` / `cgroupv2` + `fwmark` helper) and is transparently reported as `kernelEnforced: false`.
- **Verification:** Covered by `tests/session-network-run.py` (real local RFC 1928/1929 mock SOCKS5 server, `dbus-run-session` fake NetworkManager VPNs, synthetic kernel VPN/Thunderbolt interfaces, parallel 3-session isolation, fail-closed `exec` rejection, `.onion` & LAN/mDNS/IPv4-mapped-IPv6 blocking) and Qt6 `QTest` `tests/test_session_network_adapter.cpp`, plus GCC/Clang `-Werror`, ASan/UBSan, `gcc -fanalyzer`, `elf-isa-boundary.sh`, and `license-check`.
