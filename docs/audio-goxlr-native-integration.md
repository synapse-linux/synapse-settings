<!-- SPDX-License-Identifier: MIT -->
# Settings / GoXLR native fixture integration

The `feature/audio-system-integration-20260919` candidate combines the produced
Audio/GoXLR surface with System dev11. It retains the C11 Audio core, thin typed
Qt boundary and presentation-only QML; it does not add provider activation to
Settings or change the public Audio surface/schema majors.

## Cross-project check

`tests/goxlr-native-contract-run.py` exercises the Settings **compiled test**
CLI against the GoXLR **compiled C provider fixture**, rather than only a script
which emulates its JSON. It is an optional cross-project gate, not a new runtime
dependency or a command to run on live hardware.

In an isolated SDK with no host USB, bus, home or GUI sockets, after building
both projects' test executables:

```sh
python3 -I -B tests/goxlr-native-contract-run.py \
  --settings-fixture /output/settings/synapse-settings-test \
  --goxlr-fixture /output/goxlr/synapse-goxlr-fixture \
  --core-library /sdk/usr/lib \
  --output /output/cross-native-receipt.json
```

The output must not exist. The gate uses private temporary state, bounded child
output/time and identity-retaining process-group cleanup. It checks 29 cases:
seven status projections and all eleven popup controls for both supported model
fixtures. Each control goes through Settings plan/apply followed by provider-
model readback. Inactive status must not create a provider socket. Setup-required,
partial capabilities, hold mode and saturated generations stay distinct.

The observed 2026-09-19 run passed. This is not USB, audibility, physical rollback,
live polkit, persistence, complete concurrency or every failure-path acceptance.
The unchanged conservative Settings decoder may reject newer exceptional
provider receipt variants; rejection does not authorize a retry.

## Integration status

The initial merge passed Settings GCC C/broker/GUI and 11 headless / 13 GUI-
enabled System tests; its eight optional native pipelines were not enabled.
That receipt remains historical.

The follow-up `settings-audio-goxlr-closure-20260919T211221Z` renews the GCC
core/broker/GUI gate with **11/11 headless and 21/21 GUI-enabled System tests**,
explicitly enabling all eight provider-to-Qt pipelines. All **29 cross-project
cases** pass again against the corrected GoXLR provider. The host also passes
with modern and legacy Themes, preserving Audio/System retention.

GoXLR now passes its complete GCC and Clang suites, native sanitizers plus
startup, analyzer, CLI/GUI reproducibility and bounded baseline-QEMU checks.
Its post-rename security errors remain uncertain rather than being misreported
as precommit refusals. The LED fixture now verifies retained recovery evidence
instead of expecting it to be silently cleared. Two additional endpoint-fixture
errors (external build path and Mini de-esser canonical value) were corrected;
no production decoder was relaxed. A new signed, hash-pinned ripgrep SDK layer
closes the test-tool dependency gap and keeps the missing-scanner refusal.

The qualified SDK image is
`sha256:bb59b532afec3344efb1b86288cb8a31c654e4fffbb330bf803e4089a0783e92`.
All executable checks were offline/rootless with read-only inputs and no host
home, devices, buses or graphical sockets. This follow-up does not renew the
historical Settings Clang/sanitizer/analyzer/reproducibility receipts.

Observed offline integration blockers are closed. The coordinated source
cohort remains on feature branches; `develop` is unchanged. Native graphical
acceptance, hardware, the earlier installer's defects, current owner/preimage
reconciliation, package pins/signatures and publication remain separate gates.
No target installation, service restart, promotion, push or release occurred.
