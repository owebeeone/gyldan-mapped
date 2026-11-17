# Shared integration checkpoint

17 November 2026. The mapped/generations adapter is implemented and tested.
Shared can proceed against these interfaces. See [API.md](API.md) for exact
types/layout and [VALIDATION.md](VALIDATION.md) for executed evidence.

The initial checkpoint below is extended by [ROOT_FORMAT_V2.md](ROOT_FORMAT_V2.md).
That document supersedes its single-word root and flag-only activation protocol.
It supplies typed observed-file inspection, opaque replay anchors, alternating
transaction heads, exact durable replacement lineage and a prepared return view
with no fallible postvisibility capture. Existing-file names come from Catalog
observations, including renamed files and later growth.

## Dependencies and build

Use the checkpointed workspace versions of mapped, generations, files, catalog,
base and store. Link `gyldan::mapped` and `gyldan::files_native`. Mapped's only
Files change is constexpr mapping-unit metadata; Catalog exposes the bounded
`probe_header` operation. No native OS code was added outside Files.

| Dependency | Checkpoint commit |
| --- | --- |
| gyldan-generations | `11c193e` |
| gyldan-files | `188ebe8` |
| gyldan-catalog | `224e186` |
| gyldan-journal | `356aced` (implementation `390f887`, followed by validation) |

```cpp
using Space = gyldan::mapped::SegmentFiles<>;
using Lock = gyldan::files::DiskFolders::folder::lock;
using Writer = gyldan::generations::Writer<Space, Lock>;
```

The caller acquires the Catalog-named Files unit writer lock and keeps it
alive through the writer/transaction lifetimes. `Writer(space, held_lock,
configured_capacity)` borrows it; mapped takes no unit writer lock itself.
Use a different Catalog seal-job lock for the independent seal worker.

## Normal application

1. Scan/validate the Catalog inventory, including ancestry and conflicts.
   Select the logical database, unit and active working set explicitly.
   `UnitSpec` carries that selection; it is not an activation decision maker.
   A root filename or a lexically greatest UUID is not selection evidence.
2. Open `Space::open(folder, spec, Access::writer)`. Check `trust()` before
   serving current data. Missing/damaged/untrusted state follows Shared's
   journal reconstruction policy. Files errors preserve their original cause.
3. Capture the published mark and prepare the entire logical allocation plan
   through `prepare_for(mark, span<AllocationRequest>)`, including conservative
   extra allocations if necessary. The provider adds the descriptor allocation.
   This happens before application. Prepared files do not advance the mark.
4. Begin through the borrowed-lock writer. Its provider hook refreshes logical
   seals/protection. Apply deterministic allocation/root changes. No file is
   created during admitted allocation/publication. If preparation is exhausted,
   abandon, prepare more, and retry from the same published mark; impose no
   arbitrary transaction-size cap.
5. Publish with the existing before-visible hook. Generations first freezes
   exact used extents and completes fallible native protection. In the hook,
   perform fallible boot/prepublication work before the final durable journal
   commit. After that acknowledgment, allow only the nonthrowing visibility
   store/dispatch. Journal APIs and unknown-outcome lookup remain Journal's
   contract; do not blindly commit the same attempt again after an unknown result.
6. Dispatch `space.seal_next()` on an independent executor under seal-job
   authority. It does not hold the unit writer lock and can lag later commits.
   Handle `protection_failed` separately: `durable_seal` remains valid and the
   exact guard error is retained. Retrying protection writes no file bytes.

If publication preparation/hook fails, retry the same frozen transaction or
resolve its journal outcome. If abandoning after protection preparation, open a
fresh writer context: the old context is quarantined for new writes, while
retained snapshots and previously published seal jobs remain usable. Ordinary
abandonment before protection reuses existing files and allocation positions.

## Rebuild and activation ordering

Shared owns the active-set selection protocol. The mapped controls supply the
necessary ready/rebuilding and permanent replaced markers; they do not choose
among roots automatically. Under the unit writer authority:

1. Mark the usable old root rebuilding before replay.
2. Create a distinct working set with `initial_availability = rebuilding`.
   `create_unit` is a low-level working-set creator; check existing unit roots
   before initial ready creation. Replacement candidates must never default
   to ready.
3. Keep reconstruction access (`Access::rebuilding`) private. Replay through its
   writer; intermediate publications are not current. Validate the completed
   file set, final generation and handle-local change, then record its boot.
4. Prepare the new root's exact final head with `prepare_activation`, make its
   intent and candidate bytes durable with `make_candidate_durable`, then call
   `old.mark_replaced_durable(candidate_token)` to persist exact successor proof.
   Finish with `candidate.activate(std::move(token)) noexcept`. See the version 2
   protocol for interrupted same-boot sync and resumption handling.
5. Serve through ordinary reader/writer opens of the selected ready set. Do not
   expose the private rebuilding handle as a current client session.

A selector using these flags must require exactly one sound, ready,
non-replaced root trusted in the current boot. Multiple eligible roots are a
conflict; none means unavailable/rebuilding or journal reconstruction. Never
break a tie by filename, UUID order or an intermediate generation. A crash
before final readiness leaves no usable replacement. After a system restart,
untrusted controls cannot establish selection. An explicit stronger activation
selector may be supplied by Shared, but it must preserve this ordering.

Retained snapshots keep their captured backing and ignore current readiness.
Do not delete their files, including targets not yet mapped by those readers.
Do not rebind an old open to the replacement. `mark_replaced` is never cleared.
Current snapshot capture checks readiness/replacement before and after capture.

## Error and resource boundaries

Cold `view`/pointer attachment may allocate and fail. Both checking policies
propagate original Files I/O failures and named checksum/identity refusals.
Retrying I/O does not stale a session. A physically mapped body has no usable
address registration until its required admission succeeds. Warm follows and
lookup allocate nothing; unchecked admitted following uses the base cache.

Creation failure can carry `files::CreationFailed` with primary/cleanup causes,
physical identity and observed namespace state. Cleanup failure may leave a
valid final file. Revalidate it on retry; never overwrite it blindly. Mapped
never automatically removes Catalog leftovers. Shared must authorize unit-local
leftover cleanup under the correct writer authority.

Unmap/close require caller quiescence and write no shared bytes. Retained
snapshots privately pin their context. There is no reader table or reclamation
protocol in this first implementation. Physical power-cut/device acceptance and
the assembled engine/Shared recovery protocol are separate from this checkpoint.
