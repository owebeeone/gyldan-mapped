# Mapped validation

17 November 2026. Tested source bundle
`97fd94268f1af6730602812136b8a69d3c72b67ab8377181134bac4ef59c7d86`.
The validation/handoff documents were finalized after this code run.

## Final GCI results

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

## Exercised behavior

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

## Ownership and limits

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

The direct address registry reserves 512 MiB and Windows commits it. Private
holder indexes use one pointer per eight capacity bytes. This first binding
does not claim a memory/performance optimum or a shared registry across
independently loaded runtimes. Variable capacities, EOF trimming, reclamation
and background integrity sweeps remain deferred as specified.
