<!-- SPDX-License-Identifier: MIT -->
# Per-Session / Per-Shell Network Isolation (`synapse-settings network session`)

This document is the technical specification and arc42 appendix companion for [ADR-0006](adr/0006-per-session-network-isolation.md). It maps directly to arc42 **§5 Building Block View**, **§6 Runtime View**, **§8 Cross-cutting Concepts**, **§11 Risks**, and **§12 Glossary**.

## 1. Implementation Status Matrix (Factual Scope)

| Capability | Status | Enforcement Layer | Verification Scope |
| :--- | :--- | :--- | :--- |
| Per-session/window profile store (`0600`, atomic) | **Implemented & Tested** | C11 core (`src/session_network.c`) | `tests/session-network-run.py`, ASan/UBSan |
| Fail-closed admission on disconnected transport | **Implemented & Tested** | C11 core (`resolve`, `check-dest`, `exec`) | `tests/session-network-run.py` (exit `3`, zero clearnet fallback) |
| VPN discovery (NM D-Bus + kernel `wg*`/`tun*`/`tap*`/`tailscale*`/`ppp*`) | **Implemented & Tested** | Read-only `sd-bus` (`auto_start=0`) + `getifaddrs`/sysfs | `dbus-run-session` fake NM + synthetic sysfs hooks |
| Thunderbolt discovery (`thunderbolt*`/`tb*`/`bridge*`, link-local peer + zone ID, MTU `1280..65535`) | **Implemented & Tested** | Read-only `getifaddrs`/sysfs + strict parser | Synthetic sysfs hooks + IPv4/IPv6 zone-ID negatives |
| Tor SOCKS5h probe (`127.0.0.1`/`::1`), `ATYP = 0x03`, RFC 1929 `IsolateSOCKSAuth`, `.onion` exclusivity, LAN/mDNS/loopback block | **Implemented & Tested** | Real TCP RFC 1928/1929 probe + C11 destination guard + `execv` proxy env | Live local mock SOCKS5 server in `tests/session-network-run.py` |
| Typed Qt6 bridge (`SynapseSessionNetworkAdapter`) & presentation QML (`SessionNetworkSection.qml`) | **Implemented & Tested** | C++17 Qt6 + QML (`gui/session_network_adapter.{h,cpp}`, `gui/qml/SessionNetworkSection.qml`) | Qt6 `QTest`, `qmllint --max-warnings 0`, `qmltestrunner` (`QT_QPA_PLATFORM=offscreen`) |
| Kernel-level packet confinement (`synapse-session-net-helper`: `cgroupv2` + `fwmark` isolated tables `52000..52999` + `blackhole` + `nftables` kill-switch) | **Implemented & Offline-Tested (live root/target qualification pending)** | Separate C11 helper (`src/session_net_helper.c`, `CAP_NET_ADMIN` checked via `CapEff`, anti-TOCTOU `planSha256`, `--ack`) | `tests/session-net-helper-run.py` (stub `ip`/`nft` `execv`, ASan/UBSan, `gcc -fanalyzer`, `clang -Werror`, ISA baseline) |

## 2. Profile Kinds & Validation Invariants

### Direct (`direct`)
- Uses host default routing without injecting proxy variables.
- Rejects `.onion` destinations (`onion-requires-tor-profile`).

### VPN (`vpn`)
- Targets a system VPN service (NetworkManager VPN / WireGuard / OpenVPN / Tailscale; conceptual parity with `nmcli -t -f NAME,TYPE connection show` on Linux and `scutil --nc list` on macOS) and/or an explicit VPN interface matching `wg*`, `tun*`, `tap*`, `tailscale*`, or `ppp*`.
- Requires live `connected` status; never mutates system VPN credentials or activates disconnected VPNs silently.

### Thunderbolt (`thunderbolt`)
- Targets an explicit interface matching `thunderbolt*`, `tb*`, or `bridge*`.
- Optional `peerAddress` accepts only link-local IPv4 (`169.254.0.0/16`) or link-local IPv6 (`fe80::/10`) with a **mandatory explicit zone ID** (e.g. `fe80::1%thunderbolt0`).
- Optional `mtuHint` bounded to `1280..65535`.
- **Security invariant:** physical proximity does not replace service-level authentication or pairing (`physicalProximityAuthenticates: false`).

### Tor (`tor`)
- Loopback SOCKS5 endpoint (`127.0.0.1` or `::1`, port `1..65535`; defaults to `127.0.0.1:9050`).
- Read-only SOCKS5 greeting probe (`0x05 0x02 0x00 0x02`) validates reachability and RFC 1929 authentication capability without transmitting user traffic.
- Mandatory remote DNS (`remoteDnsRequired: true`, `ATYP = 0x03`, `socks5h://`).
- Per-session stream isolation: deterministic RFC 1929 username/password derived via SHA-256 from `(sessionId, profileId)` so two shells on the same Tor profile receive distinct circuits (`IsolateSOCKSAuth`).
- Destination policy: `.onion` permitted **only** on `tor` profiles; loopback, RFC 1918 LAN (`10.0.0.0/8`, `172.16.0.0/12`, `192.168.0.0/16`), link-local (`169.254.0.0/16`, `fe80::/10`), ULA (`fc00::/7`), `localhost`, `*.localhost`, and `.local` (mDNS) are blocked fail-closed unless `allowLocalException: true` is explicitly configured on the profile.

## 3. CLI Surface

```sh
synapse-settings network session discover [--format text|json]
synapse-settings network session status [--format text|json]
synapse-settings network session profile-add --id <id> --kind <direct|vpn|thunderbolt|tor> --label <lbl> [options]
synapse-settings network session profile-remove --id <id>
synapse-settings network session assign --session <sid> --profile <pid> [--window <wid>]
synapse-settings network session unassign --session <sid>
synapse-settings network session resolve --session <sid> [--format text|json]
synapse-settings network session check-dest --session <sid> --host <host> [--port <1..65535>] [--format text|json]
synapse-settings network session exec --session <sid> -- /abs/path/to/binary [args...]
```

## 4. Glossary Additions (arc42 §12)

| Term | Definition |
| :--- | :--- |
| **Fail-closed session admission** | Refusing launch or destination admission (exit `3`, `admitted: false`) whenever the selected transport is disconnected or unavailable, preventing silent fallback to clearnet. |
| **RFC 1929 `IsolateSOCKSAuth`** | SOCKS5 username/password authentication mechanism used with distinct per-session credentials so Tor assigns separate circuits to each isolated shell/window. |
| **SOCKS5h (`ATYP = 0x03`)** | SOCKS5 connection mode that passes the destination domain name directly to the proxy for remote DNS resolution, preventing local DNS leaks. |
| **Zone-qualified IPv6 link-local** | An `fe80::/10` address carrying an explicit interface scope suffix (e.g. `fe80::2%thunderbolt0`), required to disambiguate point-to-point links without touching global routes. |
