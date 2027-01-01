# Root format and Shared activation

Root kind major version 4 governs the runtime-sized tree nodes throughout a
handle's working copy. Numbered segment envelopes remain version 2.0. On a
fresh rebuild, Shared supplies the layout for the new root. Journal version
1.0 records the logical changes independently of the working-copy layout.

The Catalog prefix stores the following big-endian kind versions at byte 16.
Catalog's own common-header encoding has a separate version at byte 28.

| File | Kind version bytes | Compatibility |
| --- | --- | --- |
| Working-copy root | `00 04 00 00` | Root major 4 governs the tree payload layout in the whole working set. Earlier root majors cannot be opened as working copies. |
| Numbered segment | `00 02 00 00` | Envelope major 2 belongs to the matching root and working-set identity. The envelope version alone does not establish tree payload compatibility. |
| Journal | `00 01 00 00` | Journal major 1 carries logical changes that can be replayed into a new working set. |

## Layout and inspection

The root file remains 64 KiB. Catalog's immutable common header remains at the
start of the file. The complete root header ends at absolute byte 8192; the
first generations allocation prefix starts there and its descriptor starts at
8256. Data-segment allocation prefixes still start at 4096.

| Absolute offset | Size | Contents |
| --- | --- | --- |
| 0 | Catalog-defined | Immutable common identity/version/ancestry bytes and checksum. |
| After common header | 256 | `gylroot4` signature, capacity, tier, common-header size and prefix CRC. Live epoch, replaced and ready words start at kind-relative 32, 40 and 48. The boot record starts at 64 and tree layout at 144. |
| 512 | 256 | Transaction head A, within the first 4 KiB block. |
| 1024 | 768 | Lineage record A. |
| 2048 | 768 | Lineage record B. |
| 4096 | 256 | Transaction head B, within the second 4 KiB block. |
| 8192 | Generations-defined | First allocation prefix and published generation descriptor. |

The immutable tree layout stores the B+ node capacity and radix width as
big-endian 64-bit words at kind-relative offsets 144 and 152. A CRC-32C at
160 covers those 16 bytes. Bytes 164 through 167 are reserved and zero.
Both sizes are at least two, subject to representable slot counts and the
space available for a radix node within a segment. The root inspector
returns the sizes in `RootSnapshot`, and `unit_spec(naming)` carries them
to the native storage adapter for all numbered segments in the working copy.

The root common header is bounded to 256 bytes in this version. First-build
handles have zero or one direct parent, fitting this bound. Enlarging ancestry
or extensions beyond it requires another layout version; creation refuses it
before naming a file. Catalog's common bytes are never rewritten after naming.

`inspect_root<Mapping = files::Mapping>(file, known_file)` revalidates the
opened physical identity, common bytes, root format and fixed physical length.
It returns a typed `RootSnapshot`: identity, common header, lineage, committed
head, availability, standing, boot, tier and capacity. `unit_spec(naming)`
reconstructs the actual allocator configuration after validating the supplied
database/unit/parent selection. Shared need not guess defaults or parse private
root bytes. Live heads and flags are captured through a read-only Files mapping;
file reads supply immutable bytes and file-written lineage/boot records.
The implementation does not assume coherence between file-handle writes and
an existing mapped metadata view.

## Transaction heads

Each head contains a nonzero monotone sequence, kind signature, generation,
opaque eight-byte `generations::PublicationAddress`, optional `ReplayAnchor`,
owning root FileId, reserved bytes and CRC-32C over its first 248 bytes.
The final four bytes are reserved. The anchor contains the opaque 64-byte
encoded prior journal position, own transaction UUID and optional previous UUID.
Mapped has no dependency on Journal or Engine and does not interpret that position.

Writers alternate slots by sequence parity. Atomic payload-word reads/writes,
guard invalidation, release/acquire fences and the final release of the sequence
allow readers to capture a complete record. A missing/bad-CRC slot is ignored;
the highest valid sequence wins. Equal sequences with different contents,
CRC-valid impossible contents, or two invalid stable slots are refused.
A separate epoch word permits live retry if two slots were sampled across
multiple publications; it is not persisted selection authority.

Shared calls `stage_replay_anchor(optional<ReplayAnchor>)` before publication.
Generations constructs its return snapshot and invokes `prepare_head` before
the durability hook. Preparation encodes the next head into process-private
storage only. Neither another mapping nor a new open can select it. After the
journal hook succeeds, `publication.store(...) noexcept` installs the alternate
head and releases its sequence. Provider dispatch and the prepared return view
perform no fallible admission, allocation or Files I/O afterward.
Hook failure leaves the previous head visible and permits retry of the same
frozen candidate. A staged anchor cannot change under a frozen candidate.

## Replacement lineage and activation

Each alternating lineage record contains a monotone revision and incarnation,
phase, optional full predecessor identity, optional exact activation head,
optional successor evidence, owning FileId and independent CRC-32C. Full identity
is database/unit/working-set/FileId. Successor evidence also contains the exact
successor incarnation and activation head, including its replay anchor.

Phase `prepared` has no completed activation intent. Phase `active` records an
activation intent; **readiness is still required** before it can be current.
Phase `replaced` retains the root's own activation intent plus exact successor
evidence. Incarnation one has no predecessor. Later incarnations have one, and
a successor must name the same database/unit, distinct set/file and exactly
the next incarnation. A ready root cannot be prepared or replaced.

Under Shared's writer/recovery authority:

1. Make the selected journal inputs durable and mark the old root rebuilding.
2. Create a distinct candidate with rebuilding availability, next incarnation
   and the exact predecessor identity. Replay privately; validate model roots,
   final generation, journal anchor and complete file set; record the boot.
3. `token = candidate.prepare_activation(final_head)` validates the exact head,
   trusted boot and candidate snapshot, remaps retained candidate mappings if
   required, and freezes activation preparation. New writes/preparation/unmap
   and boot changes through that context are refused while the token exists.
4. `candidate.make_candidate_durable(token)` flushes root/unsealed candidate mappings, writes
   the current head and alternate activation-intent lineage through Files,
   then syncs the root. Readiness remains rebuilding. A failed barrier leaves
   the token not durable and cannot authorize activation. Existing sealed bodies
   qualify for skipping this flush only after independent CRC verification.
   Use admission for attached mappings. For a detached private segment under
   exclusive authority, preparation rechecks the binding, exact durable seal
   and used body with a temporary read-only mapping for each token. Their
   bodies were durable before their seals were written. This avoids flushing a
   reopened read-only Windows handle; unverified bodies do not qualify, and all
   root and unsealed-tail barriers remain required.
5. `old.mark_replaced_durable(token)` validates the candidate's exact lineage,
   clears old readiness, permanently marks it replaced, writes its full successor
   evidence and syncs. Only successful sync authorizes this token's predecessor.
   Competing successor evidence is refused; an exact retry is idempotent.
6. `candidate.activate(std::move(token)) noexcept` performs the final readiness
   release. It makes no allocation or Files call and makes no additional fsync
   claim. Results distinguish ready, consumed, replaced, not durable, changed
   and missing predecessor proof. It never clears a replaced mark.

A crash before final readiness leaves the candidate unavailable. A fully
durable candidate can be resumed only after Shared validates source/current-boot
policy and lineage, repeats durable candidate preparation, and calls
`confirm_predecessor(token, old_root_file_open_readwrite, known_old_root)`.
That operation syncs the observed old file before reinspection and exact
successor validation: visible same-boot bytes alone do not prove an interrupted
sync completed. A later active candidate does not require its retired
predecessor's physical file to exist forever.

Shared remains responsible for choosing among roots, rejecting branches and
conflicts, journal replay and unknown outcomes, authority and retained backing.
Do not select by UUID order or activation intent alone. Legacy `mark_replaced`
only supplies the permanent refusal marker; it is not successor proof.
`prepare_ready`/`publish_ready` wrap durable preparation for roots without an
unproven predecessor and cannot bypass the replacement protocol.

## Existing-current catch-up and damaged-member control

Catch-up of an already active incarnation uses a distinct readiness token:

```cpp
auto replay = space.begin_current_replay(observed_ready_current_root);
// Shared has admitted durable inputs and holds unit writer authority.
// Apply privately; ordinary current captures remain unavailable.
auto ready = space.prepare_current_ready(std::move(replay), final_head);
auto result = std::move(ready).publish(); // noexcept, final release only
```

`complete_current_replay(std::move(replay), final_head)` combines fallible
preparation and the final release. Preparation verifies the exact final head,
trusted boot, valid snapshot and unchanged activation lineage. It does not
rewrite the original activation intent or require a retired predecessor file.
Destroying an unfinished token leaves the unit unavailable. Final preparation
freezes further mutation through its context. Final release keeps its backing
pin until the token is destroyed, so it cannot close/unmap the last backing
after visibility. Token destruction writes or syncs no shared bytes; final
backing release still performs normal resource disposal.

Ordinary `latest()` checks remain gated. Writer entry may explicitly capture
through the provider's `writer_snapshot<Check>` hook while owning the replay
token. Shared can instead use a separate private `Access::rebuilding` context;
it never changes a public reader context's access mode to bypass readiness.
The caller still supplies exclusion and durable-source/model validation.

`open_control(folder, spec, observed_root, Access::rebuilding, boot, uuids)`
validates only the supplied Catalog-observed root and maps only its control.
It does not scan or open segment files. It supports `mark_rebuilding`, typed
snapshot inspection and `mark_replaced_durable` even when a segment is corrupt,
and can reopen an already-replaced control for an exact sync retry. It refuses
current snapshot capture, data-segment access, ordinary writer entry and
activation preparation. The original observation's identity/common bytes and
actual allocator metadata are revalidated; no private-flag bypass is needed.

Sealed-prefix adoption and exact single-segment repair remain required work;
[SEALED_RESTART_API_PROPOSAL.md](SEALED_RESTART_API_PROPOSAL.md) records the
coordinated next interfaces and clearly distinguishes them from root v2.

## Existing file names

Creation uses Catalog's canonical names. Opening and cold demand attachment use
Catalog-observed coordinate/name/physical/FileId bindings for the selected
database/unit/set, refreshing observations for later growth. Opened headers and
physical identity are checked again. Renaming an existing valid file does not
change its ownership. Different physical files claiming one coordinate are
refused; writable alias policy and broader inventory conflicts remain Shared's
Catalog-owned admission decision.
