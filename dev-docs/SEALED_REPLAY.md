# Sealed-prefix replay and physical repair

Status: 17 November 2026. Shared owns journal/model validation, dependency
planning, exclusion and replay. Mapped supplies the checkpoints, private file
images, frozen-boundary verification and exact physical installation below.

## Durable restart evidence

New data segments use common-header major version 2. Their 1,760-byte kind
header fits before the body at absolute offset 4,096: the original 80-byte
segment/seal prefix, a 512-byte proposed allocation origin, then a 1,168-byte
final certificate. Catalog can identify a version 1 envelope without restart
certificates. A version 4 working copy requires version 2 numbered segments.
`SegmentHeader::restart_capable` identifies format capability, not a valid seal.

`CheckpointOrigin` binds logical root/incarnation, publication generation and
the complete `generations::Checkpoint` immediately before that publication.
It also carries the previously represented native journal anchor and the
publication's replay anchor when present. Allocator, generation, model root
and publication-descriptor state come from this checkpoint; replay does not
reread an old live descriptor to reconstruct them.

Preparation records origins before the journal visibility hook. An abandoned
transaction can leave a proposal, even when its generation number is reused.
The next writer checks ownership/generation and replaces an abandoned proposal.
Successful publication retains exact origins for background sealing.

`SegmentCertificate` binds the original Catalog common header, segment number,
tier, full capacity, exact `SealRecord`, allocation-opening origin and
sealing-publication origin. Fixed-width big-endian codecs validate CRC-32C,
reserved bytes and semantic bounds. The final certificate is written with the
ordinary seal after body durability and before their file barrier. Filesystem
read-only protection follows that barrier.

`inspect_certificate(file, known_file)` checks physical identity, Catalog
metadata, format and certificate/seal agreement. It reads no body. A truncated
body may therefore retain valid repair evidence; exact EOF and body integrity
are enforced separately before retained body admission. `space.certificates()`
inventories selected-set metadata and checks root/incarnation ownership.

## Private replay

Include `<gyldan/mapped/frozen_replay.h>` and use the original space's `Traits`:

```cpp
auto restart = FrozenReplay<Traits>::restart(original, newest, certificates);
auto repair = FrozenReplay<Traits>::repair(original, damaged, certificates);
```

Supplied certificates must agree with persisted metadata. The provider also
admits actual certificates from the selected set, so omitting a member cannot
make its frozen body writable. Private images use Catalog temporary files and
Files physical pins; they have no final database names.

| Operation | Contract |
| --- | --- |
| `origin()` | Exact pre-publication checkpoint and native anchors. |
| `space()` | Current private replay space. |
| `writer_space()` | Fresh writable clone for one attempt; failed preparation does not mutate the original. |
| `checkpoint(space)` | Cached checkpoint admitted for that private space, including its initial state. |
| `verify_and_rebind()` | Require replay to have reached and verified the required boundary. |
| `damaged_members(original, certificates)` | Read-only body classification; no private image, original I/O causes preserved. |

Restart begins before the newest seal's publication. During boundary
preparation it compares exact used extents and regenerated frozen bytes with
the originals, then rebinds those coordinates to original read-only segments.
Later publications use private suffix images. No construction or descriptor
rewrite occurs in an original frozen body.

Repair begins before the target's allocation-opening publication and runs
through its sealing publication. Only that target is a writable reconstructed
overlay. Its original extent/checksum must match before `repair_target()`
atomically replaces that Catalog file. Common header, file UUID, coordinates
and full capacity survive; healthy members keep their physical IDs and bytes.
Invalid or missing proof refuses rather than inventing a checkpoint.

`install_suffix()` installs verified restart suffix images through Catalog,
checking captured physical identities for existing files. It neither installs
the final control image nor releases readiness. The caller keeps the affected
working set unavailable throughout replay and installation.

## Same-set physical control replacement

Full logical rebuild activation remains [ROOT_FORMAT_V2.md](ROOT_FORMAT_V2.md).
A certified restart instead preserves logical root, set UUID, incarnation and
lineage, while replacing the physical control file. Include
`<gyldan/mapped/physical_recovery.h>` for `PhysicalRecovery<Traits>`.

The caller holds database-open authority exclusively plus unit writer,
maintenance and seal-job authorities. It preflights/durably admits sources and
dependencies, then makes the old current view unavailable before private model
replay. Failure after that point leaves it unavailable.

1. `prepare(old, candidate, final_checkpoint, source_file_id, nonce)` freezes
   logical/physical identities, lineage and exact final head.
2. `token.make_candidate_durable()` persists the private candidate.
3. `token.retire_old_durable()` durably records recovery intent in the old
   control, then its unavailable/replaced gate.
4. Install the verified suffix. Inside Catalog's staged control replacement,
   `token.write_control_to(destination)` creates the complete image and
   `token.control_space(destination)` pins/validates that actual destination.
   Prepare the return Engine/provider graph before final naming.
5. Catalog installs against `token.expected_physical()`. The new ready control
   is the final visibility point; old retained views keep their physical pins.

`RootSnapshot::physical_recovery()` exposes the typed record. Two alternating
512-byte records at absolute offsets 6,144 and 6,656 bind revision, phase
(`retiring`/`ready`), nonce, source certificate UUID, full checkpoint and
owner-bound transaction head, protected by CRC and reserved-byte checks.
Highest valid revision wins; inconsistent equal revisions and occupied records
without a valid survivor refuse. A surviving `retiring` intent forces the old
view unavailable/replaced despite an older ready word. It is not a logical
predecessor. Retry may supersede an unexposed intent only for the same complete
checkpoint/native anchor under freshly checked physical/common/lineage/head
evidence and a newer revision.

## Qualification

See [VALIDATION.md](VALIDATION.md) for observed provider and platform checks.
Component tests do not alone qualify Shared's journal/dependency scheduling or
every hardware power-loss behavior.
