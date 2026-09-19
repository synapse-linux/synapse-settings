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

Settings' GCC C/broker and GUI regression gates passed in the pinned local SDK.
System registered 11 headless tests and 13 GUI-enabled tests in this invocation;
eight optional native provider-to-Qt pipelines were not enabled. The cross-project
check does not replace those or the GoXLR project's own tests.

The coordinated source cohort remains on feature branches: GoXLR's captured WIP
fails its startup-lighting absence and legacy-profile late-substitution tests.
Its SDK also lacks ripgrep; the negative source-scanning gate now fails closed
on that missing dependency. Do not promote or deploy this combined cohort until
those gates are resolved. No target installation, service restart, package
promotion, signing, push or release is part of this source merge.
