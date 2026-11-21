# Mapped validation

## Seal synchronization regression, 18 November 2026

This follow-up addresses R1-002, R1-008 and R2-005 from the workspace
[Round 2 review](../../dev-docs/ROUND2.md). The focused checks cover an explicit
seal retry after failed mapping protection, duplicate requests reporting the
original generation before and after completion, and publication while the
sealer is paused before a body flush. The native process harness holds the
Catalog seal-job lock in one process while a second observes a busy seal lease
and commits under writer authority. A fresh process takes both locks and
verifies the committed value and seal.

The local Windows 11 NTFS MSVC 19.44 Debug suite passed all 83 checks. GCI source
`491f10346230e9ccb7b940b5721bfe120ed94ed6a88326cadeebd302454d2a96`
bundles the Mapped changes with committed dependencies. Both configurations
passed all 83 checks on Windows with MSVC 19.44 (NTFS and ReFS), WSL with GCC
and Clang, and macOS with Apple Clang (ARM64 and Rosetta x86-64).

The Windows MSVC 19.33 NTFS and ReFS profiles passed all 83 checks in Debug.
Release passed the individual seal tests and the new seal contention case.
The existing concurrent-creation case then failed in both profiles, including
retries on the same binaries. A separate NTFS run reproduced that failure
with the pre-fix Mapped source at
`bacec82cf72eb2e3b1d8732bf5fb5b08d7f8cbca` and the same compiler and dependencies.
The older compiler's Release suites therefore remain incomplete.

The Pi GCC 14.2 Debug run passed 82 of 83 checks, including the native process
harness. The source consumer timed out during concurrent compiler workloads.
The separate Release attempt reached its controller time limit while compiling
under the shared compiler lock. It produced no Release test result.
The raw GCI reports are under
`build/seal-race/gci-reports/20261118-224438-akdslm94/`. The separate Windows
retry and baseline logs are in `build/seal-race/`.

## Current Shared-handoff provider evidence

Audit updated 18 November 2026. The archived standalone Mapped suite passed
**81 tests in Debug and 81 in Release on all eleven normal profiles**:
Windows 10 and 11 on NTFS/ReFS, WSL GCC 14.3.0 and Clang 18.1.8 on ext4,
native ARM64 macOS, x86-64 macOS through Rosetta, and native ARM64 Raspberry Pi
GCC 14.2.0 with ext4, XFS and Btrfs fixtures. The audit accepted **22 fresh
JUnit files and 1,782 tests**, with zero failures, errors or skips. Rosetta
executes on Apple Silicon, not separate native Intel hardware; the current Mac
profiles do not assert a filesystem type.

Pi primary builds ran once per configuration on XFS. The same verified primary
artifacts then executed the **complete unfiltered Debug and Release CTest suite
on actual ext4 and Btrfs fixtures**; these are runtime filesystem qualifications,
not separate primary compilations. Source rules and both consumer tests run in
every phase, including their normal nested configure/build/test checks. The
proofs bind source, compiler, flags, primary binaries, installed-file origins
and before/after hashes, with separate fresh XML for every execution.

Pi work ran serially with one compiler/test job, Debug `-g1` symbols and
assertions retained, no `-pipe`, and compiler intermediates/build caches on
XFS. Runtime `TMPDIR` and the expected-filesystem variable select the real
ext4/XFS/Btrfs mount; no other effective compiler/runtime environment changes
are admitted. Process-only descriptor limits are recorded (actual soft 4096,
hard 524288); no global limit was changed. The pinned private toolchain SHA is
`2cdcbd014362a63ddc4a1cf04d7d0a88f8c63e1cb69857cf2e52423bf7889958`.

These results qualify the immutable 18-repository, 697-file source capsule
`bfdf2b78bf05ebbffd1ba30e2c9b8b59fcc452be6136c0425558627db8f5366a`, capture
`20261117-192820-i3ens2ni`. Non-Pi evidence is under
`~/.gci/runs/providers-non-pi-akd661_k/gyldan-mapped/`; Pi evidence is under
`~/.gci/runs/providers-pi-reuse-20261117-233713-_m_b9jvb/gyldan-mapped/`.
The independent aggregate audit is
`gyldan-shared/build/private.gci/audits/providers-BFDF-final-01/qualification.json`:
**88 XML files, 5,918 tests, zero failures, errors or skips** across the four
providers. All 615 entries in the 17 non-Shared members are byte/mode-identical
to Shared D and the one-test-only derived Shared E capsule. The exact hashes,
projection and matrix are in
[Shared validation](../../gyldan-shared/dev-docs/Validation.md#standalone-provider-gci).

Later workspace logging/dependency edits are **not qualified by these archived
results**. Earlier Pi or sanitizer results below retain their checkpoint scope;
no current provider sanitizer result is claimed here. Windows durable recursive
directory creation remains an explicit Files capability limit; tests using
precreated directories do not remove it. Controlled faults/process exits do
not establish device power-cut survival. No GitHub Actions were run or checked.

## Earlier checkpoint evidence

### Read-only sealed mapping fix checkpoint

The reopened-candidate durability fix passed **66 checks in Debug and Release
on Windows 11 and WSL GCC**, report `20261117-164038-ow83wtlv`, bundle
`1134c0f874cb`. Sealed mappings are independently CRC-admitted, then their
already-durable bodies are excluded from the candidate flush. Root and
unsealed-tail barriers remain. The new test closes/reopens a candidate with a
filesystem-guarded sealed segment and completes durable activation. This fix
has not yet had the full matrix rerun; the earlier 65-check evidence below
remains scoped to its recorded source. No additional qualification was awaited
for the user's requested checkpoint.

### Root version 2 and current-replay checkpoint

17 November 2026. All **65 CTest checks passed in Debug and Release on all
11 targets** listed below, including Pi ext4/XFS/Btrfs, both Windows versions
on NTFS/ReFS, native ARM Mac, Rosetta x86-64 Mac and WSL GCC/Clang. Report:
`~/.gci/runs/20261117-161132-e9x5_0ps`; source bundle
`055fc65a078b572d7b3131917f7092ab46e17145fb0e81fd32c6e79ff24f5e95`.
Early Pi attempts failed at SSH banner exchange before compilation. Connectivity
recovered and the final three Pi workers passed both modes; no failure was
counted as a skip or pass.

GCC and Clang ASan/UBSan passed all 65 checks with no disabled checks:
`~/.gci/runs/20261117-161213-pve_wu07`, the same source bundle `055fc65a078b`.
Validation/proposal documents were finalized after those code runs.

New evidence covers typed observed-root inspection and actual allocator settings;
unchanged common headers; absolute 8192-byte control reservation; alternating
head blocks; staged journal anchors invisible in both existing mappings and
new opens before the hook returns; hook failure/retry; every torn head/lineage
prefix; concurrent root inspection; exact successor intent and incarnation;
candidate/old-root sync failures; nonthrowing activation with no allocation or
file writes/sync; interrupted candidate resume with resynced predecessor proof;
active roots after retired predecessor removal; current catch-up preserving
activation lineage while gating public captures; control-only recovery with
corrupt members; and renamed root/segment/later-growth lookup through Catalog.
The final-release lifetime case makes the readiness token the only owner and
verifies that publishing it does not destroy its native File backing. The token
retains that pin until later destruction, and a second publication is consumed.

The standalone Generations post-hook admission failure regression passed
93 checks per Debug/Release mode on MSVC 19.33, MSVC 19.44 and WSL GCC:
`~/.gci/runs/20261117-151235-9b6b3rgt`, bundle `69c682144b1b`.
Publication returns its prebuilt view even when provider reads begin failing
inside the durability hook; no fallible `latest()` follows visibility.
The final standalone checkpoint also passed all 93 checks per Debug/Release
mode on all seven compiler/architecture profiles (Pi, both Windows versions,
WSL GCC/Clang, native ARM Mac and Rosetta x86-64 Mac):
`~/.gci/runs/20261117-160917-ysmbax_s`, bundle `f312d58773df`.

These runs do **not** implement or qualify SHR-47/48's sealed-prefix adoption
and single-segment repair. Those required interfaces and the coordinated next
format are recorded in [SEALED_RESTART_API_PROPOSAL.md](SEALED_RESTART_API_PROPOSAL.md).
No GitHub Actions run was started or inspected.

### Historical initial checkpoint

17 November 2026. Tested source bundle
`97fd94268f1af6730602812136b8a69d3c72b67ab8377181134bac4ef59c7d86`.
The validation/handoff documents were finalized after this code run.

### Final GCI results

All 54 CTest checks passed in both Debug and Release on every target below.
This includes public-header isolation, source rules, multi-TU consumers,
subdirectory and installed-package consumers, and real process tests.

| Platform | Compiler | Result |
| --- | --- | --- |
| `wsl-gcc` | GCC 14.3.0 | Debug/Release passed |
| `wsl-clang` | Clang 18.1.8 | Debug/Release passed |
| `rpi` | GCC 14.2.0, aarch64 | Debug/Release passed |
| `rpi-xfs` | GCC 14.2.0, aarch64, XFS fixtures | Debug/Release passed |
| `rpi-btrfs` | GCC 14.2.0, aarch64, Btrfs fixtures | Debug/Release passed |
| `macos-arm` | Apple Clang 21.0.0.21000099, ARM64 | Debug/Release passed |
| `macos-x86` | Apple Clang 21.0.0.21000099, x86-64 under Rosetta | Debug/Release passed |
| `win11-x64-ntfs` | MSVC 19.44.35228.0, NTFS | Debug/Release passed |
| `win11-x64-refs` | MSVC 19.44.35228.0, ReFS | Debug/Release passed |
| `win10-x64-ntfs` | MSVC 19.33.31630.0, NTFS | Debug/Release passed |
| `win10-x64-refs` | MSVC 19.33.31630.0, ReFS | Debug/Release passed |

ASan/UBSan also passed all 54 checks with WSL GCC and Clang, with no checks
disabled. The private sanitizer configuration uses distinct platform/cache
names and remains under `~/.gci/`, outside the repositories. Filesystem fixture
temporary directories are configured on the named target volumes.

Reports on the controller:

- Matrix: `~/.gci/runs/20261117-140014-z3rsrf2p`.
- Sanitizers: `~/.gci/runs/20261117-140040-1d5vj666`.
- Generations regression: `~/.gci/runs/20261117-134932-jmnqq_pf`;
  87 checks per Debug/Release build passed on WSL GCC, Windows 11 MSVC,
  native ARM macOS and Pi. Its tested source bundle is
  `f070137acc55`. Shared provider tests run on heap and mapped storage.

No GitHub Actions run was started or inspected. Rosetta is emulated x86-64
coverage, not a claim of native Intel Mac testing. Machine/login details are
kept in private GCI configuration.

### Exercised behavior

| Area | Evidence |
| --- | --- |
| Codecs | Canonical integer fields, immutable-header mutation corpus, torn seal records, exact used ends and CRC-32C; root and segment Catalog readers. |
| Protocol | Ordered body durability, seal write, seal sync and filesystem protection; injected failures at every stage and every surviving seal prefix; a valid seal always requires durable matching body bytes. |
| Native protection | Writes through reader and logically sealed writer mappings fault. Another writer downgrades at the same address before any durable seal exists. |
| Seal jobs | Publication freezes exact extents; rollback/rollover alone does not seal. A real Files guard failure preserves the durable seal and exact cause; retry writes no file bytes. |
| Files | Full physical capacity through creation, rollback, reuse and sealing; wrong-length refusal; separate mappings for two opens; generation history survives reopening. |
| Admission | Initial selected-set mapping, later target attachment, lazy body CRC failure in both checking forms, original I/O propagation, retry without a stale session and no partial usable registration. |
| Creation failure | Allocation/preparation failure, post-naming mapping failure, successful cleanup, cleanup failure retaining a valid final file and verified retry without overwrite. |
| Registry | 4 MiB alignment, first/last/after-end lookup, empty address lookup, unregister/remap and stable runtime identity; warm follows allocate nothing and map nothing. |
| Generations | Both checked/unchecked shared suites exercise creation/copy, leases, stored references, roots, rollback, empty commits, pointer atomics, maximum alignment, deterministic reuse, publication-hook retry, lifetime pins and concurrent complete publications. |
| Control | Boot trust, permanent replacement, rebuilding/current-read refusal, independent units and retained snapshots that do not rebind. Read-only inspection and close change no bytes. |
| Processes | Separate reader/writer processes observe complete publications; abrupt exit without destructors before/after publication preserves the correct visible generation and retained allocation positions; synchronized creators yield exactly one winner and no leftovers. |

The process payload has a constructor and deleted copy/move constructors.
Fresh readers verify persisted values without executing that constructor.
These are native compiler/platform mapping tests; they do not establish a
universal ISO C++ object-lifetime guarantee for arbitrary user-defined classes.
Persistent objects still obey Base/Store restrictions and their layout contract.

### Sealed replay extension

The later [sealed replay provider](SEALED_REPLAY.md) extends the original
checkpoint above. Full provider suites passed **81/81** with MSVC 19.44 Release
and WSL GCC 14.3 Debug, including isolated headers, both consumers and native
processes. The WSL process fixture now uses the configured `TMPDIR` rather than
the build-cache filesystem; this preserves the meaning of filesystem profiles.

Added checks cover every-byte certificate corruption, CRC-valid semantic damage,
capacity/extent bounds, legacy/new header metadata, exact frozen-boundary replay
and rebind, private retry, suffix seal retention, damaged/truncated target-only
repair, and interrupted same-set physical control retirement/retry. These local
results do not qualify the new extension on every platform in the older GCI
matrix above. Its final GCI result must name the later source snapshot.

### Ownership and limits

Shared owns Catalog conflict/ancestry validation, active-set selection,
journal-before-visible policy, unknown journal outcome resolution, reconstruction,
writer/seal-job authority and retained-backing lifetime. The exact contract is
in [SHARED_HANDOFF.md](SHARED_HANDOFF.md). This checkpoint supplies the mechanisms
without claiming the assembled engine/Shared recovery path has been tested.

The worker API is explicitly dispatched by an owner/executor; destruction does
not flush queued work. A writer abandoned after protection preparation must be
reopened; valid retained reads and published jobs survive that quarantine.

CRC-32C detects corruption; it is not adversarial authentication. Simulated
crashes prove protocol ordering under the provider guarantees, not physical
power-cut survival for every device/controller. Native tests validate mixed
mapping/file I/O behavior on the listed environments. Files' own documented
durability qualifications still apply.

The address registry reserves one 64 KiB leaf for each 32 GiB window that has
held a segment, beside a 64 KiB static top array, and keeps each leaf until the
process exits; Windows commits only those leaves. Each open space holds its
segment slots in 4 KiB leaves of 256 numbers, created on first use. Private
holder indexes use one pointer per eight capacity bytes. This first binding
does not claim a memory/performance optimum or a shared registry across
independently loaded runtimes. Variable capacities, EOF trimming, reclamation
and background integrity sweeps remain deferred as specified.
