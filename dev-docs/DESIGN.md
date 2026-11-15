# gyldan-mapped design

Status: 16 November 2026. Design for implementation, not a claim of completed
platform code or runtime verification. [REQUIREMENTS.md](REQUIREMENTS.md) is
authoritative. API spellings and the format choices below are proposals.
The sealing conflict in [dependency contracts](../../dev-docs/DEPENDENCY_CONTRACTS.md#s-01-allocation-rollover-mutation-and-sealing)
is an integration gate; this design does not claim its literal requirements
already have a mutually satisfiable implementation.

## Responsibility and scope

This repository implements a segment space using fixed-size files and process
mappings. It owns segment-kind headers and seals, mapping lifetime, the
process address registry, per-open segment indexes, mapped publication/control
storage, trust classification and replacement notification. It has no model,
container, allocation algorithm, transaction record or journal parser.

Production dependencies are generations for space/pointer/publication
contracts, catalog for common headers/identities/names/creation, files for
every OS operation, and base for semantic quantities, canonical fields and
checksums. Shared consumes mapped and owns recovery policy. Tests use
GoogleTest and gyldan-testing; generations exports the conformance suite run
again on real mappings here. No dependency on shared or the engine is added.

The implementation agent may add this member's headers, adapters, tests,
local build metadata and documentation when implementation is authorized.
It must coordinate provider API changes with their owners; it may not modify
another repository, requirements, an OS library or workspace structure as an
unannounced prerequisite. This task changes documentation only.

Replaying journals, choosing model roots, repairing damaged files, reclaiming
segments, tuning a seal threshold from an unmeasured replay rate, and background
checksum verification are outside this first implementation. The latter two
remain the explicit deferrals in the requirements.

## Contracts and modules

| Proposed module | Owned responsibility |
| --- | --- |
| `segment_header.h` | Segment-kind codec, canonical body bounds, seal codec and validation. |
| `segment_protocol.h` | Provider-neutral lifecycle, seal ordering, trust and replacement logic. |
| `segment_files.h` | Catalog-backed whole-file creation, admission/preparation and lazy attach. |
| `open_space.h` | One open's unit spaces, fixed segment indexes, lifetime ownership. |
| `address_table.h` | One process registry over a reserved sparse direct table. |
| `control_file.h` | Root-kind codec and per-unit publication/control mappings. |
| `seal_worker.h` | Immutable jobs, durable progress, errors and retry/reopen reporting. |
| `test_support/` | Byte-image protocol world, crash injection and generations mapped worlds. |

Generic protocols are header templates over a traits bundle. Disk traits use
files' `Mapping`, `AddressReservation`, `MutableFile`, `Folder`, boot source
and lock. Test traits replace byte storage and durability, not the OS mapping
API. Every caller-visible number is a named semantic type from base,
generations or this repository; no raw descriptor or platform handle escapes
files. New control-flow examples must be braced, with platform selection in
files' build-selected implementations rather than preprocessor conditionals.

| Consumed or provided contract | Semantics |
| --- | --- |
| Generations `SegmentSpace` | A prepared fixed segment-number index yields base, body bounds, tier and immutable registration identity. |
| Generations `WritableSpace` | Obtain a whole already-prepared segment; finish construction and request sealing. No resize is offered. The final freeze hook is coordinated with generations. |
| Generations `DatabaseSpace` | A separate aligned publication word and stable process-local space identity. Its atomic encoding belongs to generations. |
| Catalog common header | Catalog alone encodes fixed identity/version/role fields, reserved mutable dependency banks, closure receipts and names. It returns the kind-header and body offsets plus file-bound finalized-dependency tokens. |
| Files mapping | Aligned reserve, fixed file mapping, protection changes and durable mapped flush. No direct platform call here. |
| Files mutable file | Bounded positional seal/header writes, partial-write failure and device durability; no atomic-write assumption. |
| Shared handoff | Typed trust/replacement/refusal results, available sealed-body evidence and work requiring repair. No implicit journal replay. |

The proposed `SegmentFiles` facade retains create/open/view/check-seal/
publication/trust/record-boot/mark-replaced capabilities from the requirements.
Add explicit `prepare_segment`, publication preparation, writer-access phase
and capacity-admission capabilities rather than hiding their OS work inside
an allegedly constant-cost pointer operation. Exact signatures must compile
against generations and shared before implementation interfaces are frozen.

## Identity, layout and ownership

One `OpenState` owns one database open and its catalog/folder handle, root
mapping, unit spaces and mappings. A second open of the same database gets
different process-local space identities and mappings. It cannot accidentally
resolve the first open's runtime pointers. A snapshot holds a process-private
lifetime pin; no reader table or shared reference count exists. Runtime
pointers borrow that pin. Mapping teardown occurs only after its last valid
snapshot, operation and writer lease are gone.

An independently committed unit has its own tier space and direct table of
segment slots. Segment numbers are proposed to be **local to that tier
space**, as in the generations design. The fixed 16-bit index capacity makes
lookup independent of database size; typed exhaustion fails rather than wraps.
The source-address registration identifies which open and tier own a stored
pointer, so the encoded number has one interpretation. A database open may
aggregate many tier spaces without a shared allocation counter. Ordinary
stored pointers stay within one tier; generations' distinct `TierLink`
resolves an exact lower snapshot through an assembly-supplied resolver.

Each segment file consists of:

1. Catalog's common identity, reserved dependency banks and lifecycle metadata.
2. A versioned mapped-kind header, followed by reserved alignment padding.
3. The deterministic object body, beginning at `first_object` and ending at
   the configured whole-file extent. Generations owns objects and descriptors
   within this interval, including its allocation metadata.

Mapped-kind fields are the logical unit/space identity needed to validate a
lookup, `SegmentNumber`, `Tier`, configured byte size, body offset, format/layout
identifier, and a bounded seal slot. Their numeric values use base's exact
width big-endian fields; no C++ struct padding is serialized. Header lengths
and body bounds are validated with overflow-safe arithmetic before mapping or
creating an object view. The shared layout configuration supplies equal body
offsets and sizes to heap segments, so the same allocation calls have the same
coordinates. Do not duplicate generation-descriptor fields or slot meanings
in this file format.

The proposed seal contains a named sealed marker, format version, canonical
body extent, SHA-256 body digest and its own checksum. Body digest input is
exactly `[first_object, first_object + contents)`, including deterministic
zero padding; no common header, seal slot or mutable control bytes enter it.
The last unfinished suffix is excluded unless the finalized layout declares
it zero padding within the extent. The extent must agree with the frozen
generation/segment layout. Header identity is protected separately by catalog's
checksum, so digest exclusion does not mean identity goes unchecked.

Catalog's fixed identity prefix and reserved lengths do not change after
creation; its dependency banks remain writable until closure. Use the
[catalog dependency protocol](../../gyldan-catalog/dev-docs/DESIGN.md#reserved-dependency-receipts)
and returned `HeaderLayout`; do not restate its offsets or checksum domains.
`prepare_dependencies` may record a still-written predecessor's identity
without inventing its future digest. `finalize_dependencies`, after targets
close, returns a token bound to this file/open and exact dependency receipt.
Finalization never resizes a header or moves the object body.

Catalog's closed receipt carries the same typed body digest and names that
finalized dependency receipt. The kind seal is encoded against the same token.
Catalog compares declared digests; mapped recomputes the actual body digest.
Trust requires agreement among the kind seal, common closure, finalized
dependency bank, extent and actual body digest. An older valid written-state
bank cannot replace the receipt named by a closed file. Every header and body
byte is immutable after closure; missing or inconsistent metadata remains
untrusted rather than being rewritten into apparent validity.

File UUID is catalog identity, distinct from files' physical file identity.
Logical unit/segment coordinates identify its role. Exact reconstruction of a
closed segment preserves its original FileId, digest and coordinates so that
immutable dependency headers still resolve it, while the reconstructed file
has a new physical identity. Mutable segment/control replacement can use a
fresh FileId where catalog/shared's activation protocol permits that change.
Whole-file byte equality must not include boot identity, permitted new mutable
incarnation IDs or asynchronous seal progress. Shared's deterministic check
compares canonical object bodies and layout, with metadata checked against its
own invariants. Open mappings bind both catalog and physical identity, so an
old mapping is never retargeted solely because the catalog FileId is retained.

## Creation, admission and lazy attachment

Creation goes through catalog's staged creation callback. It validates the
configuration, allocates the full file size, writes the catalog and kind
headers and zero body, makes the file durable, and publishes its final name
with the files no-replace protocol. No segment becomes visible half-sized or
half-initialized. A racing creator receives a named refusal and never replaces
the winner. A lost/unknown namespace outcome is rechecked by identity through
catalog; it is not treated as a clean abort.

Prepare future whole segments outside the mutation/publication path. Capacity
admission supplies enough prepared files for the planned application, or
returns a named preparation failure before the engine begins applying it.
Shared owns the retry policy and may run a dry allocation plan or prepare a
bounded batch then restart an abandoned application. Preparation must not
alter the deterministic allocation sequence or consume committed segment
numbers merely because a worker ran early.

Precreation reserves catalog's dependency capacity while predecessor files may
still be written. The unit writer supplies conservative physical-reference
summaries as construction proceeds; mapped does not discover them by parsing
unknown model objects. Before closure, those summaries must be complete and
converted to catalog-owned dependency receipts. A target digest is filled in
only after its target is closed and trusted. This lets `S+1` be precreated
while `S` is active and later record references into `S`, without changing
either file's header size.

The finite dependency-capacity/graph scheme is still gated. The current
generations design permits an object in `S` to acquire a same-transaction
reference to a later allocation in `S+1`. Listing that dependency alongside
a conservative `S+1 -> S` predecessor edge creates a cycle, contrary to
CAT-21. Therefore a predecessor-chain scheme with two reserved entries is
not a proven representation for the currently allowed pointers. Receipt
timing is usable independently, but closure must refuse an unsupported graph;
it cannot omit an edge, impose an unapproved earlier-target rule, or silently
add relocation. The workspace contract review records this as S-05.

MAP-20 does not follow merely from a background thread: any finite reserve can
be exhausted by an unbounded transaction, and preparation can fail. The
proposed contract is that admitted application claims prepared capacity and
does no file creation inside its commit/publish path. The exact admission or
retry interface remains a provider/consumer decision. An arbitrary maximum
transaction size, silent blocking inside allocation, or a false promise of
infallible reserve is not part of this design.

Opening a known unit attaches only its control/required initial views. It does
not enumerate all segments. The general catalog scan is a separate integrity
operation. On first use of a segment not prepared in this open:

1. Return an internal typed attachment request without exposing a pointer.
2. Outside the hot resolver, ask catalog for the specific file, validate its
   common/kind identity, size and trust, and create a process-local mapping.
3. Initialize its registration and segment-index slot, then retry the original
   read against the same pinned generation. Never silently select a newer
   generation while servicing an attachment request.

Thus MAP-15's first-use preparation can perform I/O and allocate process
metadata; a **successful hot follow** still performs only bounded validation,
indexed loads and address addition under GEN-22. The internal miss is not
reported as database damage. Shared's public operation handles the retry.
No exact bound on a cold read's latency is claimed.

The catalog lookup must be concrete: a segment coordinate is not a file UUID.
Until catalog and shared agree a bounded coordinate-to-file locator, do not
assume a hidden manifest or perform a full scan on every miss. Catalog's
CAT-35 header-defined membership and CAT-50 naming rules constrain that
resolution; the contract review records it as an integration handshake.

Within one process, concurrent attachment is serialized only in the local
preparation path or installs a winner with compare-exchange. A losing mapping
is deregistered and released. Prepared pointer reads take no mutex and never
modify shared database bytes. Missing file, foreign identity or bad header is
a typed refusal supplied to shared for possible reconstruction.

## Process address registry and mapping lifetime

Reserve a direct array covering the supported process address range, with one
atomic registration pointer per fixed-size address slice. The slice size and
address width are process-runtime configuration, not persistent fields.
Reserve virtual address space through files and commit only table pages used
by registered segment ranges. Ensure address arithmetic and the complete
reservation size are representable before attempting the reservation.

Segment reservations are slice-aligned and rounded to whole slices, using
files' aligned reservation capability. No slice may contain two independently
owned segment reservations. The record contains its space owner, full reserved
bounds, actual mapped/body bounds, tier and semantic segment number. Entries
for the entire reserved range point to that one immutable record; padding
addresses still fail actual body bounds checks.

Register only after mapping and metadata validation succeed. Publish record
pointers with release ordering; lookup shifts the address, loads one entry
with acquire ordering and performs bounded range validation. This is not a
growing map, interval-tree search or lazily allocated lookup. Empty uncommitted
table pages are made accessible before an address that can be queried is
exposed. Registry initialization is an explicit open/runtime setup failure,
not an allocation hidden on a successful pointer read.

The application/native binding must supply one process registry to all mapped
spaces. Do not rely on separate template statics in independently loaded
shared libraries to become one registry automatically. The first package has
one linked native runtime; any future multi-runtime embedding needs an explicit
registry-sharing ABI, which is not introduced here.

When final lifetime ownership ends, clear all entries with release ordering,
then unmap/release the range and retire the registration record. Valid readers
retain the owner pin and therefore cannot race final teardown. An arbitrary
raw address queried after its owner dies is outside the pointer contract;
the table is not a general mechanism for making use-after-free safe. Rebuild
does not repoint old registrations to new files.

## Writer protection and publication control

Every open, including a read-write open, maps segment data read-only by
default. Only the holder of that unit's writer lease promotes currently
transaction-writable mappings. That lease never authorizes changing a
published object. Checked store references enforce byte ownership even where
the same physical page contains old bytes and the transaction's new suffix.

Before the journal-before-visible callback, the generations preparation phase
finishes mutation and invokes the provider's fallible protection step. It
revokes all writable segment mappings held by that transaction and prepares
nonallocating publication/seal notifications. A proved abort may later restore
writability only to the abandoned suffix being reused. A later transaction may
promote the still-unfrozen allocation frontier, while ownership checks continue
to exclude its published prefix. A frozen published segment never becomes
writable again. After the durable callback,
logical freeze and the release publication store must be nonthrowing. An
abandon also revokes its writer mappings before relinquishing writer ownership.

This protocol is needed because one process cannot change another process's
page protections. No idle writer process retains a writable mapping that
another process could seal. Read-only clients always map all segment files
read-only. A protection failure fails the session closed and prevents further
valid mutable views; it must not be reported as an ordinary successful commit
or silently release a still-usable writer lease. Exact failure cleanup is a
files/generations/shared acceptance case.

One never-sealed root/control mapping per independently written unit contains
the generations-owned aligned publication word, layout/host-byte-order marker,
boot identity and replacement state. Catalog owns its common file identity;
mapped owns the root-kind layout. Only the writer/recovery owner changes boot
and publication metadata. Each read acquire-checks replacement state around
publication acquisition so replacement cannot silently masquerade as a current
snapshot. Pinned views retain the old mappings but report replacement at the
next public operation; they are not moved in place.

Persistent numeric fields remain big-endian. The host-byte-order marker is a
separate compatibility check for concurrent atomic use; it does not redefine
header encoding. Refuse an incompatible marker before interpreting mapped
atomic state. Generations owns lock-free atomic representation/alignment
checks; mapped supplies correctly aligned shared storage and platform tests.

`mark_replaced` monotonically changes the old control state to superseded.
Shared orders that transition before replacement activation and decides which
files to retain, replace or rebuild. Mapped neither deletes the old files nor
guesses a new control pathname. Read-only sessions cannot record a new boot,
repair headers, seal a segment or rebuild missing data.

The proposed root-kind activation record carries logical unit identity,
monotone incarnation, predecessor root FileId, named prepared/active/replaced
state, candidate publication locator and an opaque journal-coverage mark.
Shared supplies and interprets the coverage mark; mapped frames and checksums
it without parsing journal records. Two sequence-numbered checksummed slots
allow an opener to reject torn activation metadata. Their codec and bounds
are owned here; slot updates use files' positional-write/durability protocol.
Open/recovery reads these slots through files rather than racing a non-atomic
mapped C++ struct. The hot publication and replaced words retain their separate
generations-owned atomic access contract.

Under the maintenance ownership below, shared prepares a new root first,
marks the old root replaced next, and activates the new root last. An opener
finding old-replaced/new-prepared hands that state to shared for completion or
rebuild; it does not select whichever pathname is newest. A cached root hint
is an acceleration hint only. A full catalog scan can expose candidate roots,
after which shared validates their incarnation/predecessor relationships.
These activation records are not a manifest of database membership and do
not solve the segment-coordinate locator gate.

## Sealing protocol and the S-01 gate

The conditional design baseline has distinct states:

| State | Allowed changes / trust |
| --- | --- |
| prepared | Whole file exists, not yet claimed for a published allocation frontier. |
| allocating | One frontier accepts new allocations; only current transaction-owned bytes may change. |
| allocation_closed | Rollover moved allocation elsewhere, but the same open transaction may still edit its own bytes here. |
| frozen | Successful finalization made the body immutable; eligible for asynchronous durability work. |
| sealing | Body sync and seal/closure metadata protocol is in progress; no durable trust yet. |
| durable_sealed | Valid durable seal and receipt; mappings remain read-only permanently. |
| untrusted / replaced | No new object view is returned; shared receives a reason and owns recovery. |

The `allocation_closed` distinction conflicts with literal GEN-90/91; it is
the proposed resolution, **not a silently approved requirement change**.
Aborted transactions discard their prospective closures and restore the last
published mark. No durable seal job is launched for an unpublished transaction
that may still be abandoned. Once finalization commits, later transactions
cannot edit those frozen body bytes.

For one eligible frozen segment, the worker performs:

1. Obtain exclusive seal-job ownership without the unit writer lock. Check
   current identity, immutable extent and existing seal; a completed seal is
   verified/skipped, never rewritten as routine maintenance.
2. Verify that every required dependency target is closed and trusted. If a
   target is still written, leave this job pending, release the lease and
   retry in dependency order; never hold a lease while waiting for another
   sealer. Ordinary commits continue. Once ready, call catalog's
   `finalize_dependencies` to obtain the file-bound finalized receipt token.
3. Flush the frozen body mapping and finalized dependency receipt, completing
   the files device durability operation for both. A failure retains
   untrusted/unsealed state and reports the error.
4. Compute or validate the SHA-256 of the exact frozen extent; write the kind
   seal and catalog's compatible closed receipt, both tied to the finalized
   dependency token. Use their owning codecs and reserved header locations.
5. Sync the file again, making the seal and closure durable. Only after success
   report `durable_sealed` to the process-local progress observer.

The seal-job lock uses the same files primitive as all other locks, with a
catalog-defined unit/purpose name. It is independent of the writer lock, so a
slow sync does not prevent a new transaction in the next segment. The lock
is released by process death and makes retry ownership explicit. It is the
same per-unit **seal-job/maintenance lease** used to exclude sealing during
rebuild, independent copy and activation; separate names for these purposes
must not accidentally create independent locks.

The common acquisition hierarchy is explicit:

1. A maintenance operation acquires every affected unit's writer lock in
   sorted logical unit-identity order.
2. It then attempts those units' seal-job/maintenance leases in that same
   order. Every attempt is nonwaiting. On any busy result it releases every
   acquired lease and writer lock before changing a file or control state.
3. Only with the complete set held may it revalidate identities and change
   headers, perform copy/rebuild replacement or activate a new incarnation.
4. Release maintenance leases before writer locks. A seal worker acquires
   only its unit's seal-job lease and never attempts a writer lock. Ordinary
   commits take only writer ownership and do not take the seal-job lease.

Consequently a paused sealer cannot write a header concurrently with replacing
that file, and an ordinary writer can continue in prepared mutable segments
while the sealer syncs frozen ones. This protocol does not add a second OS
lock primitive or permit a retry loop to wait while retaining a partial set.

The worker prevalidates identity again after taking ownership. It never seals
a stale file incarnation discovered before a rebuild. Failures before the
second successful sync leave the result unsealed/untrusted; a later successful
sync on a poisoned file handle is not proof that the failed protocol succeeded.
Reopen/recovery revalidates actual bytes through the files failure contract.

A crash can preserve any unsynced subset. A valid closed receipt with a torn
kind seal or mismatching dependency bank is insufficient; a valid seal with
corrupted body is damage. No body, dependency bank, identity or closure metadata
is rewritten after a completed closure.
No seal record is appended after the body, and no mutable publication word is
inside a segment. New mappings of durable sealed segments are read-only;
existing inactive writer mappings were already revoked by lease finalization.

MAP-26 permits several frozen segments awaiting durable seals while commits
continue. Therefore restart work is bounded by the **not-yet-durably-sealed
span**, not necessarily one segment. A transaction may cross several segments,
and replay may need to begin at the complete transaction/descriptor before a
seal boundary. The strict one-segment statement in SHR-47 needs revision or a
different demonstrated protocol; this design does not conceal a seal backlog,
block commits to force that bound, or add a transaction-size restriction.

## Trust, cold validation and failures

`trust()` is structured evidence, not one boolean sufficient for all segments.
The open records current boot, root/control compatibility, replacement status
and per-segment verification state. Same-boot unsealed data may be accepted
only under the shared recovery policy and known current publication. Boot
identity does not detect all same-boot I/O loss or corruption.

After a boot change, root and unsealed segments are not trusted. For a closed
segment, first use validates header/extent/seal/receipt, then hashes its body
and compares the digest. Cache a successful check only in this open for the
same file identity and boot. Background checksum verification remains deferred.
Cold checksum work is proportional to the segment extent; it is not part of
bounded trusted open or the hot resolver. Damage is reported to shared for
segment reconstruction, never ignored because another generation is readable.

Required refusal names are missing, already-existing, not-a-segment,
wrong-kind, unsupported-format, incompatible-host-byte-order, damaged,
foreign-database, wrong-segment-number, other-boot and replaced. Add wrong
unit/tier, invalid extent, unavailable preparation capacity and stale file
incarnation as explicit proposed reasons where the existing set is insufficient.
OS failures retain the files operation/reason; base damage is not used for
ordinary missing capacity. Success paths do not allocate diagnostic strings.

No automatic in-place repair follows an error. Shared may acquire the unit's
maintenance ownership and reconstruct files from the journal. A read-only
caller that requires such repair receives a named recovery-required result;
it does not quietly become a writer. OS page-in faults from a mapped load are
not converted into a false successful read by a generic signal handler.

## Tests and requirement coverage

Protocol tests use a `BufferedSegmentImage` test binding: an owned byte array
feeds the actual header/seal/protection state machine and MemoryFile supplies
durable-byte snapshots and injected positional-write/sync failures. This is
mapped test support, not a fictitious files memory-mapping implementation.
Shared can use it with the same generations engine for recovery tests. Actual
mapping, protection, address-table and interprocess tests use real files and
helper processes on each target system.

| Requirements | Design coverage | Acceptance checks owned here |
| --- | --- | --- |
| MAP-1, MAP-3 | Scope and traits | Include/target/source audit finds no model knowledge or direct OS call. |
| MAP-2 | Space contracts | Run all exported generations tests on mapped worlds, including checked/unchecked stores, failure hooks, rollover and old snapshots. S-01 cases remain gated until resolved. |
| MAP-4 | Files adapters | Build/run native mapped suites on macOS, Linux and Windows; host results do not stand in for other targets. |
| MAP-10, MAP-11 | Header ownership/layout | Catalog+kind codec golden vectors, field round trips, unknown versions, malformed bounds and seal validation. |
| MAP-12, MAP-13 | Whole creation | Track size/base/number/tier through many commits; no resize/move, reject mismatch or truncated file before returning a view. |
| MAP-14, MAP-50, MAP-51 | Open/tier identity | Two opens, several independent tiers and repeated local segment numbers resolve through the correct owning space; cross-tier ordinary pointers refuse. |
| MAP-15 | Cold attachment | Second process receives a pointer to a newly created segment; attach exactly once, retry same snapshot, then instrument zero allocation/no OS work on warm follows. |
| MAP-16 | Staged creation | Fail every write/sync/rename phase and race creators; no partial final file and exactly one successful name owner. |
| MAP-17, MAP-18, MAP-19 | Address registry | Shift/load lookup counts independent of mapped segment count, sparse committed-page accounting, full-range registration and teardown, two-open aliases, boundaries and zero entries. |
| MAP-20 | Capacity admission | Count no file creation inside admitted apply/publish; exhaust preparation and inject failure before apply. Test a transaction larger than one reserve batch without silent size cap. |
| MAP-21, MAP-22, MAP-23, MAP-24 | Seal state machine | Crash at every dependency-bank update, body/receipt flush, kind-seal write, closure write and final sync; enumerate partial retained bytes. No invalid/torn or mismatched receipt produces trust, no end-of-body marker exists. |
| MAP-25, MAP-60 | Writer protections | Helper writes through reader and sealed mappings fault; idle read-write process cannot retain a valid writable sealed view after another writer advances. Inject revoke failures. |
| MAP-26 | Independent seal worker | Delay/fail sealer while later prepared segments commit; seal-job lock never holds writer lock. Explicitly assert backlog reporting rather than a false one-segment bound. |
| MAP-30, MAP-31, MAP-32 | Control mapping | Publication stays writable outside sealed files; boot/host-order fields survive reopen; incompatible host marker refuses before atomics use. |
| MAP-40, MAP-41, MAP-42 | Trust | Boot-source change invalidates root/unsealed trust; unchanged valid seals survive; corrupt each body/seal/receipt field, check first-use verification and cached identity scope. |
| MAP-43 | Replacement | Mark old root replaced, activate another incarnation, and prove old readers receive replacement instead of retargeted pointers. Interrupt each transition with shared's harness. |
| MAP-70 | Named refusals | One fixture for each required reason; assert structured codes rather than error-text matching. |

Cross-repository tests add real writer termination at commit/seal boundaries,
readers observing only complete published descriptors, tier concurrency and
rebuild with old readers still pinned. Shared owns journal truth and final
recovery outcomes; mapped supplies crash points and checks its own state.
Pause a seal worker immediately before its header write, then attempt rebuild,
copy and activation: maintenance must report busy and release its writer locks
without a change. After the sealer releases, maintenance must reacquire the
complete ordered set and revalidate the file incarnation before replacing it.
Also pause maintenance after its lease acquisition and prove a second sealer
cannot enter; ordinary unrelated-unit commits continue.
Precreate `S+1` while `S` is active, add a later reference from `S+1` into `S`,
freeze both, seal `S`, finalize `S+1`'s receipt with `S`'s actual digest, then
seal `S+1`. Assert fixed header extents throughout, matching pinned dependency
digests, and no writes to `S` after its closure. A successor whose target is
not closed remains queued without holding a writer lock or blocking commits.

Fast syntax-aware checks inspect all project headers and any adapters,
including unselected platform sources in dependencies' own checks. They enforce
braced control flow and no conditional compilation in project C++. Such
checks neither prove durable I/O nor claim all platform variants ran.

## Rationale and remaining decisions

Immutable generation descriptors and release/acquire publication give readers
a stable state without taking the writer lock. Visibility is distinct from
durability: a seal may vouch for a body only after the body's durability has
been established. The ordered body-sync/seal-sync protocol supplies that
boundary. Boot identity alone cannot protect against same-boot volume failures.

Pointer resolution is multiplied across every data-structure operation.
Successful warm resolution therefore performs bounded validation and indexed
loads, with no allocation or diagnostic formatting. Cold attachment and
checksum verification occur at explicit preparation boundaries. Whole files
are prepared before admission because file allocation may wait on filesystem
or device work; moving that work outside commit keeps its cost explicit.
These are algorithm and scheduling choices, not measured latency promises.
The [shared design rationale](../../dev-docs/DESIGN_RATIONALE.md) describes
their relationship to deterministic allocation and recovery.

Before durable integration can be accepted, generations/mapped/shared must
resolve S-01, including abort reuse, repeated own-transaction writes across
rollover and seal backlog recovery. Catalog must settle the bounded coordinate
locator and S-05's dependency graph/capacity conflict; the reserved receipt
timing does not resolve forward cross-segment references. Files must demonstrate its platform
durability and boot-identity contracts, especially currently unverified Windows
namespace durability. These are visible feasibility/contract gates, not
permission for this member to change provider requirements or infrastructure.

## Implementation sequence and completion

1. Compile a minimal mapped-world adapter against generations' space concepts
   and files' reservation/protection/mutable-write capabilities. Agree layout,
   locator, dependency graph/capacity, writer-phase and test-binding contracts
   with their owners.
2. Implement kind-header/control codecs and protocol-only tests on byte images,
   including seal/receipt digests and every refusal reason.
3. Implement whole staged files, aligned mappings and the process registry;
   validate two opens and generations' full mapped conformance suite.
4. Implement preparation/admission and cold attachment retry; measure allocation
   and OS-call counters on the warm resolver path.
5. Implement writer protection transitions and conditional sealing lifecycle
   after the S-01 requirement disposition. Exercise slow/failing sealers and
   crashes before adding shared recovery integration.
6. Implement trust/replacement signaling and run real process/platform tests.
   Shared then demonstrates journal-driven restart and segment reconstruction.

Completion means all MAP acceptance checks pass on the target matrix, provider
contracts compile, real protections and cross-process visibility are verified,
and S-01/S-05/locator gates have explicit dispositions. An independently testable
header or mapping implementation is useful progress; it is not evidence that
the unresolved durable recovery bound has been met.
