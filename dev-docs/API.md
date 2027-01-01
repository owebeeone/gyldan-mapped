# Mapped API and generations adapter

17 November 2026. Selected implementation interfaces for the initial native
binding. Requirements remain authoritative. Shared supplies policy and writer
authority; no journal/model dependency or implicit writer lock is added.

## Public headers

| Header under `include/gyldan/mapped/` | Responsibility |
| --- | --- |
| `types.h` | Unit configuration, semantic states, named refusals and seal results. |
| `segment_header.h` | Canonical segment/root/seal codecs and Catalog kind readers. |
| `root_codec.h` | Alternating head and lineage codecs and atomic capture. |
| `address_table.h` | Direct process registry over Files-reserved storage. |
| `segment_protocol.h` | Substitutable seal ordering over native or buffered images. |
| `segment_files.h` | Traits, stable open context, files, mapping, admission, jobs and control. |
| `mapped.h` | Convenience include. |

`MappedTraits<Folder, Mapping, Reservation, Boot, Uuids>` substitutes all file,
mapping, reservation, boot and identity services. Defaults use gyldan-files.
Protocol tests substitute an explicitly named buffered image, not a pretend
implementation of Files' native mapping. Public disk operations never reach
around Files to filesystem APIs. Tests use standard filesystem operations only
to arrange and remove their own fixture directories.

## Unit facade

`UnitSpec` carries Catalog's `NamingContext` (database, stem, unit and direct
parents), `WorkingSetId`, generations' `Tier`, configured `SegmentSize`, and
initial availability, incarnation and optional predecessor identity. One space holds one unit/tier. Segment numbers are local
to that unit. Multiple spaces share the native process address registry.
Different opens have different process identities and mappings.

```cpp
using Space = gyldan::mapped::SegmentFiles<>;
auto created = Space::create_unit(folder, spec, boot, uuids);
auto reader = Space::open(folder, spec, Access::reader, boot, uuids);
auto writer = Space::open(folder, spec, Access::writer, boot, uuids);
```

The caller chooses the active working-set ID; a filename is not activation
evidence. `Access::rebuilding` is the owner's private reconstruction access.
Create replacement candidates with rebuilding initial availability. Ordinary
current opens and snapshot captures refuse rebuilding/replaced controls.
Untrusted boot metadata remains observable through `trust()`; Shared must
decide whether rebuilding is required before serving current data.

For a quiescent working set, `open_windowed_reader(folder, spec)` is an
opt-in reader that performs normal inventory and physical mapping checks,
then explicitly unmaps each listed data segment immediately while the
context is still private. Snapshot validation may attach segments again.
Misses use the usual identity and first-use checks. The caller maintains
namespace stability throughout this reader's lifetime. Each unmap in
this mode releases the associated segment file as well as the mapping.
The inventory, per-segment slots and bindings still cost resources.
Subsequent reads need their own quiescent eviction policy.
Ordinary `open` retains its eager behavior.

`view(number)` admits or attaches a target. `state(number)` only observes physical
mapping. `unmap(number)` requires caller quiescence and keeps number/FileId/physical
identity binding. Detach releases the allocation bitmap. Remapping rebuilds
it on demand. A detached frozen extent needs no writable mapping at
publication. Reattachment observes its read-only state and exact used end
even between preparation and durable sealing. Runtime coordinate pointers remain valid across remapping;
raw addresses and references do not. `database()`, `unit()` and `standing()`
report identity and replacement status. `pin()` privately retains backing for
captured snapshots.

`detach_private(number)` has the same quiescence requirement as `unmap`
and also releases the segment file handle. It is available only for a
private rebuild directory before activation. The caller holds exclusive
authority over the unpublished working set and excludes namespace changes.
Frozen repair and ordinary writer and reader contexts cannot use it.
The segment retains its binding. Checkpoint and seal work can reuse the
file through a verified temporary handle without bringing its mapping
back. A subsequent view reattaches through normal admission.

## Capacity and allocation

`prepare_segment(number)` is idempotent preparation; `prepare_through(last)`
prepares a range. `create_segment(number, bytes)` is explicit creation and
refuses an occupied number or invalid configured size with generations' error.
Files are fully allocated at their configured physical capacity, initialized
only in their header ranges and never grown or trimmed.

`prepare_for(published_mark, span<generations::AllocationRequest>)` simulates
the deterministic allocator, including metadata, alignment and the publication
descriptor. It creates/maps/admits all required files before application.
It does not advance an allocation mark or consume committed numbers. A plan
may conservatively overestimate work. Allocation must not exceed its admitted
plan; otherwise the provider reports `preparation_required` before that
allocation changes its mark. Shared can abandon and retry after further
preparation. This is an explicit admission/retry policy, not an arbitrary
transaction-size ceiling or a background precreation promise.

`AllocationIndex` and initial-generation image construction belong to
generations. Mapped does not decode the private object/allocation prefix.
The process-private holder index uses one pointer per eight capacity bytes;
this is a simple initial binding, not a memory-usage optimum.

## Generations provider handshake

The facade meets `DatabaseSpace` and `SealingProvider` with static operations
over a stable `context*`:

| Operation | Contract |
| --- | --- |
| `identity`, `capacity`, `locate` | Stable semantic identity, configured capacity and lock-free direct address lookup. |
| `view` | Physical length/identity validation, cold attachment, required CRC admission, exact or provisional body bounds. Original I/O failures propagate. |
| `address(ctx, number, offset)` | Unchecked admitted fast path through the base cache; a miss performs the same cold admission as `view`. |
| `allocation_view`, `create` | Claim prepared capacity; no filesystem creation or cold directory probe during admitted allocation. |
| `publication` | Atomic-like load/store facade over alternating integrity-checked root heads; generations owns its opaque pointer encoding. |
| `prepare_head` | Encode a private pending head and staged opaque journal anchor before the durability hook. No selectable head changes. |
| `register_allocation`, `allocation_at` | Delegate process-private holder lookup to generations. |
| `check_current` | Acquire checks before/after a current publication capture. Retained captures skip current readiness. |
| `observe_snapshot` | Nonthrowing monotone publication-frontier observation. No mapping/protection or integrity work. |
| `begin_write` | Refresh logical seals and revoke stale writable mappings before allocation. |
| `prepare_publication(ctx, generation, mark, span<FrozenExtent>)` | Copy/prepare exact extents and complete fallible protection before the caller's visibility hook. |
| `publication_succeeded(ctx) noexcept` | Mark completed lower segments logically sealed and dispatch already-prepared jobs after visibility. |
| `abandon_publication(ctx) noexcept` | Quarantine a writer context if native protection preparation occurred. No file writes. |

`SegmentView` reports number, tier, physical capacity, body bounds, sealing state
and known original sealing generation. Prepared protection is not itself a
published logical seal. The published frontier can prove logical immutability
before an exact durable extent arrives; that provisional bound remains full
validated capacity. Existing snapshot/allocation bounds still apply.

The allocator freezes retained used ends after rewind and before publication.
The descriptor is allocated once. Hook failure permits retry of that same
candidate. Abandoning after protection requires a fresh writer context and
does not invalidate old retained snapshots. Abandoning without revocation has
ordinary rewind/reuse behavior.

## Sealing and readiness

`seal_segment(number, generation, used_end)` is the explicit owner replay of a
published seal request. `seal_next()` processes one queued job, and can be run
by an independent executor under the caller's separate seal-job authority.
It does not hold a unit writer lock, and imposes no one-segment backlog bound.
Destruction does not start or finish jobs. Pending published jobs remain
serviceable even if the transaction writer context is quarantined.

The seal protocol is read-only mapped-body durability, bounded file-handle seal
write, file sync, then filesystem protection. `SealResult` distinguishes idle,
completed and protection-only failure, preserves the exact guard exception and
returns the durable seal when one exists. Guard retry does not rewrite the body
or valid seal. `check_seal` compares the recorded body CRC; `sealed_by` reports
the original sealing generation. `refresh_seals(mark)` uses both the supplied
published frontier and file-read seal records. It never guesses used extents
from the last transaction's final offset.

`record_boot`, `mark_rebuilding`, `mark_replaced` require caller writer authority.
The replaced marker is permanent. Typed inspection, `stage_replay_anchor`,
`prepare_activation`, `make_candidate_durable`, `mark_replaced_durable`,
`confirm_predecessor` and nonthrowing `activate` form the Shared handoff.
Exact signatures, ordered barriers, token ownership, recovery and
return cases are specified in [ROOT_FORMAT_V2.md](ROOT_FORMAT_V2.md).
Legacy `prepare_ready`/`publish_ready` wrap that preparation for first roots;
they do not bypass predecessor proof.

Keep the private rebuild namespace under exclusive authority from
detachment through activation. For a detached segment with a durable seal,
each preparation checks physical binding, header, exact seal and used body
checksum through one temporary read-only mapping. Verification alone
neither installs an address nor retains a file. A later point read still
requires normal admission. Detached unsealed segments require reattachment
and the ordinary durability barrier. Complete seal jobs before preparation
to bound simultaneous mappings. A failed preparation or durability barrier
cannot publish readiness.

Sealed restart and target-only repair use `CheckpointOrigin`,
`SegmentCertificate`, `FrozenReplay` and `PhysicalRecovery`. Their checkpoint,
private-image, boundary-verification and same-set physical handoff contracts
are specified in [SEALED_REPLAY.md](SEALED_REPLAY.md).

## Wire layout

Every number is big-endian. No host-order marker is stored. Catalog owns the
immutable common header, identities, ancestry and working-set coordinates.
All body/object offsets are absolute from the beginning of the file. Bodies
start at 4096 in data segments and 8192 in root files; the fixed root file has
Files' 64 KiB mapping-unit length.

The legacy segment kind header is 80 bytes: 8-byte kind signature, 8-byte capacity,
2-byte number, 2-byte tier, four reserved bytes, CRC-32C over the first 24 bytes,
four reserved bytes, then a 48-byte seal. The seal holds an 8-byte signature,
8-byte contents length, 4-byte contents CRC, reserved word, 8-byte sealing
generation, reserved word, CRC-32C over its first 40 bytes and reserved word.
Contents length is `used_end - 4096`. A failed seal CRC means unsealed; a
CRC-valid impossible extent is damage. Physical EOF always remains capacity.

The data-segment envelope uses version 2.0. It adds proposed and final checkpoint evidence
after that 80-byte prefix, for a 1760-byte kind header. Its body still starts at
4096 with full configured physical capacity. See [SEALED_REPLAY.md](SEALED_REPLAY.md).

The version 4.0 root header ends at absolute 8192. It contains the tree
layout, alternating transaction heads in the first two 4 KiB blocks and
two CRC-protected lineage records. The root selects the tree payload format
throughout its working set. Catalog can identify a version 1 numbered-segment
envelope for inspection. A version 4 root only attaches numbered segments
with the current major and matching working-set identity. See
[root layout and compatibility](ROOT_FORMAT_V2.md). Generations builds the
first descriptor before Catalog publishes the name.

The native address registry covers addresses below 2^48, one entry per 4 MiB
slice. A 64 KiB static top array names 64 KiB leaves of entries, each covering
a 32 GiB window and reserved through Files when a registration first falls in
that window; leaves are kept until the process exits and are not released at
static destruction or module unload. Windows commits only the leaves in use;
Unix uses zero-backed reservation. A process whose segments lie in one window
uses 128 KiB. The normal single linked runtime shares one
registry among all its mapped spaces. Independently loaded copies of the
runtime require an explicit shared-registry ABI; that embedding is not supplied
by this initial package.

## Failure boundaries

System failures remain Files errors; a creation failure can preserve the
primary exception plus cleanup failures and observed namespace state in
`files::CreationFailed`. Post-naming mapping failure removes only the creator's
verified physical file when cleanup succeeds. Cleanup failure can leave a
complete valid winner: retry revalidates it instead of overwriting it. Leftovers
are never automatically removed by mapped. Shared/Catalog authorize that work.

Cold attachment never publishes a usable address registration until admission
succeeds. An I/O error does not stale existing reads and can be retried. A mapped
but unverified body is not admitted. Warm pointer follow/address lookup does no
allocation, parsing, locking or OS work. Unmap/close require quiescence, remove
registrations before releasing mappings and write no shared bytes.
