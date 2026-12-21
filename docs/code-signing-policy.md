# Code Signing Policy

## Overview

CppDesk plans to use free code signing provided by [SignPath.io](https://signpath.io/), using a certificate issued by the [SignPath Foundation](https://signpath.org/) (planned / pending approval).

> **Current status:** Release binaries are **currently unsigned** until SignPath Foundation onboarding is completed and the `SIGNPATH_ORGANIZATION_ID` repository variable and `SIGNPATH_API_TOKEN` secret are configured. In the meantime, verify downloaded artifacts using GitHub SLSA build provenance attestations (`gh attestation verify <file> --repo oocsng/cppdesk`) and `SHA256SUMS.txt` published alongside each release (see [SECURITY.md](../SECURITY.md)).

## Team Roles

| Role | Members |
| --- | --- |
| Committers | `@oocsng` (repository owner) |
| Reviewers | `@oocsng` (repository owner) |
| Approvers | `@oocsng` (repository owner) |

## Build and Signing Process

- Official releases are built **exclusively** on GitHub-hosted runners via [`.github/workflows/release.yml`](../.github/workflows/release.yml) from version-tagged commits (`v*`) on [`oocsng/cppdesk`](https://github.com/oocsng/cppdesk), never on local developer machines.
- Each release workflow verifies that the Git tag matches `project(CppDesk VERSION X.Y.Z)` in `CMakeLists.txt`, compiles the application from source, and runs the automated test suite before uploading release artifacts.
- For Windows builds, the workflow uploads the compiled binary as the `windows-unsigned` GitHub artifact for SignPath Trusted Build System ingestion. Once SignPath onboarding is enabled (`vars.SIGNPATH_ORGANIZATION_ID` is set), the `release-signing` policy signs the artifact on tag builds via `signpath/github-action-submit-signing-request@v3` and replaces `CppDesk.exe` with the signed output before attestation and release upload.
- Every release artifact (`CppDesk.exe`, `CppDesk-x86_64.AppImage`, `cppdesk_<version>_amd64.deb`, and `SHA256SUMS.txt`) receives a SLSA build provenance attestation via `actions/attest-build-provenance@v2`.

## Scope

- Code signing applies strictly to the official Windows release binary: `CppDesk.exe` (required exact asset name for [`src/net/updater.cpp`](../src/net/updater.cpp) update discovery and SHA-256 verification).
- Official Linux release packages (`CppDesk-x86_64.AppImage` and `cppdesk_<version>_amd64.deb`) are not Authenticode-signed; they are verified via SLSA build provenance attestations and `SHA256SUMS.txt`.

## Privacy Policy

This program will not transfer any information to other networked systems unless specifically requested by the user or the person installing or operating it.

- CppDesk does **not** collect, store, or transmit telemetry, analytics, or user data to the maintainers.
- Network traffic goes only to:
  1. Direct peer connections or a user-configured self-hosted relay.
  2. An optional, user-configurable STUN server (can be cleared in Settings).
  3. GitHub Releases API / release asset downloads for update checks and verified updates in [`src/net/updater.cpp`](../src/net/updater.cpp).

## License

CppDesk is open-source software licensed under the [Apache License 2.0](../LICENSE), containing zero proprietary blobs.
