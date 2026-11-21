# gyldan-mapped design

Status: 17 November 2026. The selected native implementation and provider
handshake are recorded in [API.md](API.md); executed evidence and remaining
integration boundaries are in [VALIDATION.md](VALIDATION.md).
[REQUIREMENTS.md](REQUIREMENTS.md) remains authoritative. The detailed rationale
below predates implementation; API.md supersedes its proposed module split
and illustrative signatures.
[ROOT_FORMAT_V2.md](ROOT_FORMAT_V2.md) records the coordinated Shared root
format, atomic publication, durable lineage, typed inspection and activation
interfaces implemented after the initial checkpoint.
MAP-23 settles CRC-32C for both contents and seal-record checksums. MAP-7 and
CAT-23/24 assign segment/root header interpretation to mapped, supplied to
the catalogue through shared. Common headers stay immutable under CAT-64.
GEN-90 through GEN-96 and MAP-27 settle publication-time sealing and
rewind/reuse before publication. The common header records direct parent
handles, and MAP-37 requires explicit rebuild readiness before current use.

## Responsibility and scope

This repository implements a segment space using fixed-capacity files and
process mappings. Every segment keeps its configured physical length for life,
including after sealing. It owns segment-kind headers and seals, mapping lifetime, the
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
segments, tuning the configured segment size from an unmeasured replay rate,
and background checksum verification are outside this first implementation. The latter two
remain the explicit deferrals in the requirements.

## Contracts and modules

| Proposed module | Owned responsibility |
| --- | --- |
| `segment_header.h` | Segment-kind codec, canonical body bounds, seal codec and validation. |
| `segment_protocol.h` | Provider-neutral lifecycle, seal ordering, trust and replacement logic. |
| `segment_files.h` | Catalog-backed whole-file creation, initial unit mapping, admission and later demand attachment. |
| `open_space.h` | One open's unit spaces, fixed segment indexes, lifetime ownership. |
| `address_table.h` | One process registry over a reserved sparse direct table. |
| `control_file.h` | Root-kind codec and per-unit publication/control mappings. |
| `seal_worker.h` | Immutable jobs, durable progress, errors and retry/reopen reporting. |
| `test_support/` | Byte-image protocol world, crash injection and generations mapped worlds. |

Generic protocols are header templates over a traits bundle. Disk traits use
files' `Mapping`, `Reservation`, `File`, `Folder` and boot source. Test traits replace byte storage and durability, not the OS mapping
API. Every caller-visible number is a named semantic type from base,
generations or this repository; no raw descriptor or platform handle escapes
files. New control-flow examples must be braced, with platform selection in
files' build-selected implementations rather than preprocessor conditionals.

| Consumed or provided contract | Semantics |
| --- | --- |
| Generations `SegmentSpace` | A fixed segment-number index yields base, body bounds, tier and immutable registration identity. `view(number)` attaches a missing target before returning and can propagate the provider's I/O error. |
| Generations `WritableSpace` | Obtain a whole already-prepared segment of the configured capacity; finish construction and request sealing with the frozen used end. Physical length never changes; the used extent bounds checksum and object-body access. |
| Generations `DatabaseSpace` | A separate aligned publication word and stable process-local space identity. Its atomic encoding belongs to generations. |
| Catalog common header | Catalog alone encodes identity/version/role fields, immutable direct-parent handle lists and names. It returns the kind-header and body offsets; mapped never rewrites the named file's common header. |
| Files mapping | Aligned reserve, fixed file mapping, protection changes and durable mapped flush. No direct platform call here. |
| Files file and mapping | MAP-21 uses read-only mapped-body durability, bounded `File.write_at` for the kind seal, then `File.sync`. `File.make_read_only` applies the separate filesystem guard afterward; it does not establish seal validity. |
| Shared handoff | Typed trust/replacement/refusal results, available sealed-body evidence and work requiring repair. No implicit journal replay. |

The proposed `SegmentFiles` facade retains create/open/view/check-seal/
publication/trust/record-boot/mark-replaced capabilities from the requirements,
plus the readiness operations of MAP-37.
Publication preparation, writer-access phase and capacity-admission
capabilities remain proposed writer-side seams. Pointer access itself uses
the existing `view(number)` seam: it may attach a later unmapped segment and
propagate an I/O error, without a caller preparation requirement. Exact
signatures must compile against generations and shared before implementation
interfaces are frozen.

## Identity, layout and ownership

One `OpenState` owns one database open and its catalog/folder handle, unit
spaces, root mappings and segment mappings. A second open of the same database gets
different process-local space identities and mappings. It cannot accidentally
resolve the first open's runtime pointers. A snapshot holds a process-private lifetime pin on its space; no reader table
or shared reference count exists. It does not cache raw segment addresses in
runtime pointers. Explicit unmapping requires caller-established quiescence
of raw memory access (MAP-5); the same space/segment/offset runtime pointer
still names the object after remapping at another address (MAP-13, GEN-28).
Final teardown releases resources only after owners and operations are gone.
Close/destruction performs no flush, seal, boot update or other shared write
(MAP-63), including when releasing inherited resources after process fork.
Retained stale reads additionally retain all backing needed by their captured
view, including targets not yet mapped when the commit failed.

An independently committed unit has its own tier space and table of segment
slots. The table has two levels indexed by the segment number; its leaves of
256 numbers are created on first use and freed only with the space, so an
open allocates only the leaves its numbers need. Segment numbers are **local to that tier
space**, as in the generations design. The fixed 16-bit index capacity makes
lookup independent of database size; typed exhaustion fails rather than wraps.
The source-address registration identifies which open and tier own a stored
pointer, so the encoded number has one interpretation. A database open may
aggregate many tier spaces without a shared allocation counter. Ordinary
stored pointers stay within one tier. GEN-73 permits only plain tier identity
and generation numbers to cross a tier. The assembly uses those values to
select lower snapshots; mapped supplies no cross-tier pointer or `TierLink`.

Each segment file consists of:

1. Catalog's immutable logical database/file/unit identity and direct-parent
   handle list.
2. A versioned mapped-kind header, followed by reserved alignment padding.
3. The deterministic object body, beginning at `first_object`, with allocation
   capacity ending at the configured original whole-file extent. Generations
   owns objects and descriptors within this interval, including its allocation
   metadata. After sealing only the recorded used extent contains retained
   body data; the unused physical tail remains allocated at the original length.

Mapped-kind fields are the logical unit/space identity needed to validate a
lookup, `SegmentNumber`, `Tier`, configured byte size, body offset, format/layout
identifier, and a bounded seal slot. Their numeric values use base's exact
width big-endian fields; no C++ struct padding is serialized. Header lengths
and body bounds are validated with overflow-safe arithmetic before mapping or
creating an object view. The shared layout configuration supplies equal body
offsets and sizes to heap segments, so the same allocation calls have the same
coordinates. Do not duplicate generation-descriptor fields or slot meanings
in this file format.

The immutable segment-kind fields, including number, tier and original
whole-file capacity, have their own CRC-32C written at creation (MAP-11/87).
A valid common
header cannot hide corruption in that kind-owned block. The proposed seal
contains a named sealed marker, format version, canonical body extent, the
generation whose publication sealed it (MAP-29), a CRC-32C body checksum and
a separate CRC-32C over the complete seal record including that generation.
`sealed_by` returns the recorded generation when a seal is valid.
Body checksum input is
exactly `[first_object, first_object + contents)`, including deterministic
zero padding; no common header, seal slot or mutable control bytes enter it.
The last unfinished suffix is excluded unless the finalized layout declares
it zero padding within the extent. The extent must agree with the frozen
generation/segment layout. Header identity is protected separately by catalog's
checksum, so digest exclusion does not mean identity goes unchecked.

Keep immutable configured capacity separate from the frozen used end
`first_object + seal.contents`. Physical EOF always equals capacity. Freeze the used end
from the allocator's retained extent, including allocation metadata, descriptors
and required interior padding, before starting seal work. No extra persistent
length field is needed. A shorter or longer file is wrong-length damage even
with a valid seal. No unused-tail sweep or truncate is performed. A known
sealed used end excludes unused bytes from object-body bounds without changing
the file length. The proposed generations view uses `capacity()` for the
immutable original size and
`first_object()`/`end()` bound safe object bytes. Once the exact frozen extent
is available, a sealed view's `end()` is its used end. Before a delayed seal
notification/record supplies it, another open may retain the validated
full-capacity bound with existing snapshot/allocation checks; it cannot write.
This adds no reader wait, replay-on-read or shared extent table. An unsealed
view's end is capacity; every body end is bounded by the full mapping length.

Catalog's complete common header is immutable after naming (CAT-64). Use its
returned `HeaderLayout`; do not restate common offsets or checksum domains.
The creator supplies the handle's agreed `parents` list before creating any
root or segment file. Every file of that handle, including prepared and
replacement files, repeats the same list. A root has no parents and may use
the logical database UUID as its unit UUID; a first-build child has one parent
in that database. Catalogue owns parent consistency and cycle validation.
Multiple-parent handle inheritance is deferred, while the header representation
is already a list. Mapped neither assigns inheritance precedence nor interprets
model values. Object pointers between segments add no common-header edges.

Mapped supplies readers for its segment and root headers (MAP-7). The segment
reader validates the private metadata and seal, reporting the seal's CRC-32C
for a closed file; an invalid seal means unsealed under MAP-24. Roots remain
written. Shared supplies these readers to catalogue instances. Catalogue
reports each file's recorded checksum; mapped recomputes the actual segment
checksum
when verification is required. Header reporting alone does not establish body
trust or permission to write.

File UUID is catalog identity, distinct from files' physical file identity.
Logical unit/segment coordinates identify its role. Exact reconstruction of a
closed segment preserves its original FileId, checksum and coordinates so that
existing identity/coordinate observations still resolve it, while the
reconstructed file
has a new physical identity. Mutable segment/control replacement can use a
fresh FileId where catalog/shared's activation protocol permits that change.
Whole-file byte equality must not include boot identity, permitted new mutable
incarnation IDs or asynchronous seal progress. Shared's deterministic check
compares canonical object bodies and layout, with metadata checked against its
own invariants. Open mappings bind both catalog and physical identity, so an
old mapping is never retargeted solely because the catalog FileId is retained.

## Creation, admission and demand attachment

Creation goes through catalog's staged creation callback. It validates the
configuration, allocates the full file size through the zero-readable storage
operation, writes the catalog and kind headers, makes the file durable, and publishes its final name
with the files no-replace protocol. No segment becomes visible half-sized or
half-initialized. A racing creator receives the named already-there refusal
and never replaces the winner. MAP-83/FILES-27 distinguish successful cleanup
from cleanup failure. Successful cleanup removes the attempt's created names,
leaves the open unchanged and keeps the unassigned number available. If
removal or namespace sync also fails, retain both the original failure and
cleanup causes with observed paths, physical identities, surviving state and
uncertainty; never report unproven absence. A final named file can be complete
and valid while naming durability is uncertain, so it is not automatically
corrupt or a leftover. An original I/O error must not become an already-there
refusal merely because cleanup failed. Retry revalidates what actually remains
under existing ownership and never blindly overwrites the same file or another
creator's winner. Test failure both before and after naming, including the
cleanup failure itself. These namespace diagnostics are distinct from a
journal transaction UUID's commit outcome.
Cleanup of leftovers from process death is separate: mapped deletes none
unasked, and shared supplies the unit writer authority and the catalogue
classification required by MAP-84.

Root creation also runs under the caller's unit writer authority. Before the
root receives its final name, mapped supplies a descriptor location to
generations' `publish_first_generation` and has that first generation
published in the staged root (MAP-33/34/35). The boot record is initially
absent. A root never becomes discoverable with a null publication. Creation
under the shared name still determines the one winner; a losing thread or
process leaves no root/segment namespace changes when cleanup succeeds.
If cleanup fails, the compound diagnostic records the actual known state
under the same MAP-83/FILES-27 rule.
Damaged or unsupported roots use the same named refusal boundary as segment
headers (MAP-36).

Creating or mapping a segment does not read or zero its unused body, nor request
whole-body prefetch or prefaulting. Initial handle loading maps its existing
segment files without walking their bodies to populate pages. Rollback keeps
the files without clearing them; later allocations initialize only the ranges
they actually use. Required headers, seal checksums and first-use integrity
verification retain their explicit access extents. Disk capacity is reserved
under FILES-43, while the OS manages resident pages and may cache or read ahead.
Verify application access ranges and absence of population requests on all
three platforms; do not promise an exact resident page count.

Validate the segment size through generations before creating any file
(MAP-80/81/88). Its unit must be a whole number of files' mapping units, checked
at compile time. Check configured capacity, seal metadata and physical length
before mapping (MAP-82). Every segment requires exactly full capacity, sealed
or not. Refuse a shorter or longer file as wrong-length damage before mapping;
do not enlarge it to fit the header. Generations rejects an allocation too
large for the configured usable body as `AllocationRefused(too_large)` before
files, segment numbers or allocation marks change (GEN-37, MAP-80). It does
not create an oversized segment. Retained files reuse the same configured
capacity after ordinary abort; variable-size reuse belongs to future work.

Prepare future normal-sized whole segments outside the mutation/publication path. Capacity
admission supplies enough prepared files for the planned application, or
returns a named preparation failure before the engine begins applying it.
Shared owns the retry policy and may run a dry allocation plan or prepare a
bounded batch then restart an abandoned application. Preparation must not
alter the deterministic allocation sequence or consume committed segment
numbers merely because a worker ran early.

Precreation respects CAT-64 because logical database identity, owning handle
and its direct-parent list are known before the file receives its final name.
Those ancestry fields do not grow when later objects acquire cross-segment
pointers. A future segment's contents checksum is neither predicted nor inserted
into another file's common header. The kind-owned seal records its own completed
body's CRC-32C when sealing occurs. Shared and mapped still validate that every
segment needed by the published generation exists and belongs to the selected
working set; handle ancestry is not a substitute for that check.

MAP-20 does not follow merely from a background thread: any finite reserve can
be exhausted by an unbounded transaction, and preparation can fail. The
proposed contract is that admitted application claims prepared capacity and
does no file creation inside its commit/publish path. All first-build segments
have the configured capacity. The exact admission or
retry interface remains a provider/consumer decision. An arbitrary maximum
transaction size, silent blocking inside allocation, or a false promise of
infallible reserve is not part of this design.

Every database open first performs the catalogue header inventory required by
CAT-39 and SHR-11/13, including explicitly named opens. Opening one handle/unit
maps its control and every existing segment in its selected working set before
exposing a usable handle. It does not map unrelated handles or change ancestor
opening policy. This adds mapping cost to header inventory, without requiring
blanket body verification or journal replay. A physical mapping whose required
first-use body check is pending stays private and unadmitted: it cannot yield
a usable segment view or address registration. `state(number)` can report the
physical mapping without claiming that admission is complete. Check working-set
identity and
readiness around admission so an open cannot combine replacement sets. If
opening fails, release only that attempt's newly owned mappings, registrations
and file handles; no partially opened handle escapes and other opens survive.

A segment created after that inventory, including one created by another
process while this handle remains open, attaches on first pointer use. The
same applies after an explicit safe unmap. Direct stored and runtime pointer
operations call `view(number)` to resolve an unmapped target before any
dereference. Cold attachment validates and maps the file, may allocate local
resources and perform I/O, and propagates files' ordinary I/O exception in
checked and unchecked access. No signal handler, universal preload of other
handles or caller prewarming step is required. The access retains the same
captured generation and handle identity, never a silently newer snapshot.
GEN-22/23/29 reserve fast-path guarantees for available targets whose mapping
and required first-use validation are complete. Merely having a virtual
mapping does not establish that state. `view(number)` also admits an existing
private mapping by completing MAP-41's required integrity check before body
exposure. A path that can attach or require that validation is not
unconditionally `noexcept`; checksum mismatch retains MAP-70's named damage
refusal in either pointer policy, distinct from MAP-71's system I/O failure.

The catalogue inventory associates validated unit/working-set/segment
coordinates with file UUIDs and observed paths. That is the initial mapping
for cold attachment; a segment coordinate is not itself a file UUID. An open
attaches each segment that inventory lists by the name observed there.
Segments that the inventory lists attach without a further scan unless a
listed name has gone or now leads to another physical file; identity is
checked before the header is read. A file
created later is found through the agreed CAT-50 naming convention and
revalidated before insertion in the local inventory. A mismatch is reported,
not hidden by accepting a filename as membership authority. No persistent
membership manifest or scan on every ordinary pointer follow is required.

Within one process, concurrent attachment installs one admitted winner with
compare-exchange. Every candidate completes the required header, length,
identity, mapping and applicable trust checks before its view or registry
entries become visible. A losing candidate releases only its own resources;
it cannot clear the winner's registration. Failure exposes no partial view,
preserves existing valid mappings and leaves the slot retryable. A retry
revalidates identity and replacement state. Already admitted pointer reads take
no mutex, allocate nothing and never modify shared database bytes. Missing
file, foreign identity or bad header is a typed refusal supplied to shared
for possible reconstruction; permission, address-space and mapping failures
retain files' I/O cause instead.

## Process address registry and mapping lifetime

Keep one atomic registration pointer per 4 MiB slice for addresses below 2^48,
as the settled MAP-17 choice requires. These are fixed runtime constants, not
persistent fields or caller tuning parameters. The 2^26 entries are held in
64 KiB leaves of 8192 entries, each covering a 32 GiB window. A
constant-initialised static top array of 8192 leaf pointers (64 KiB of
zero-initialised static storage) names them; a null pointer means the window
has no leaf. Each leaf is a files zero-readable `Reservation` (FILES-45),
reserved under the registry mutex by the first registration in its window and
never released while the process runs. Only leaves in use consume memory: on
Windows each is committed and counts against commit limits, and on macOS and
Linux only written leaf pages consume physical memory (MAP-19). A process
whose segments all lie in one window uses 128 KiB. Do not implement an
unreadable sparse reservation or demand-commit on lookup. Leaf size and count
are compile-time constants, checked statically. A leaf reservation failure is
an explicit setup error of the open or later attachment whose registration
first needs that leaf; it publishes no entry.

Segment reservations are slice-aligned and rounded to whole slices, using
files' aligned reservation capability. No slice may contain two independently
owned segment reservations. The record contains its space owner, full reserved
bounds, actual mapped/body bounds, configured capacity, tier and semantic
segment number. Native mapped bounds end at full capacity; when the frozen
extent is known, a sealed body's bounds end there without shortening the file.
Entries
for the entire reserved range point to that one immutable record; padding
addresses still fail actual body bounds checks.

Register only after mapping, metadata validation and any required first-use
integrity check succeed. Initial private mappings may therefore await admission
without any usable registry entry. Registration reserves every leaf its range
needs before it publishes any entry. Publish leaf and record pointers with
release ordering; lookup shifts the address, loads the window's leaf pointer
and then one entry, each with acquire ordering, and performs bounded range
validation. A null leaf pointer is a miss. This is not a growing map or
interval-tree search, and lookup never allocates. Every in-range empty entry
reads as zero, whether its window has no leaf or its leaf has never held a
mapping in that slice. An open or a later attachment may reserve a leaf as
well as allocate its registration metadata; an already admitted pointer
follow does not allocate or grow the registry.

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

Read-only opens map every segment read-only. A writable open may map unsealed
segments read-write, but only the caller holding the unit writer authority may
change transaction-owned bytes; published bytes remain immutable. Shared calls
`refresh_seals(published_mark)` with the ready published snapshot's allocation
mark whenever it acquires that authority, before any write (MAP-86). A segment first observed sealed is mapped read-only. An existing
writable mapping is downgraded in place when logical sealing is established;
its address is preserved and writes through it then fault (MAP-25/86). Segments
strictly below the supplied mark's segment are logically sealed even if the
background seal record has not been written. This frontier never substitutes
for the original sealing generation or durable-seal verification.

The supported files operation only changes a mapping from read-write to
read-only. This design does not require a read-only mapping to become writable
again, nor revoke and later restore every unsealed mapping at each transaction.
Abandoned allocation space stays unsealed and reusable (MAP-28); no downgrade
may prevent the next valid transaction from using that space. A mapping-protection
failure is reported with its files cause and disables the affected write path;
it never undoes a published generation or proves a journal commit rolled back.
Shared applies its session-failure policy and preserves retained readable state.

MAP-21 keeps the data mapping read-only while the background worker completes
the kind-owned seal through the existing file handle. Its order is mapped body
durability, bounded seal write, then file sync. No protected-range mapping or
read-only-to-writable upgrade is needed. Read seal metadata through `File.read`,
including refresh and catalogue observations; do not rely on mapped header
bytes reflecting positional writes. Mixed mapping/file durability and reader
coherence still require real platform tests.

After successful seal sync, the worker invokes files' filesystem read-only
operation on that same physical file (MAP-90). The proposed method spelling
is `File.make_read_only()`, distinct from `Mapping.make_read_only()`. The former
changes filesystem metadata; the latter protects memory access. Permissions
are only an extra guard: they establish neither checksum validity nor durable
completion, and never authorize a verification bypass or cache. Existing open
writable descriptors or mappings may remain writable, so logical sealing and
MAP-86 refresh remain mandatory. No journal closure policy follows from this
segment-file operation.

One never-sealed root/control mapping per independently written unit contains
the generations-owned aligned publication word, layout identity, boot identity,
replacement state and availability. Catalog owns its common file identity and
parent-handle list; mapped owns the root-kind layout. Only the writer/recovery
owner changes boot, availability and publication metadata. Persistent numeric
fields remain big-endian; MAP-32 permits no host-byte-order marker. Generations
owns atomic representation/alignment requirements, and mapped supplies aligned
shared storage and platform verification.

The proposed `Availability { ready, rebuilding }` is separate from
`Standing { current, replaced }` and from boot trust. `availability()` performs
an acquire read; `mark_rebuilding()` is a release transition performed under
the caller's unit writer authority before replay starts. The existing old
control, if usable, becomes unavailable before replacement preparation; every
candidate root is created with `SpaceOptions.initial_availability` set to
`rebuilding` and remains unavailable while replay advances its private
publication. A missing or damaged control retains its existing unavailable
trust/refusal result and does not require a separate marker file.

Shared checks availability, replacement and the same root incarnation before
and after capturing current publication, and before allowing a new transaction
after acquiring its writer lock. A current operation that observes rebuilding receives the named
`rebuilding` refusal. Read-only callers perform these checks without writing
or taking locks. A result captured entirely before the transition belongs to
that earlier complete publication; it never observes a partially rebuilt
candidate. Recovery owns all intermediate publications and does not return
usable current handles for them.

The proposed `publish_ready()` activates only the completed
replacement. Shared has already established the final handle-local change,
validated the complete selected file set, recorded the current boot and
prepared every fallible operation. The owner validates the final generation
publication; mapped does not interpret its descriptor or model change number.
Mapped makes readiness visible with a nonthrowing release store. The old root
never becomes ready again; readiness belongs to the completed replacement
incarnation. That acquire/release edge exposes the complete
candidate state; a boot record alone does not grant readiness. An interrupted
rebuild remains unavailable and is assessed by the next recovery owner.

`mark_replaced` permanently supersedes the old control before replacement
activation. Activation never clears that mark or rebinds an old open.
Ordinary old views report replacement when used as current state. Existing
stale snapshots under CORE-143/SHR-100 instead retain their captured base and
pending view with its backing ownership; their read resolver does not consult
or adopt the current publication. They remain readable through recovery and
allocation reuse, and never regain writing capabilities. Mapped does not
repoint their address registrations or discard their retained backing.
Read-only sessions cannot record boot/readiness, repair headers, seal a
segment or rebuild missing data.

The proposed root-kind activation record carries logical unit identity,
monotone incarnation, predecessor root FileId, named prepared/active/replaced
state, candidate publication locator and an opaque journal-coverage mark.
Shared supplies and interprets the coverage mark; mapped frames and checksums
it without parsing journal records. Two sequence-numbered checksummed slots
allow an opener to reject torn activation metadata. Their codec and bounds
are owned here; slot updates use files' positional-write/durability protocol.
Open/recovery reads these slots through files rather than racing a non-atomic
mapped C++ struct. The hot publication word retains its generations-owned
atomic access contract; replaced and readiness words use their specified acquire/release
access and alignment. Activation metadata and its checksums never authorize
reading an intermediate replay generation.

Under the maintenance ownership below, shared first makes the affected state
unavailable, prepares an unavailable new root, replays and validates the final
state, marks the old root replaced, and activates the complete replacement
last. An opener finding old-rebuilding or new-prepared metadata receives the
appropriate rebuilding/not-trusted result; old-replaced state remains replaced.
It never chooses the newest pathname. Every open inventories directory headers
and shared validates working-set/incarnation relationships before use.
Activation records are kind-owned physical replacement metadata, distinct from
the common header's direct-parent handle list. They do not list all database
members or add handle ancestry edges.

## Sealing protocol

The publication-time sealing lifecycle has distinct states:

| State | Allowed changes / trust |
| --- | --- |
| prepared | Whole file exists, not yet claimed for a published allocation frontier. |
| allocating | One frontier accepts new allocations; only current transaction-owned bytes may change. |
| allocation_closed | Rollover moved allocation elsewhere, but the same open transaction may still edit its own bytes here. |
| frozen | Publication sealed the complete segment; its body is immutable and eligible for asynchronous durability work. |
| sealing | Body sync and kind-owned seal protocol is in progress; no durable trust yet. |
| durable_sealed | Valid durable kind seal; mappings remain read-only permanently. Filesystem protection may still be pending or have failed. |
| filesystem_guard_applied | The post-seal metadata operation succeeded. This reports protection only, not independent checksum or durability evidence. |
| untrusted / replaced | No new object view is returned; shared receives a reason and owns recovery. |

GEN-90 through GEN-96 allow the open transaction to mutate its own bytes
across rollover and rewind within its uncommitted allocation space. Publication
seals complete segments below its allocation frontier; rollover alone does not.
Aborted transactions discard prospective seal work and restore the last
published mark. Segment files already created remain available and writable.
Later transactions may continue in the earlier segment across several commits;
when contiguous space there no longer fits the next allocation, they reuse the
retained next segment rather than creating it again (GEN-30/34/95). The creating
transaction's abort is no reason to remove or recreate a segment file. Every
retained first-build file has the unit's configured capacity. No durable seal
job is launched for an unpublished transaction that may still be abandoned.
Published sealed body bytes never become writable
again. SHR-47 measures restart work from the newest durable seal; it does not
promise that only one segment remains unsealed.

For one eligible frozen segment, the worker performs:

1. The shared scheduler supplies exclusive seal-job ownership without the
   unit writer lock. Mapped takes no lock (MAP-6). Check current identity,
   immutable capacity, allocator-supplied frozen used end and existing seal;
   a completed seal is verified/skipped,
   never rewritten as routine maintenance.
2. Compute CRC-32C over the frozen body and make that body range durable
   through `Mapping.make_durable`. On failure, do not write the seal; report
   the I/O error and retain the logical body freeze.
3. Encode the kind seal with its original sealing generation, extent, body
   CRC-32C and separate record CRC-32C. Write only that header range through
   `File.write_at`; the common and immutable kind-header fields stay unchanged.
4. Call `File.sync`. Only its success establishes reported durable completion.
   The data mapping remains read-only throughout.
5. Call the files filesystem-read-only operation on the same opened physical
   file. Report this protection result separately from seal durability. A
   failure leaves the valid durable seal intact and does not roll back any
   transaction. A later authorized guard retry need not rewrite that seal.

The MAP-21 seal protocol changes only the kind-owned seal. The immutable
common header and its direct-parent handle list remain unchanged.

MAP-91 is deferred. First-build sealing has no tail-trim state, pending trim
job, mapping-quiescence protocol or guard-adjustment operation for truncation.
Every sealed segment keeps its configured length. Oversized allocations,
variable-size retained reuse and sealed EOF trimming are future features in
[Deferred storage features](../../dev-docs/DEFERRED_STORAGE_FEATURES.md);
their integration questions do not block this implementation.

Shared owns acquisition and release of the seal-job lock, using the same
files primitive as its other locks and a catalog-defined unit/purpose name.
Mapped accepts the resulting operation authority; it never takes that lock
or the writer lock itself (MAP-6). It is independent of the writer lock, so a
slow sync does not prevent a new transaction in the next segment. The lock
is released by process death and makes retry ownership explicit. It is the
same per-unit **seal-job lease** that rebuild or replacement must acquire to
exclude sealing. Catalog names the maintenance lock separately. Holding
maintenance alone does not exclude a worker.

The shared scheduler's acquisition hierarchy is explicit:

1. A maintenance operation acquires every affected unit's writer lock in
   sorted logical unit-identity order.
2. It then attempts the required maintenance and seal-job locks. When a
   lock is needed for several units, it uses the same unit order. Every
   attempt is nonwaiting. On any busy result it releases every acquired
   lease and writer lock before changing a file or control state.
3. Only with the complete set held may it revalidate identities and change
   headers, perform copy/rebuild replacement or activate a new incarnation.
4. Release maintenance leases before writer locks. The scheduler acquires
   only a seal-job lease for a seal worker and never a writer lock. Ordinary
   commits take only writer ownership and do not take the seal-job lease.

Consequently a paused sealer cannot write a header concurrently with replacing
that file, and an ordinary writer can continue in prepared mutable segments
while the sealer syncs frozen ones. This protocol does not add a second OS
lock primitive or permit a retry loop to wait while retaining a partial set.

Within a Mapped context, each segment's seal mutex protects its pending request,
durable seal, committed certificate origins and job phase. When an operation
also needs the context's cold mutex, it takes the cold mutex first. A worker
claims the job and copies its inputs while holding both, then releases both
before opening, flushing or protecting the file. It records the result under
the segment mutex alone. Fast address lookups continue to use published
atomics. An explicit request records a new pending seal only after mapping
protection succeeds, so a protection exception can be retried. A repeated
request for the same extent returns the recorded generation.

The worker prevalidates identity again after receiving ownership. It never seals
a stale file incarnation discovered before a rebuild. A partial seal write or
failed final sync leaves completion uncertain; a later successful sync on the
same failed file object does not prove recovery. Do not truncate a segment to
reset that object. Reopen and validate under recovery ownership before retry.
A valid readable seal alone is not proof that a failed sync succeeded.

A crash may preserve any unsynced subset. Invalid seal CRC means unsealed;
a valid seal with a mismatching body is damage. Once a durable seal is valid,
failure of the later permission change preserves that result. Report protection
failure with its cause; do not call it an uncommitted transaction, invalidate
the seal merely because the file remains writable, or skip checks because
filesystem metadata says read-only. User changes and copies can independently
alter that metadata.

Recovery/replacement stays under the existing shared owner and maintenance
protocol. Stage and validate replacement files without making sealed body
mappings writable or overwriting old bodies. Files owns any platform metadata
adjustment needed to carry out an already authorized removal of a read-only
file. Such cleanup does not authorize new data writes or removing unrelated
files. Existing retained snapshots keep their backing and read-only semantics.

No seal is appended after the body, and no publication word enters a segment.
New mappings of logically sealed segments are read-only, and existing writable
mappings are refreshed before the next write. The published frontier supplies
logical closure before an asynchronous seal record exists; file reads supply
validated seal metadata later. Filesystem permissions supply neither fact.

MAP-26 permits several logically sealed segments awaiting durable seals while
commits continue. SHR-47 bounds restart work by journal history since the newest
valid durable seal. The seal's generation number identifies the transaction
from which rebuilding the following unsealed space resumes; shared owns replay
and generations owns deterministic allocation and the boundary semantics of
GEN-96. No one-segment recovery bound, commit backpressure requirement or
transaction-size limit is inferred from asynchronous sealing.

## Trust, cold validation and failures

`trust()` is structured evidence, not one boolean sufficient for all segments.
The open records current boot, root/control compatibility, replacement status
and per-segment verification state. Same-boot unsealed data may be accepted
only under the shared recovery policy and known current publication. Boot
identity does not detect all same-boot I/O loss or corruption.

After a boot change, root and unsealed segments are not trusted. For a closed
segment, first body use validates its headers, extent and seal, then computes its
body's CRC-32C and compares it with the seal's value. Cache a successful check
only in this open for the
same file identity and boot. Filesystem read-only status is not a cache key,
validation result or reason to omit the body check. Background checksum
verification remains deferred.
Cold checksum work is proportional to the segment extent; it is not part of
the mandatory header inventory or the admitted-target hot resolver. Eager
physical mapping at handle open does not complete this check. `view(number)`
finishes it before publishing the body view and usable address registration;
a successful admission supplies the cached validation for later fast follows.
Damage is reported to
shared for segment reconstruction, never ignored because another generation is readable.

Required MAP-70 refusal names are missing, already-existing, not-a-segment,
wrong-kind, unsupported-format, damaged, foreign-database, wrong-segment-number,
wrong-length, replaced and rebuilding. A missing/invalid boot is the MAP-41
`not_trusted` result; the space still opens so shared can recover it. Add wrong
unit/tier, invalid extent, unavailable preparation capacity and stale file
incarnation as explicit proposed reasons where the existing set is insufficient.
Invalid size and a taken segment number use generations' `SegmentRefused`
with its existing reasons (MAP-81), not a new mapped error class.
OS failures retain the files operation/reason; base damage is not used for
ordinary missing capacity. An attachment I/O error propagates through direct
pointer access and storage wrappers, rather than being recast as a missing
segment, invalid pointer or unchecked termination. Read I/O failure alone
does not trigger the stale-session rule for commit I/O failure. A caller can
retry attachment after the cause is resolved, subject to fresh identity and
replacement checks. Success paths for admitted/validated targets do not
allocate diagnostic strings. Here the fast path means admission is complete,
not merely that a physical mapping exists.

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
| MAP-1, MAP-3, MAP-6 | Scope and traits | Include/target/source audit finds no model knowledge, direct OS call or lock acquisition. Shared supplies held writer/seal-job authority. |
| MAP-2 | Space contracts | Run all exported generations tests on mapped worlds, including checked/unchecked stores, failure hooks, rollover, abort/reuse and old snapshots. |
| MAP-4 | Files adapters | Build/run native mapped suites on macOS, Linux and Windows; host results do not stand in for other targets. |
| MAP-5, MAP-63 | Thread safety and lifetime | Race attachment/creation without exposing half-initialized registrations. Quiesce raw memory users before unmap/close; close and inherited-child teardown write no shared bytes. Runtime coordinate pointers survive remapping. |
| MAP-7 | Kind-header readers | Supply segment/root observations through a catalogue instance without a reverse dependency. A bad seal reports unsealed; a closed segment reports its recorded CRC-32C; roots report written. Reader calls change no bytes and do not claim body verification. |
| MAP-8, MAP-10, MAP-11 | Header ownership/layout | Catalog+kind codec golden vectors, field round trips, unknown versions, malformed bounds and seal validation. Root/segment files agree on the direct-parent list; root UUID may equal database UUID; first-build multi-parent input is refused, and catalogue catches foreign/cyclic/conflicting ancestry. |
| MAP-12, MAP-13 | Whole creation | Track capacity/base/number/tier through creation, abort/reuse, commits, sealing and reopen; physical length never changes. Reject every wrong length before a view, even with a valid seal. |
| MAP-14, MAP-50, MAP-51 | Open/tier identity | Two opens, several independent tiers and repeated local segment numbers resolve through the correct owning space; cross-tier ordinary pointers refuse. |
| MAP-15 | Initial mapping and later attachment | Open maps all existing segments of the selected working set and no unrelated handle. Fail midway and release only newly owned resources. First-use validation admits a private mapped target before any body exposure; checksum failure remains named damage in both pointer policies. Grow from another process; direct stored/runtime access attaches the later target, preserves the captured snapshot, propagates injected I/O failure without staling and succeeds on retry. No partial view/registration escapes; admitted warm follows allocate nothing and perform no OS work. |
| MAP-16 | Staged creation | Fail every write/sync/rename phase and race creators; no partial final file and exactly one successful name owner. |
| MAP-17, MAP-18, MAP-19, MAP-89 | Address registry | Shift/load lookup counts independent of mapped segment count, 4 MiB slices below 2^48, leaves reserved only for windows that hold registrations and kept after removal, a failed leaf reservation that publishes no entry, full-range registration across leaves and teardown, lookups racing leaf creation, two-open aliases, bounds and zero entries. Reject an out-of-range mapping without retaining it. |
| MAP-20, MAP-80 | Capacity admission | Count no file creation inside admitted apply/publish. Reject an object too large for configured usable capacity before file/number/mark changes. Exhaust preparation and inject failure before apply; a transaction with many fitting objects is not silently capped. The precreation proof below remains required. |
| MAP-81, MAP-82, MAP-88 | Size and length | Compile-check configured capacity size-unit compatibility. Require full physical length before mapping, including validly sealed files; refuse shortened or longer files as wrong-length damage. Exact seal contents bound integrity work without an unused-tail scan or truncate. |
| MAP-83, MAP-84 | Creation failures and leftovers | Fail before/after final naming. Successful cleanup leaves no created names or changed open; retry works. Failed cleanup preserves both causes and observed path/identity/state/uncertainty, including a valid final file with uncertain name durability. Retry inspects/revalidates and never overwrites blindly or calls this a journal commit outcome. No automatic deletion of planted leftovers or lookalikes; only shared-authorized unit cleanup runs. |
| MAP-85 | Mapping observations | `state(number)` reports physically mapped/not-mapped without attaching or reading a body; it does not certify admission or integrity. |
| MAP-21, MAP-22, MAP-23, MAP-24 | Seal state machine | Crash at every mapped-body flush, bounded file-handle seal write and file sync; enumerate partial retained bytes. A torn seal reports unsealed, a body checksum mismatch refuses trust, common-header bytes remain unchanged, and no end-of-body marker exists. Native tests cover File.read with previously mapped headers. |
| MAP-25, MAP-60, MAP-86 | Writer protections | Helper writes through reader and sealed mappings fault. On writer-lock acquisition, refresh and downgrade mappings another process sealed, preserving addresses; first mapping of a sealed file is read-only. Pause before any valid seal record exists: the owner-supplied published frontier still triggers downgrade. Filesystem permissions never replace refresh. |
| MAP-90 | Filesystem guard | Assert permission changes only after successful seal sync. Inject guard-only failure and retain the valid seal; retry protection without a body rewrite. Test changed/copied permissions, existing writable descriptors/maps and authorized read-only-file replacement; no permission state bypasses checksum checks. |
| MAP-91 | Deferred EOF trim | Scope review confirms no first-build trim scheduler, reader-exclusion protocol, alternate EOF acceptance or trim-specific guard handling. Future details are kept in the deferred-features document. |
| MAP-26 | Independent seal worker | Delay/fail sealer while later prepared segments commit; seal-job lock never holds writer lock. Explicitly assert backlog reporting rather than a false one-segment bound. |
| MAP-27, MAP-28, MAP-29 | Publication sealing and replay boundary | Rollover/rewind/abandon seal nothing and retain existing fixed-capacity files. After abort, commit several allocations in the earlier segment before advancing into the retained next file; assert its identity and creation count are unchanged and reused ranges are zeroed. Publication seals complete lower segments; every seal returns its given generation and that value survives reopen. |
| MAP-30, MAP-31, MAP-32, MAP-37 | Control mapping and readiness | Publication stays outside sealed files; canonical boot/readiness fields survive reopen. Pause every replay stage and prove current reads/opens/begin refuse until final ready publication. No host-order marker is stored. |
| MAP-33, MAP-34, MAP-35, MAP-36 | Root creation | One complete first-generation root wins competing creators; before naming it already has a publication and no boot. Missing/wrong-kind/unsupported/damaged roots retain named diagnostics. |
| MAP-87 | Kind-header protection | Corrupt number/tier/size with common checksum intact and refuse. Corrupt boot checksum and report not trusted. Publication/replaced/readiness values use aligned single-word accesses. |
| MAP-40, MAP-41, MAP-42 | Trust | Boot-source change invalidates root/unsealed trust; unchanged valid seals survive; corrupt each body/seal field, check first-use verification and cached identity scope. |
| MAP-43, MAP-62 | Replacement | Mark rebuilding before replay, keep candidates unavailable, mark old root replaced and activate only a complete incarnation. Current readers refuse appropriately; retained stale snapshots keep captured reads without retargeting. Interrupt every transition with shared's harness. |
| MAP-44, MAP-45 | Boot and replacement | Record the boot before visibility, never clear a replaced mark, and classify later missing/foreign old-set members as replaced. Retained stale backing uses its separate captured-read contract. |
| MAP-46 | Derived state | Delete all mapped files and reconstruct them using no private information absent from journal/assembly inputs. |
| MAP-52, MAP-53 | Independent units | Equal segment numbers in two units resolve separately; writers publish independently and replacement affects only the selected set. One-unit-per-space is the selected provider form. |
| MAP-61 | Read-only access | All trust, rebuilding and replacement checks perform zero shared writes and take no locks, including after restart. |
| MAP-70, MAP-71 | Named refusals | One fixture for each required reason; assert structured codes rather than error-text matching. Permission/address-space/mapping failures retain files' I/O error and cause, and later retry can succeed. |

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
The ancestry fixture creates root and child units, precreates later segments
and introduces permitted cross-segment references in both directions. Every
file of a unit keeps its agreed parent-handle list; object references add no
catalogue edge or header rewrite. Separately remove a segment required by the
published generation and confirm shared/mapped detect and recover it. This
proves file completeness is not incorrectly inferred from ancestry alone.
Retained-read tests include properties whose target segments were not mapped
before failure: old-root replacement must not reduce retention to cached
values or already mapped pages.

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
Successful warm resolution of an admitted/validated target performs bounded
validation and indexed loads, with no allocation or diagnostic formatting.
Cold attachment and
applicable first-use checksum verification finish before the target is exposed
to the pointer operation, even if its physical mapping already exists.
Required cold resource work and ordinary I/O errors are allowed on that path;
checksum mismatch remains named damage. Initial handle open maps its existing
selected working set;
later growth still needs demand attachment. Creating whole files before writer
admission remains a separate policy because file allocation may wait on
filesystem or device work; moving that work outside commit keeps its cost explicit.
These are algorithm and scheduling choices, not measured latency promises.
The [shared design rationale](../../dev-docs/DESIGN_RATIONALE.md) describes
their relationship to deterministic allocation and recovery.

Durable integration must demonstrate the settled publication-time sealing,
abort/reuse, retained-read and readiness protocols under failure. Catalogue
inventory supplies file/coordinate membership and direct-parent handle
relationships; kind owners still validate working-set selection and actual
body contents. Files must demonstrate platform durability and boot-identity
contracts, including Windows namespace behavior. These are implementation
proof obligations, not permission to change provider requirements or
infrastructure.

The following proof obligations remain visible; they are not new requirements
or authorization to change dependencies:

| Observation and evidence | Practical impact and closing check |
| --- | --- |
| MAP-15 and GEN-22/23/29 distinguish initial physical mapping, required first-use validation, later attachment and admitted-target pointer access. | Build the mapped/generations fixture in checked and unchecked modes: map the initial selected set without a blanket body scan, validate before body exposure, attach later growth through direct stored/runtime pointers, and distinguish checksum damage from ordinary I/O failure. Retry I/O failure without a partial registry entry or stale session. Measure allocation-free/no-OS admitted warm follows. This verifies the accepted contract; no caller prewarming policy remains to decide. |
| MAP-21/25/26/90 settle mapped body sync, file-handle seal write, file sync and then filesystem protection. | Native macOS/Linux/Windows tests must prove mixed-I/O ordering, File.read metadata observation, unchanged protected body bytes and distinct guard-only failure. The files permission capability is authorized; no permission-based trust or checksum cache is authorized. |
| MAP-20 precreates configured-size segments without commit waits; any finite reserve can be exhausted, and GEN-32/37 preserve deterministic placement and refuse individually oversized allocations. | Demonstrate an admission/preparation schedule for supported transactions with any number of fitting objects, including failures and multi-segment records, without an arbitrary transaction-size cap. Dynamic larger segments are deferred. |
| MAP-13/20/28 use GEN-30/34/95's retained fixed-capacity files. MAP-53 and address-table composition refer to GEN integration decisions 3 and 4. | Retain files on ordinary abort and reuse them at rollover. The proposed one-unit-per-space layout does not replace the common pointer-table contract. Variable-size reuse and EOF trim are deferred, not first-build proof gates. |

## Implementation sequence and completion

1. Compile a minimal mapped-world adapter against generations' space concepts
   and files' reservation/protection/mutable-write capabilities. Agree layout,
   inventory/coordinate lookup, parent-list, readiness, writer-phase and
   test-binding contracts with their owners.
2. Implement kind-header/control codecs and protocol-only tests on byte images,
   including content/seal CRC-32C checks, owner-reader observations and every
   refusal reason.
3. Implement whole staged files, aligned mappings and the process registry;
   validate two opens and generations' full mapped conformance suite.
4. Implement initial handle mapping, writer preparation/admission and direct
   demand attachment with I/O propagation and retry. Measure allocation and
   OS-call counters separately on cold and admitted/validated resolver paths.
5. Implement the accepted asynchronous sealing sequence and post-sync
   filesystem guard. Exercise slow/failing sealers, guard-only failure and
   crashes before adding recovery integration. Preserve full-length sealed
   files; no EOF-trim work is scheduled in this build.
6. Implement trust/readiness/replacement signaling and run real process and
   platform tests.
   Shared then demonstrates journal-driven restart and segment reconstruction.

Completion means all MAP acceptance checks pass on the target matrix, provider
contracts compile, real protections and cross-process visibility are verified,
and the settled ancestry, inventory and rebuild-readiness contracts pass their
integration checks. An independently testable header or mapping implementation is useful progress; it is not evidence that
the durable recovery obligations have been met.
