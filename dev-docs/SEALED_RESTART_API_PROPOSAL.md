# Sealed-prefix restart and single-segment repair

Status: reviewed with Shared, 17 November 2026. **Not implemented by the
root-v2 checkpoint.** SHR-47/48 and MAP-29 remain required first-build work.
Whole-journal replay is a safe integration baseline, not their completion.
Shared requested this provider work after wiring the root-v2 interfaces.

## Why another certificate is needed

A seal's transaction number and used end do not reconstruct roots or the
allocator's starting state. Transaction N may seal several segments while its
own descriptor lives in the following unsealed segment. Restart must replay N,
starting from its pre-transaction snapshot; it cannot trust that unsealed
descriptor after a reboot. Repairing a damaged segment also needs the state
before the **first** transaction which allocated into it, not just the state
before it was sealed. Its existing body may be unreadable.

Every new restart-capable seal therefore stores two origins:

- **Opened origin:** exact snapshot before the first published transaction that
  allocated into this segment, and that transaction's opaque journal anchor.
- **Sealing origin:** exact snapshot before the transaction which sealed it,
  and that transaction's opaque journal anchor.

Both carry the source root identity/incarnation, configured tier/capacity and
logical allocation coordinates. Snapshot bytes are encoded and validated by
Generations. Mapped owns the certificate and opaque anchor envelope. Shared
validates the actual journal boundary, UUIDs, ancestor inputs and durable source.
No layer infers allocation boundaries from physical capacity or body scans.

## Generations public value and lifecycle seams

Proposed new header `gyldan/generations/checkpoint.h`:

```cpp
class Checkpoint {
public:
    static constexpr base::ByteCount encoded_size() noexcept;
    static Checkpoint decode(base::ByteView);
    std::array<std::uint8_t, 192> encode() const noexcept;
    PublicationAddress address() const noexcept;
    GenerationNumber generation() const noexcept;
    AllocationMark allocation_mark() const noexcept;
};

// Snapshot owns the private descriptor/pointer encoding.
Checkpoint Snapshot<Space, Check>::checkpoint() const noexcept;
Snapshot Snapshot<Space, Check>::from_checkpoint(const Space&, const Checkpoint&);
```

The 192-byte canonical envelope contains an eight-byte signature/version,
eight-byte opaque original descriptor address, the 168-byte canonical descriptor,
CRC-32C over its first 184 bytes and four reserved bytes. Decode validates kind,
generation, allocation mark and reserved fields. Binding checks the supplied
space's coordinate domain; first use still performs required provider admission.
No raw pointer words or allocation-prefix parsing becomes Mapped's API.

`from_checkpoint` builds a cached snapshot from independently validated certificate
bytes, without reading the original descriptor. This is needed when the root
body was untrusted or the selected repair file is damaged. It is not a general
permission to trust arbitrary checkpoint input: Shared/Provider must first
validate the certificate, selected working set and journal relationship.

Add an optional provider notification before caller allocation begins:

```cpp
Space::begin_generation(context*, const Checkpoint& previous);
```

At prepublication preparation, provide **all** retained used extents, including
the final unsealed segment, and the prepared next descriptor. Current
`prepare_publication` still handles its existing frozen lower extents. The
checkpoint notification associates the staged replay anchor with the first
published allocation in each new segment. Tentative/aborted transactions cannot
win an opened-origin record. All origin storage/encoding is prepared before the
journal hook and attached to the provider by nonthrowing publication dispatch.

Recovery starts a writer from the validated cached checkpoint, under the normal
writer authority and rebuilding gate, while preserving its original allocation
mark, generation and root coordinates. An explicit `Writer::begin_from` /
Store adapter entry point is required; it must not secretly consult an untrusted
live root. Original descriptor coordinates and previous links remain unchanged.
Genesis uses Generations' deterministic initial snapshot, not root bytes from an
earlier boot. Exact names/signatures for that driver entry point are frozen with
Shared before implementation.

## Segment certificate format

Use a new segment kind major version, retaining absolute body start 4096 and
full configured EOF. Its fixed header fits before 4096 and carries:

1. Existing immutable identity-independent number/tier/capacity fields and CRC.
2. An opened origin: source root identity/incarnation, Generations checkpoint
   and optional opaque boundary anchor.
3. A sealing origin with the same typed fields.
4. Exact contents length, contents CRC and sealing transaction number.
5. A certificate signature/version and CRC covering both origins and seal.

The final certificate is written through Files only after the body is durable;
it is synced before being reported restart-capable or applying the filesystem
read-only guard. A torn certificate cannot claim restart authority. Version 1
seals remain readable integrity evidence; they do not provide a restart origin.
Shared must not claim SHR-47 by treating a missing checkpoint as a guessed one.

Generic non-journalled provider worlds may have an absent anchor. That fact is
explicit in inspection. Shared's production sealer requires a represented
committed boundary, apart from the well-defined genesis case; it refuses missing
origin admission before certifying a restart-capable seal. No Journal/Engine
dependency is introduced into Mapped or Generations.

## Retained-prefix adoption and frozen replay

Proposed Mapped public objects:

```cpp
struct SegmentCertificate; // seal plus opened/sealing origins, immutable owner
struct RestartPoint;       // newest selected valid seal, sealing origin, prefix
class FrozenReplay;        // move-only; owns source pins and private overlays
class RepairImage;         // move-only; owns complete, private replacement

std::optional<SegmentCertificate> inspect_certificate(File&, const catalog::KnownFile&);
RestartPoint select_restart(std::span<const SegmentCertificate> selected_set);
FrozenReplay SegmentFiles::adopt_prefix(const RestartPoint&, /* selected observations */);
```

Selection requires one selected database/unit/set, sound identities, consistent
capacity/tier and CRC-admitted retained bodies; a generation number alone is not
enough. Shared supplies the selected observations after Catalog conflict and
lineage validation, and validates/durably admits the opaque journal position.

For restart at sealing transaction N:

1. Preserve original sealed files and their physical/FileId/common bytes.
2. Restore the pre-N snapshot from its certificate and start allocation at its
   exact mark. The source descriptor can be in any retained sealed segment or
   the deterministic initial root; no unsealed root/descriptor is trusted.
3. For frozen segments touched by N, use private writable overlays copied from
   the retained immutable files. They have the same logical segment/offset
   coordinates, but their process addresses are independently registered.
   Ordinary C++ construction/initialization occurs only in those private
   overlays. It never occurs against the original read-only mapping.
4. Replay N through Engine normally. Reads of preexisting objects see the same
   values; its new objects and metadata are written into the private overlay or
   rebuilt tail. Record allocation requests and require exact logical placement.
5. Verify all frozen body bytes/used extents against the original retained seal.
   On mismatch, report named nondeterministic/damaged recovery and publish
   nothing. On success, under private-context quiescence remove overlay address
   registrations and rebind coordinates to the original read-only backing.
   Runtime coordinate references survive; raw C++ addresses cannot escape this
   private replay boundary. Persistent nodes retain their ordinary restrictions.
6. Continue replay after N into the rebuilt unsealed suffix; validate the final
   model/journal anchor before making the recovered unit current.

This replays journal work from N onward. CRC validation and directory inventory
have their separate required costs. It does not replay earlier transactions or
reconstruct prior sealed bytes merely to establish the starting state.

## Single damaged sealed segment

Use that segment's **opened origin**, verify its independent certificate and
journal boundary, then replay privately from that transaction until its sealing
transaction. Roots before its first allocation cannot depend on its not-yet-created
contents. An earlier retained segment touched by the first boundary transaction
uses the same verified overlay protocol. The target is reconstructed in a new
private full-capacity image; any later scratch tail stays private and is discarded.

Validate the complete used contents against the retained certificate's exact
length and checksum and preserve the original Catalog common header/FileId,
segment number, capacity, tier and sealing generation. Preserve all later
sealed files and their physical identities. Never repair in place or change
the journal to match working bytes. The old root stays unavailable throughout
authorized replacement; retained mappings keep their physical backing pins.

An atomic staged replacement seam is needed from Files/Catalog. Folder `create`
only installs absent names and is insufficient for crash-safe replacement of
an existing observed physical file. Proposed Files operation:

```cpp
folder.replace(name, expected_physical, prepare_candidate);
```

It completely prepares/syncs an owned staging file before installing it, checks
the expected target identity under caller authority, reports exact namespace
outcomes/cleanup failures, and applies the per-OS replacement and directory
durability protocol inside Files. Metadata needed to remove a guarded old file
belongs there. Mapped verifies Catalog identity/certificate in the candidate;
Files has no dependency on those formats. No rename gap, direct native call or
test-only bypass is hidden inside Mapped.

## Root recovery decision to settle with Shared

Retaining sealed files retains their working-set coordinates and immutable
common headers. Root-v2 currently forbids mapping another set's files under a
new candidate root. Adoption must not quietly relax that rule.

The agreed restart path reconstructs control/tail **within the selected retained
working set**, under an explicit recovery capability and rebuilding gate.
The capability binds the exact observed physical root, validated certificate
and represented durable journal boundary. It is not logical replacement by
another working set and draws no new segment coordinates. Preserve the logical
root FileId/set/incarnation, but construct the new control on **new physical
backing**. Mark the old physical control unavailable and replaced before the
atomic staged installation. Existing fixed pins retain the old physical bytes;
fresh opens see the newly installed control. A recovery-specific activation
operation is required; the ordinary replacement token cannot be reused by
pretending its predecessor proof exists. Logical replacement by another set
still uses the monotone incarnation/successor protocol.

The separate current catch-up gate is now implemented in root v2:
`begin_current_replay`, `prepare_current_ready` and its final nonthrowing
release retain the already-active lineage and require no retired predecessor.
This does not implement checkpoint-based physical control reconstruction.

Shared agreed the two-origin certificate, Generations-owned 192-byte checkpoint,
explicit checkpoint writer entry, private overlays, extent comparison and
same-working-set/new-physical-control recovery. Files/Catalog replacement
ownership is being coordinated. These are necessary interface decisions, not permission to drop or
defer SHR-47/48. Tests must cover every barrier/cut, a boundary transaction
crossing several segments, no original C++ construction/writes, allocation
identity, suffix-bounded journal reads, and repair leaving later physical files
unchanged across the full GCI matrix.
