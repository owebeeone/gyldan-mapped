# gyldan-mapped

Header-only C++23 fixed-capacity mapped segment spaces for gyldan-generations.
Include `<gyldan/mapped/mapped.h>` and link `gyldan::mapped`; disk applications
also link `gyldan::files_native`. Native calls and platform selection belong to
gyldan-files. Mapped contains no conditional compilation or native OS APIs.

The implementation supplies Catalog-backed staged creation, bounded kind
readers, independent per-unit publication/control files, aligned mappings,
the process address registry, lazy integrity admission and demand attachment,
retained-file reuse, asynchronous seal jobs and boot/readiness/replacement
protocols. One space represents one independently published unit/tier.

- [API, wire layout and provider handshake](dev-docs/API.md).
- [Version 4 root format, typed inspection and durable activation](dev-docs/ROOT_FORMAT_V2.md).
- [Certified sealed replay and isolated physical repair](dev-docs/SEALED_REPLAY.md).
- [Requirements](dev-docs/REQUIREMENTS.md), [design](dev-docs/DESIGN.md).
- [Probe reuse](dev-docs/PROBE_REVIEW.md), [validation](dev-docs/VALIDATION.md).
- [Compiled consumer](tests/consumer/main.cpp).

The caller selects the active working set and holds the unit writer authority
for mutation. Prepare capacity before application with `prepare_for(mark, plan)`;
it includes the publication descriptor. The allocator only claims admitted
segments and never creates files. An insufficient plan raises the named
`preparation_required` refusal. The owner abandons that application, extends
preparation and retries from the same published mark. No hidden transaction-size
cap is introduced; the segment-number domain and available storage still bound
what can be represented.

Publication freezes exact used extents, revokes writable mappings before the
visibility hook and dispatches seal jobs only after successful publication.
Call `seal_next()` from an independent worker holding the caller's seal-job
authority. It does not acquire or hold the unit writer lock. Jobs can remain
pending while later transactions proceed. Body durability, seal write, seal
sync and the filesystem guard are separate stages. Guard failure preserves
and reports a valid durable seal. Destruction starts no work and writes nothing.

Retry a failed publication with the same frozen transaction. If it is abandoned
after native protection preparation, reopen the quarantined writer context;
retained snapshots remain readable. Ordinary rollback before protection retains
the existing files and reuses the original allocation sequence.

Use `initial_availability = Availability::rebuilding` for replacement candidates.
While Shared holds exclusive authority over an unpublished working set,
`private_rebuild_peer()` can reopen a fresh mapping from the admitted directory.
Peers share file names and identities for this set only. Each new segment joins
the directory after successful attachment. Peers check physical identity and
header file ID on open and repeat discovery if a segment name changes. An
aborted writer's mappings and allocation indexes stay private. Ordinary opens
and attachments after activation use catalog discovery as before.

During a normal retry under the same unit-writer authority, Shared can use
`writer_retry_peer()` to seed a fresh context with validated file bindings.
The namespace names (including staging entries) are checked before and after
attachment; every reused root and segment still checks its physical identity
and header file ID. Changed names trigger full discovery, which must recover
the same files rather than substitute copies. Newly created segments join the
validated namespace only after successful attachment. Mappings, address
registrations, allocation indexes and holder state are never copied from the
abandoned candidate. Cold opens continue to discover the catalog normally.

Shared prepares the complete generation and change, validates its selected set
and records the boot. `prepare_activation` freezes the exact final head;
`make_candidate_durable` syncs its payload and activation intent while unready.
The old root's `mark_replaced_durable(token)` persists exact successor evidence
before `activate(std::move(token)) noexcept` releases readiness. Retained snapshots never
rebind to replacement files. Journal replay and active-set selection belong to
Shared, not mapped.

With sibling dependencies, or `GYLDAN_DEPENDENCY_ROOT` set to a source bundle:

```sh
cmake --preset debug
cmake --build --preset debug
ctest --preset debug
```

Release and sanitizer presets, isolated public-header builds, multi-TU consumers,
`add_subdirectory` and installed `find_package` checks are supplied.
The `release-unchecked` preset runs the same tests with the test-only
`GYLDAN_TEST_UNCHECKED` option, which selects unchecked default storage
policies for faster routine runs; see the gyldan-store README.

From the workspace root, dispatch the private configured environments together:

```sh
gyldan-gci --repo gyldan-mapped \
  --dependency gyldan-base=gyldan-base \
  --dependency gyldan-store=gyldan-store \
  --dependency gyldan-generations=gyldan-generations \
  --dependency gyldan-files=gyldan-files \
  --dependency gyldan-catalog=gyldan-catalog \
  --dependency gyldan-testing=gyldan-testing \
  --platforms rpi,rpi-xfs,rpi-btrfs,win11-x64-ntfs,win10-x64-ntfs,win11-x64-refs,win10-x64-refs,macos-arm,macos-x86,wsl-gcc,wsl-clang \
  --parallel
```

Private machine/toolchain settings remain in `~/.gci/config.yml`. No scratch
tree is copied or needed to build this project. Functional platform tests do
not establish physical power-cut survival on every storage device.
