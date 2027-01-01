# gyldan-mapped: requirements

Status: 16 November 2026. Requirements, with proposed interfaces. A signature
marked *proposed* is a starting point, not a decision.

## Purpose

gyldan-mapped is the segment space that several processes share. It keeps
each segment in a file, maps those files into every process that opens the
database, and gives gyldan-generations what it needs to run on them: where
each segment is, whether it is sealed, and the one word that says which
generation is current.

It holds no data structure and no generation logic. It is segment files, and
what they hold is a working copy that can always be made again from the
journals.

## Where it sits

- **Uses:** [gyldan-generations](../../gyldan-generations/dev-docs/REQUIREMENTS.md),
  whose segment space it supplies;
  [gyldan-catalog](../../gyldan-catalog/dev-docs/REQUIREMENTS.md);
  [gyldan-files](../../gyldan-files/dev-docs/REQUIREMENTS.md); and
  [gyldan-base](../../gyldan-base/dev-docs/REQUIREMENTS.md).
- **Used by:** [gyldan-shared](../../gyldan-shared/dev-docs/REQUIREMENTS.md).
  See [the repository map](../../dev-docs/repo-map.md).
- **Rules for the code:**
  [C++ coding standards](../../dev-docs/CPP_CODING_STANDARDS.md).

## Requirements

### General

- **MAP-1.** It names no idea of the model.
- **MAP-2.** It meets the `WritableSpace` and `DatabaseSpace` concepts of
  gyldan-generations, and says what it knows of a segment in the form that
  repository gives for it (GEN-100 there). Every test gyldan-generations
  runs on heap segments is run again here on segment files.
- **MAP-3.** It makes no operating-system call of its own. Files and mapping
  come from gyldan-files.
- **MAP-4.** It works on macOS, Linux and Windows.
- **MAP-5.** One open can be used by any number of threads at once. Looking
  up an address and following a pointer take no lock. Mapping a segment on
  first use, making a segment and unmapping one are safe beside them.
  Unmapping a segment, or closing the open, requires that no thread still
  uses its memory; nothing tracks readers.
- **MAP-6.** It takes no lock. The writer's lock of a unit is gyldan-files',
  and gyldan-shared takes it. Where a call here must be made by the holder
  of that lock, the requirement says so and the caller holds it for the
  call.
- **MAP-7.** It supplies the catalogue's kind-header readers for segment and
  root files (CAT-23). The segment reader reports closure and the recorded
  CRC-32C from a valid seal; an invalid seal means unsealed (MAP-24). Root
  files remain written. These observations do not replace body verification
  (MAP-41).
- **MAP-8.** Every root and segment file carries the catalogue's logical
  database UUID, its own file UUID, its owning handle/unit UUID and the list
  of that handle's direct parent UUIDs. The creator supplies the same
  ancestry for every file of the handle, including replacements. Root
  ancestry is empty, and the root's unit UUID may equal the database UUID.
  A first-build child has exactly one parent in the same logical database;
  multiple-parent handle inheritance is deferred, while the representation
  is already a list. Catalogue validation rejects self or indirect ancestry
  cycles and conflicting parent lists. These entries are handle identities,
  not dependencies between segment files or their object pointers. Their
  common-header bytes stay immutable after naming (CAT-64).

### Segment files

- **MAP-10.** A segment is one file. It starts with the common header of
  gyldan-catalog, with the kind `segment`, followed by the segment's own
  header.
- **MAP-11.** The segment's own header holds its number, its tier, its
  original capacity, a checksum of those three (MAP-87), and its seal.
- **MAP-12.** A segment's file is made whole at its original capacity, with
  its storage allocated (FILES-43 of gyldan-files). Its capacity never changes,
  the file is not moved, and its physical length stays fixed for its whole
  life, including after sealing. No segment EOF trim is in the first build.
  A full disk is therefore an error from making the
  file, and never a fault when the segment's memory is later written. Only
  on a file system that cannot allocate storage ahead can a later write fail
  for want of space, as FILES-43 says.
  Creation initializes required headers and relies on the files provider's
  zero-readable unwritten storage; it does not write zeros across the unused
  body. Creating or opening mappings, retaining a file after rollback and
  reusing it do not scan, clear, prefetch or prefault unused body pages.
  Allocations initialize their actual ranges under GEN-31/34. Required seal
  creation and first-use checksum verification still read their defined
  extents; they are explicit integrity work, not eager page population.
- **MAP-13.** A segment's number, tier and original capacity are fixed for
  its life. Its physical EOF stays at that capacity. A
  number stays bound to its segment for as long as the open lasts, even
  while the segment is unmapped: the same segment can be mapped again, at
  another address if need be, and no other segment can take its number.
  Abandoning a transaction retains its files for reuse at the same size;
  it does not recreate them at another size.
- **MAP-14.** Segment numbers belong to one segment space (MAP-53) in one
  open of a database. The same database can be opened more than once in a
  process, each open with its own mappings.
- **MAP-15.** Opening a handle/unit maps every existing segment in that
  handle's selected working set before exposing the usable handle. This does
  not map unrelated handles or change which ancestor handles must be opened.
  A segment added later, or explicitly unmapped under MAP-5, is mapped when a
  pointer first names it, if the database has it. The pointer path resolves
  that miss before dereferencing memory, without requiring caller prewarming.
  Cold attachment may allocate resources and raise MAP-71's file I/O error
  through checked and unchecked pointer access alike; it is not an
  unconditionally nonthrowing path. A physical mapping alone is not an
  admitted segment view: any first-use integrity check required by MAP-41
  completes before the body is exposed. Once mapping and that admission are
  complete, access keeps the fast path guarantees of GEN-22/23/29. Opening
  does not imply checking every segment body. Admission validates the file
  before publishing its usable segment view and address registration
  (MAP-18, MAP-82); checksum damage is MAP-70 in either pointer policy.
  Failed opening releases its newly owned resources without exposing a
  partial handle. Failed later attachment exposes no partial view, preserves
  existing valid mappings and permits retry unless the file is actually
  damaged, replaced or otherwise refused. Attachment retains the caller's
  captured generation; it does not advance a snapshot.
  An explicit windowed reader under caller-provided namespace quiescence
  may perform MAP-5 unmap immediately after each successful physical
  mapping, before exposing the handle. It must inspect the same full
  working set, retain identity bindings and satisfy the same admission
  rules on reattachment. This mode releases files on unmap and requires
  a stable namespace for the reader lifetime. Ordinary opens keep all
  initial mappings.
- **MAP-16.** Segment files are created through gyldan-catalog, so a segment
  never exists under its name half written. The catalogue gives every
  creator of one segment the same name (CAT-54 there); gyldan-mapped tells
  it one segment of a unit from another by the segment's number. So two
  creators of one segment cannot both succeed.
  Segment and mapped root filenames carry the database's symbolic stem and
  distinguishing coordinates, with an extension different from journals
  (CAT-56). Header identities, not a shared stem, determine membership.

### Making and mapping segments

- **MAP-80.** Every segment of a unit uses its configured size in the first
  build. An allocation that cannot fit the configured usable body is refused
  by gyldan-generations as `AllocationRefused(too_large)` before files,
  segment numbers or allocation marks change (GEN-37); mapped does not
  create a larger segment for it. Larger segments and variable-size retained
  reuse are deferred in [Deferred storage features](../../dev-docs/DEFERRED_STORAGE_FEATURES.md).
- **MAP-81.** A segment's size is one that gyldan-generations allows
  (GEN-102 there): a whole number of its size units, at least one, and no
  more than the largest offset a segment pointer can hold. A size that is
  not, and a number that is taken, are each refused with gyldan-generations'
  own error and reason (GEN-101 there), as on every other segment space. A
  size is refused before a file is made, and the number stays free.
- **MAP-88.** The size unit of gyldan-generations is a whole number of the
  mapping units of gyldan-files (FILES-49 there), so every size a segment
  may have can be mapped. A build in which it is not is refused at compile
  time.
- **MAP-89.** A segment is mapped at an address that is a multiple of the
  address table's slice size (MAP-17), and the addresses from its physical
  mapped end up to
  the next multiple are kept free (FILES-40 of gyldan-files), so that every
  slice belongs to at most one segment. A mapping is asked to lie wholly
  within the addresses the table covers (FILES-70 there). One the system
  places outside them is not kept, and gyldan-files' refusal reaches the
  caller.
- **MAP-82.** Before a segment file is mapped, its original capacity is
  validated against MAP-80/81 and physical length must equal that full
  configured capacity, whether mutable, unsealed or sealed. Every shorter
  or longer file is wrong-length damage under MAP-70 before mapping, even
  if its seal is valid; a future trimmed format is unsupported here. The
  recorded used end must fit within capacity and pass overflow checks; it
  bounds the contents checksum without shortening the file. An invalid
  capacity or sealed extent is damaged. Sealed object-body access stays
  within the recorded used extent once known.
  Logical sealing may precede an exact extent being available in another
  open: only while the original full physical length is validated may its
  provisional body bound remain capacity, with existing snapshot/allocation
  checks unchanged. That does not permit writes. No short file is admitted.
- **MAP-83.** When segment creation fails and cleanup succeeds, the open is
  unchanged, the number stays free, and no created file or leftover remains.
  If cleanup also fails, report the original and cleanup failures together,
  with known paths, file identities, surviving state and any uncertainty
  (FILES-27). Do not claim the namespace is empty: a complete valid final
  file may remain with uncertain naming durability. An original I/O failure
  remains an I/O failure, not "already there". Retry inspects and revalidates
  the actual state under existing ownership before reuse or cleanup; it
  never blindly overwrites a valid file. Successful ordinary cleanup permits
  retry in the same open, including mapping another process's valid winner.
  Creation namespace uncertainty is not a journal transaction outcome.
- **MAP-84.** Leftovers of segment creations that were interrupted are
  removed by the holder of the writer's lock of the unit the segments belong
  to, when gyldan-shared says (SHR-84 there), and by nobody else. Only a
  file that the catalogue lists as a leftover of that unit (CAT-65 of
  gyldan-catalog) is removed. No other file in the folder is touched,
  however like a leftover its name is, and a creation that another unit's
  writer has under way is never disturbed.
- **MAP-85.** An open can say whether it has mapped a given segment, without
  mapping it. This observes the physical mapping; it does not establish
  first-use integrity or admission for body access (MAP-15, MAP-41).

### From an address to its segment

- **MAP-17.** It supplies the table gyldan-generations uses to find the
  segment file that holds a given address (GEN-13 and GEN-18 there). There
  is one for all the segment files of a process, whatever databases, units
  and opens they belong to. How a stored pointer comes to the right table in
  a process that also holds segments in ordinary memory is
  gyldan-generations' to say (open decision 4 there). The table has one
  entry for each fixed-size slice of the address space. The entries are
  kept in fixed-size leaves, each covering a fixed window of addresses, and
  a fixed array holds the leaf of each window, so a lookup is a shift, a
  load of the window's leaf, a load of the slice's entry and one comparison
  with the segment's end, with no lock and no search.
- **MAP-18.** Mapping a segment enters its whole range in the table, and only
  once the segment is fully set up, so a lookup never finds a segment that is
  half made. A private mapping awaiting MAP-41's first-use validation is not
  yet a usable registration; it enters the table after admission, before a
  body pointer is exposed. This does not require upfront body verification
  of all segments when a handle opens. Unmapping it clears those entries.
- **MAP-19.** The table's leaves are memory reserved through gyldan-files.
  A window's leaf is reserved when a segment is first entered in that
  window, before any of the segment's entries are written; if reserving
  fails, no entry is written and gyldan-files' failure reaches the caller.
  A leaf is kept for the life of the process, so a lookup, which takes no
  lock, never reads one that has been released. A lookup in a window that
  has no leaf finds no segment. Besides the fixed array, only the leaves of
  windows that have held segments take memory. On Windows each of them is
  committed, because reading memory that is only reserved faults there, and
  so counts against the system's commit limit.

### Sealing

- **MAP-20.** The next segment's file is made before it is needed, so that no
  commit waits for a file to be made. Making it ahead never changes where an
  allocation lands or what size its segment has (GEN-32 of
  gyldan-generations). All first-build segments of the unit have the same
  configured capacity; retained segments are reused without resizing or
  recreation after abort.
- **MAP-21.** Durable sealing uses this order while the segment's mapping
  remains read-only:
  1. its immutable data body is made durable through the mapping (FILES-46);
  2. the seal record is written into the kind-owned header through the
     existing file handle's bounded write (FILES-17);
  3. that file handle is synced, making the seal durable (FILES-12);
  4. filesystem read-only protection is applied through gyldan-files
     (MAP-90).
  No step makes the mapping writable again or changes the sealed data body,
  the common header or the immutable kind-header fields. The body checksum
  and seal-record checksum remain CRC-32C (MAP-23). Mutable seal metadata is
  read through the file's byte-read operation, not by assuming a positional
  write updated an already mapped header view.
- **MAP-22.** The seal record is in the header at the front of the file.
  Nothing is written after the contents to mark the end.
- **MAP-23.** The seal record holds a mark that the segment is sealed, the
  length of its contents, a CRC-32C checksum of its contents, the number of
  MAP-29, and a separate CRC-32C checksum of the record itself. No SHA-256
  checksum of the contents is required.
  The allocator prepares the exact retained used end before publication and
  supplies that frozen extent with the seal request after successful
  publication (GEN-94). The contents length is that end minus
  `first_object`, including retained allocation metadata and padding within
  the used extent. The absolute used end is therefore derivable from this
  existing record; its exact integrity extent does not authorize EOF trimming.
- **MAP-24.** A seal record that fails its own checksum means the segment is
  not sealed. A power loss during sealing therefore leaves an unsealed
  segment, never a wrongly sealed one.
- **MAP-25.** A sealed segment is mapped read-only by every process,
  including the writer. A stray write faults at once. The writer changes its
  own mapping from read-write to read-only in place, so the segment keeps
  its address. The later kind-header seal write of MAP-21 uses the file
  handle and does not relax that mapping protection.
- **MAP-26.** Sealing does not hold up commits. From the moment the request
  to seal returns, the segment is reported as sealed (GEN-91 and GEN-100 of
  gyldan-generations) and its data body is written no more, whether or not
  its seal is durable yet. The provider may still complete the kind-header
  seal and then apply filesystem protection under MAP-21/90. Those background
  steps do not hold up later commits. A restart of the system that finds the
  seal not durable finds the segment unsealed (MAP-24).
- **MAP-27.** A segment is sealed only when gyldan-generations asks for it,
  which is when a transaction is published: every segment that lies wholly
  below the segment of the published allocation mark is sealed then. A
  segment that an open transaction has allocated into is not sealed, so the
  transaction can still rewind into it.
- **MAP-28.** A transaction that is abandoned, by a rollback or by the death
  of its writer, leaves its segments unsealed and their files in place. The
  next transaction allocates in the same space, including a whole segment
  the abandoned one rolled into, and no file is made again for a segment
  that has the size now needed (MAP-20).
- **MAP-29.** A seal record also holds the number of the published
  transaction that sealed the segment: the number of the generation whose
  publication sealed it. gyldan-generations gives that number with the
  request to seal, in the call that repository defines (GEN-94 there). After
  a restart of the system, the newest sealed segment whose seal checks
  therefore says where making again what follows the sealed segments
  resumes, without the root file. An open gives the number a seal holds to
  whoever asks.
- **MAP-86.** No open keeps a writable mapping of a sealed segment for long.
  An open that holds a read-write mapping of a segment another process
  sealed makes that mapping read-only in place (MAP-25) when it finds the
  logical seal. The owner supplies the current published allocation frontier
  when asking for refresh: segments wholly below that frontier's segment are
  logically sealed even if their asynchronous seal records do not yet exist
  (GEN-91). gyldan-shared asks each time it takes the unit's writer's lock,
  before it writes. Durable seal records are read through the file byte-read
  operation and validated separately. The frontier establishes logical
  immutability, not durable completion or a substitute sealing-generation
  number. A segment first mapped after logical sealing is read-only.
- **MAP-90.** After the seal's final sync succeeds, the provider asks
  gyldan-files to make that same physical file read-only in the filesystem.
  This is an additional write guard, separate from mapping protection and
  seal validity. Filesystem permissions or attributes never establish a
  checksum result, durable completion or permission to skip validation;
  callers can change them and copies can carry or lose them. Existing open
  writable descriptors or mappings may remain writable, so MAP-25/86 still
  apply. A failure to set the guard is reported separately as protection
  failure, preserving the valid durable seal and committed transaction; it
  causes no rollback, truncation or body rewrite. Retrying protection under
  the owner's authority need not rewrite a valid seal. Recovery and
  replacement preserve read-only sealed bodies and use the existing staged
  replacement/removal protocol; they do not make a body mapping writable to
  repair it in place. The owning files layer handles platform-specific
  metadata needed for an already authorized removal. This is no general
  permission to make the body writable or overwrite the seal.
- **MAP-91.** **Deferred:** sealed-segment EOF trimming is not part of the
  first build; every segment retains its configured full length for life.
  Future rationale and constraints are in
  [Deferred storage features](../../dev-docs/DEFERRED_STORAGE_FEATURES.md), not
  a pending first-build seal job or implementation prerequisite.

### What is current

- **MAP-30.** The word that names the current generation of a unit is kept
  in a file that is never sealed, and is mapped by every process that opens
  the unit.
- **MAP-31.** That file also records what the mapped state depends on being
  true: the boot of the system it was last written in, and whether it has
  been replaced. It also records whether the unit is ready for current reads
  and transactions or is being rebuilt (MAP-37).
- **MAP-32.** No file records a byte order, and none is refused for one.
  Every stored number is big-endian on every machine (BASE-40 of
  gyldan-base).
- **MAP-33.** That file is the unit's root file. Each unit has one (CAT-20 of
  gyldan-catalog), so a database with several units has several. It starts
  with the common header of gyldan-catalog, with the kind `root`, followed
  by the root file's own header, which holds the publication word and the
  records of MAP-31. Like a segment file it is made whole, at a length that
  gyldan-files can map (FILES-49 there), and never changes length.
- **MAP-34.** A root file is created with the first generation already
  published and with no boot recorded, and appears under its name only when
  that is so. No unit exists with nothing published. The first generation is
  written by the call gyldan-generations supplies for it, at a place
  gyldan-mapped gives.
- **MAP-35.** Creating a unit's files is a call made by the holder of the
  unit's writer's lock (MAP-6; SHR-69 of gyldan-shared). The lock is not
  what keeps the files single: creators of one unit's files compete for the
  name of its root file, which gyldan-catalog gives and which is the same
  for every creator of that file (CAT-54 there). Exactly one succeeds. The
  others are refused as "already there" and successful cleanup leaves nothing
  from their attempts. Cleanup failure is reported under MAP-83/FILES-27,
  without pretending that removal succeeded. The winner holds the files that
  a later open finds.
- **MAP-36.** A root file that is damaged, is of another kind, or is of a
  format this code does not know is refused by name (MAP-70), as a segment
  is.
- **MAP-37.** An affected unit is unavailable for ordinary current reads
  and new transactions while its working state is being rebuilt. Under the
  unit's writer authority, the owner marks its usable old control as
  rebuilding before replay starts and keeps every replacement candidate
  unavailable until reconstruction is complete. Intermediate replay
  publications are never offered as current state. The owner establishes
  the final published generation and corresponding handle-local change,
  validates the completed file set and records the current boot before the
  provider makes the replacement ready. The provider publishes readiness
  with release ordering; readers inspect it with acquire ordering before
  and after capturing the current publication, without taking a reader lock.
  Shared maps an observed rebuilding state to its named `rebuilding`
  refusal and checks readiness again before starting a transaction. Missing,
  damaged or untrusted control metadata retains its existing refusal or
  trust result; there is no separate readiness file. A retained stale
  snapshot reads its already captured backing under CORE-143 and SHR-100,
  independently of current readiness, and is never revived or rebound by
  activation. The readiness marker does not clear a replaced mark.
- **MAP-87.** gyldan-mapped protects its two kinds' own headers itself: the
  common header's checksum does not cover them (CAT-14 of gyldan-catalog).
  The part of a segment's own header that never changes, which is its
  number, tier and size, is under a CRC-32C checksum written when the file
  is made, and a segment whose header fails it is refused as damaged. The
  seal record has its own (MAP-23). In a root file the boot record is under
  a CRC-32C checksum of its own, and one that fails it counts as no boot
  recorded, so the state is not trusted. Replaced and readiness markers are
  one word each, written with one store. Version 2 publication uses the
  independently validated alternating heads of MAP-92; its atomic sequence
  release is the visibility transition.

- **MAP-92.** Root transaction heads alternate in the first two absolute
  4 KiB blocks, preserving Catalog's immutable common bytes. Each contains
  a monotone sequence, opaque generations publication address, generation,
  optional opaque prior journal position/own UUID/previous UUID, owning FileId
  and independent CRC-32C. Selection uses the highest valid sequence and
  refuses conflicting equal sequences or stable absence of valid heads.
  Preparation before journal durability must not make a newer head selectable;
  only the final nonthrowing publication release does so. Root body placement
  and pointer bounds reserve the complete first 8192 bytes for control.
- **MAP-93.** Replacement persists validated monotone incarnation, exact
  predecessor identity, activation intent and exact successor evidence in
  independently protected alternating lineage records. Make candidate payload
  and intent durable while rebuilding; then persist and sync the old root's
  permanent replacement and exact successor identity/incarnation/head; only
  afterward release candidate readiness. A failed durability barrier cannot
  authorize activation. Activation performs no allocation or Files call and
  returns a named result without throwing. Reopening interrupted same-boot
  evidence repeats required sync before authorization. Active replacements
  do not require retired predecessor files to remain forever.
- **MAP-94.** Public typed root inspection revalidates a Catalog observation's
  physical identity, immutable common bytes and root format and exposes the
  actual allocator configuration, committed head, boot, readiness and lineage.
  Shared reconstructs UnitSpec through that API rather than guessed capacity
  or private-byte parsing. Existing-file lookup uses Catalog-observed names,
  validates opened ownership/physical identity and refreshes for later growth;
  canonical filenames remain a creation convention, not ownership evidence.
- **MAP-95.** Catch-up of an already-active incarnation gates ordinary current
  captures while applying privately and prepares a final nonthrowing readiness
  release without changing its activation lineage or requiring a retired
  predecessor file. A control-only recovery open validates the observed root
  without scanning/opening corrupt members, can mark it unavailable/replaced,
  and never grants current-data access.

### Trust

- **MAP-40.** Segment files are not made durable at each commit. The journal
  is. Within one boot of the system every process sees what any process
  wrote, synced or not; after a power loss any page that was not synced may
  be lost.
- **MAP-41.** A sealed segment is trusted by its seal: after a restart of the
  system it is used as it is if its contents match the checksum in its seal
  record. Unsealed segments and the root file are trusted only if they were
  last written in the boot running now. A root file last written in another
  boot, or with no boot recorded, still opens: the space reports that it is
  not trusted, and gyldan-shared rebuilds what is not.
- **MAP-42.** The source of the current boot is a collaborator, so a test can
  simulate a restart.
- **MAP-43.** When a unit's files are replaced by a rebuild, the unit's old
  root file is marked as replaced first. A process that still has the old
  files mapped learns of it at its next look at what is current and is told
  to open the database again. It is never moved onto the new files in place.
  Retained stale snapshots continue reading their captured backing as
  MAP-37 requires; they do not claim to be the current unit.
- **MAP-44.** The current boot is recorded by the holder of the unit's
  writer's lock, before the store that makes a generation visible, whenever
  the boot recorded differs from the current one. It can also be recorded
  with no publication, for a unit whose files were just made or rebuilt.
  gyldan-shared makes the call, in the step gyldan-generations offers before
  a generation is visible (GEN-63 there).
- **MAP-45.** The replaced mark is written and read atomically, and is never
  cleared: files once replaced are never trusted again. Opening files that
  carry it is refused as replaced. After the mark, a segment that an open of
  the old files finds missing, unreadable or belonging to another database
  is refused as replaced, never as missing, damaged or foreign.
- **MAP-46.** Everything gyldan-mapped keeps is derived. The journals are the
  truth of a database, and nothing in a segment file or a root file is
  trusted over them. Every file of both kinds can be deleted and made again
  from the journals with nothing lost, so gyldan-mapped is given nothing to
  keep that exists nowhere else.

### Tiers

- **MAP-50.** Each segment records its tier. The tier of a segment is given to
  gyldan-generations with the segment, which enforces the rule about tiers.
- **MAP-51.** Segments of several tiers can be open together in one open of a
  database.
- **MAP-52.** Each unit of a database, which is one part that is written
  independently with a writer's lock of its own (CAT-17 of gyldan-catalog),
  has its own root file, and so its own publication word, boot record and
  replaced and readiness marks. Every segment belongs to one unit, has that
  unit's tier, and carries the unit's UUID and direct parent list in its
  common header (MAP-8). Each unit's files are
  created, opened, trusted, made again and marked as replaced on their own,
  so nothing here makes the writer of one unit wait for the writer of
  another.
- **MAP-53.** One segment space holds one independently published unit/tier,
  with its own segment-number series, publication word and allocation mark.
  A database open uses a separate space for each unit it needs. This settles
  generations' integration decision 3; an ordinary cross-tier pointer is a
  pointer into another space and is refused by checked access.

### Access

- **MAP-60.** A process that only reads maps every segment file read-only.
- **MAP-61.** A read-only open writes nothing: not to a segment file, not to
  a root file, and no boot record or replaced mark. It can still say all an
  opener must know before it reads: that a file is missing or damaged
  (MAP-70), that the state is not trusted (MAP-41), and that the files were
  replaced (MAP-45) or are being rebuilt (MAP-37).
- **MAP-62.** An open made while a rebuild is putting new files in the place
  of a unit's old ones maps files of one set only. It finds the old set and
  is refused as replaced or rebuilding, or the incomplete new set, which
  it reports as rebuilding or not trusted, or the complete ready new set.
  Recording a boot alone does not make a replacement ready (MAP-37).
  It never maps a segment of one set under the root file of the
  other. How a segment of one set is told from the same segment of the
  other follows from the catalogue's filename and working-set coordinate
  contract (CAT-50, CAT-54, CAT-56); distinct filenames alone do not prove
  correct selection of the active set.
- **MAP-63.** Closing an open, or letting go of it in any other way, writes
  nothing to any file and changes nothing that is shared. It gives up its
  mappings and its file handles and nothing more. So an open that a child of
  `fork` inherits can be let go there with no effect on its parent or on any
  other process.

### Refusals

- **MAP-70.** Each way a database or a segment can be refused has a name:
  missing; already there; not a segment; a segment of another kind; a format
  this code does not know; damaged; a segment of another database; a segment
  whose header gives another number; a segment file of another length than
  its header records; replaced; rebuilding.
- **MAP-71.** A file that cannot be looked at, opened or mapped because the
  system failed, for want of permission or of address space, say, is
  reported as the I/O error of gyldan-files, with its cause. It is never
  reported as a refusal of MAP-70, because the same file may open later.
  This applies both while opening a handle and during later pointer-driven
  attachment (MAP-15). The error can propagate through storage and its API
  wrappers; it is not converted to a missing segment or an invalid pointer.
  A read or attachment I/O error alone does not make the session stale as a
  failed commit does.

## Interface (proposed)

Namespace `gyldan::mapped`.

```cpp
struct SealRecord {
    base::ByteCount contents;
    base::Checksum32 checksum;                       // CRC-32C of the contents (MAP-23)
    generations::GenerationNumber sealed_by;         // MAP-29: the published transaction that sealed it
};

struct SegmentHeader {                 // the segment's own part, after the common header
    generations::SegmentNumber number; // number, tier and size are under one checksum (MAP-87)
    generations::Tier tier;
    base::ByteCount size;
    std::optional<SealRecord> seal;    // MAP-22, MAP-23
};

enum class Refusal {
    missing, already_exists, not_a_segment, other_kind, unsupported_format,
    damaged, foreign_database, wrong_segment_number, wrong_length, replaced, rebuilding,
};
class DatabaseRefused : public std::runtime_error {
public:
    Refusal refusal() const noexcept;
};

// A size no segment may have, and a number that is taken, are refused with
// generations::SegmentRefused and its reason (MAP-81). There is no error of
// this repository for either.

enum class Trust { this_boot, not_trusted };
enum class Standing { current, replaced };                              // MAP-45
enum class Availability { ready, rebuilding };                          // MAP-37
enum class SegmentState { not_mapped, mapped };                         // MAP-85

struct MappedAddresses {               // MAP-17: meets generations::AddressTable
    static const generations::SegmentRecord* segment_of(const void* address) noexcept;
};

// One unit's space (MAP-52, MAP-53). Meets generations::WritableSpace and DatabaseSpace.
template<files::Folder Folder, files::BootSource Boot = files::SystemBoot>
class SegmentFiles {
public:
    // MAP-34, MAP-35: makes the unit's root file, with its first generation published;
    // by the holder of the unit's writer's lock.
    static SegmentFiles create(catalog::Catalog<Folder>&, catalog::DatabaseId, catalog::UnitId,
                               const std::vector<catalog::UnitId>& parents, SpaceOptions); // MAP-8
    // MAP-15: maps every existing segment of this unit's selected working set.
    // Throws DatabaseRefused; a failure of the system is files::IoError (MAP-71).
    static SegmentFiles open(catalog::Catalog<Folder>&, const catalog::DatabaseFiles&, catalog::UnitId, Access);

    // MAP-15, MAP-41, MAP-45: attaches and completes pending admission before returning.
    // MAP-70 damage or MAP-71 I/O failure may propagate through either pointer policy.
    generations::SegmentView view(generations::SegmentNumber) const;
    SegmentState state(generations::SegmentNumber) const noexcept;                    // MAP-85: maps nothing
    void unmap(generations::SegmentNumber);                                           // MAP-5, MAP-13: no thread may still use its memory
    // MAP-80 to MAP-83, MAP-89; throws generations::SegmentRefused (MAP-81).
    generations::SegmentView create_segment(generations::SegmentNumber, base::ByteCount size);
    // MAP-21, MAP-23, MAP-27, MAP-29: GEN-94 supplies frozen used_end from segment start.
    generations::SegmentView seal_segment(generations::SegmentNumber,
                                         generations::GenerationNumber sealed_by,
                                         base::ByteOffset used_end);
    SealCheck check_seal(generations::SegmentNumber) const;                           // MAP-41: matches, differs, not_sealed
    std::optional<generations::GenerationNumber> sealed_by(generations::SegmentNumber) const;   // MAP-29: none if not sealed
    void refresh_seals(generations::AllocationMark published_mark);                    // MAP-86: owner supplies current published frontier
    const generations::Publication& publication() const;                              // MAP-30

    Trust trust() const;                                                              // MAP-41
    void record_boot();                                                               // MAP-44: by the holder of the unit's writer's lock
    Standing standing() const noexcept;                                               // MAP-45
    void mark_replaced();                                                             // MAP-43
    Availability availability() const noexcept;                                       // MAP-37: acquire read
    void mark_rebuilding();                                                           // MAP-37: caller holds writer authority
    void publish_ready() noexcept;                                                    // MAP-37: owner prepared complete final publication and boot
    catalog::DatabaseId database() const noexcept;
    catalog::UnitId unit() const noexcept;                                            // MAP-52
};

enum class Access { read_only, read_write };
struct SpaceOptions {
    base::ByteCount segment_size;
    generations::Tier tier;
    Availability initial_availability = Availability::ready; // replacement candidates require rebuilding
};
```

## Tests required

- Every test of gyldan-generations, on segment files.
- Segment files stay at configured full capacity through creation, abort,
  reuse, sealing and reopen. Refuse every short or oversized physical file
  before mapping, including a shortened file with a valid seal. Seal CRC
  reads only its exact recorded used extent and performs no unused-tail scan
  or truncate (MAP-12, MAP-13, MAP-23, MAP-82, MAP-91).
- Pause after publication but before another open receives an exact seal
  extent. Its validated full-length provisional view retains snapshot checks
  and refuses writes; once the extent is known, its body bound is exact.
  Do not guess the used end from the final allocation frontier, add reader
  waits or demand a new shared extent table (MAP-82; GEN-100).
- Creating and opening again: a new unit has its first generation published
  and no boot recorded (MAP-34). Opening maps all existing segments of that
  selected working set, including ones no pointer has yet named, and no
  unrelated handle's segments. MAP-85 observes those mappings without
  attaching anything. Each refusal of MAP-70 is provoked and
  named, for a segment and for the root file (MAP-36).
- A file that the system will not open is reported as an I/O error, not as a
  refusal (MAP-71).
- Sizes: each size MAP-81 refuses, and a number that is taken, each refused
  with gyldan-generations' reason and with the number still free after a
  refused size; an allocation too large for the configured usable body is
  refused without changing files or allocation state (MAP-80); a segment
  file of the wrong length is refused by that
  name before it is mapped (MAP-82).
- A segment unmapped and mapped again at another address: a runtime pointer
  kept across it still names the same object, as the test of GEN-28 of
  gyldan-generations asks (MAP-13).
- A full disk, simulated by making the file's creation fail: the error comes
  from making the segment, and nothing is left (MAP-12, MAP-83).
- A segment creation that fails at the step that gives the file its name:
  the open is unchanged, the error is an I/O error, no file or leftover
  remains when cleanup succeeds, the same open makes the segment on the next
  try, and it maps the segment when another open makes it instead (MAP-83).
- Fail cleanup after the original create failure. Preserve both causes and
  report known paths/identities and namespace uncertainty. Exercise a valid
  complete final file whose naming durability is uncertain; retry revalidates
  it under existing ownership rather than treating it as corrupt, absent or
  safe to overwrite. Keep these diagnostics distinct from transaction-UUID
  outcome lookup (MAP-83; FILES-27).
- Leftovers: making a segment removes no planted leftover and no planted
  file whose name is nearly a leftover's (MAP-84).
- One database opened twice in one process: two mappings of the same bytes,
  at different addresses (MAP-14).
- Two units of one database: each has its own root file, the same segment
  number names a different file in each, a writer of each publishes while
  the other has a transaction open, and replacing one unit's files leaves
  the other's as they were (MAP-52).
- The address table answers for the first and the last byte of a segment's
  range, not for the byte after it, and answers "none" for an address
  outside every segment (MAP-17, MAP-18). A segment is mapped at a multiple
  of the slice size, and a mapping that would lie outside the addresses the
  table covers is not kept (MAP-89).
- Threads of one process creating the same unit's files at once, for many
  rounds: one wins each round and no leftover remains. Lookups run beside
  segments being mapped on first use (MAP-5).
- Real processes:
  - readers in other processes following a writer, each generation whole;
  - a writer killed at every point of a commit, and what the next opener
    finds. The next transaction allocates where the abandoned one did,
    including a segment it rolled into, which is still unsealed and whose
    file is not made again (MAP-27, MAP-28);
  - several processes creating the same unit's files at once: one succeeds,
    the others are refused as "already there", and the winner holds the
    files a later open finds (MAP-35).
- Sealing: a power loss simulated at each step of MAP-21 leaves an unsealed
  segment or a complete valid seal, never a seal trusted over undurable body
  bytes; a sealed segment whose contents are then damaged is reported. The
  power loss is simulated with a copy of the file that is brought up to date
  only when gyldan-files reports a range made durable (FILES-71 there).
- The seal worker flushes the immutable body through its read-only mapping,
  writes only the kind seal through the file handle, syncs that handle and
  then applies filesystem read-only protection. Partial record writes,
  failures of either sync and a protection-only failure are distinct. The
  last preserves a valid durable seal and never reports transaction rollback.
  Verify the exact order, unchanged body/common-header bytes, previously
  mapped headers and fresh opens on macOS, Linux and Windows (MAP-21/90).
- Sealing happens only at publication: a transaction that rolls into a new
  segment and is then rewound or abandoned seals nothing (MAP-27). A seal
  record holds the number of the published transaction that sealed it, and
  an open made after a simulated restart reads it back from the newest
  sealed segment (MAP-29). The writer's mapping of a sealed segment is
  read-only at the same address (MAP-25).
- A segment that one process has mapped for writing and another seals: after
  the first is asked to look for seals, its mapping is read-only at the same
  address and a write through it faults; a segment first mapped after its
  seal is read-only from the start (MAP-86).
  Repeat while the seal worker is paused before it writes any valid seal:
  the published frontier still causes the next writer to downgrade that
  segment. No filesystem permission check substitutes for that refresh.
- Change or copy filesystem permissions independently of bytes. Read-only
  files with damaged or absent seals still fail normal trust checks; writable
  files with valid seals do not bypass checks or lose their durable history.
  Exercise an existing writable descriptor and mapping across the permission
  change to verify that safety does not depend on revoking them. Repair and
  replacement of read-only files retain owner exclusion and never overwrite
  the protected body in place (MAP-90).
- The kinds' own headers: a segment whose number, tier or size is damaged is
  refused as damaged though its common header checks; a boot record that
  fails its checksum is reported as not trusted (MAP-87).
- After one process opens a handle, another grows it with a new segment.
  Direct stored and runtime pointer access in the first process maps that
  target before dereferencing it, with the same captured generation and
  checked/unchecked behavior. Inject failures in file opening, header/length
  inspection, reservation and mapping; the original I/O cause reaches the
  caller, no partial view or registry entry escapes, existing mappings stay
  usable, the session is not made stale and a later retry can succeed.
  Test missing/damaged/replaced separately as named refusals. Count no
  allocation or OS work on subsequent admitted/validated follows (MAP-15,
  MAP-18, MAP-71).
- After a restart, opening maps the existing selected set without verifying
  every body. An unverified mapped body has no usable address registration;
  first access completes MAP-41's check before exposing it. Inject a bad
  checksum and assert named damage in both pointer policies. After successful
  admission, following the same target meets the fast-path bounds.
- Fail initial handle mapping after some segments were admitted; expose no
  usable partial handle, release only its newly owned mappings/registrations
  and file handles, preserve other opens, and succeed on a later retry.
  Race a new segment's creation with opening and resolve any later observed
  segment through the same demand-attachment path (MAP-15).
- A simulated restart: the state is reported as not trusted, and so is a
  root file with no boot recorded (MAP-41). The boot is recorded before a
  generation is visible (MAP-44).
- A rebuild under a reader: the reader is told the files were replaced. A
  segment that goes missing or changes after the mark is refused as
  replaced, files that carry the mark are refused on opening, and the mark
  is never cleared (MAP-45).
- Mark a unit rebuilding before replay, pause at every intermediate replay
  publication, and attempt read-only open, a current read and a transaction
  start. They report rebuilding or the applicable untrusted/replaced refusal;
  no partial generation becomes current. Only completed activation exposes
  the final generation/change. Verify acquire/release ordering, failure before
  readiness, and process death with no clearing of old replacement state.
  Keep a stale captured snapshot alive across the rebuild and later allocation;
  its retained reads still work and it never becomes writable (MAP-37).
- Root and child creation copy the same direct-parent list into every root
  and segment header, including precreated and replacement files. Accept a
  root whose unit UUID equals its logical database UUID. Refuse inconsistent,
  foreign, self-cyclic and indirectly cyclic ancestry through catalogue
  validation, and reject multiple parents as unsupported in the first build
  without assigning inheritance precedence (MAP-8).
- A read-only open of a unit whose files are sound, missing, damaged, not
  trusted and replaced in turn: each is reported by its name, and no byte of
  any file is changed (MAP-61).
- Opens made again and again while another process replaces a unit's files:
  each is refused as replaced or rebuilding, reports the state as not trusted,
  or opens the complete ready new set, and none maps files of both sets
  (MAP-62).
- Closing an open changes no byte of any file (MAP-63).
- A unit's segment files and root file deleted: the unit's files are created
  again, and nothing asks for anything the deleted files held (MAP-46).
- A write through a read-only mapping faults.

## Out of scope

- Generations, snapshots, allocation and pointers:
  [gyldan-generations](../../gyldan-generations/dev-docs/REQUIREMENTS.md).
- Rebuilding a database's files from its journals, and taking the writer's
  lock of a unit:
  [gyldan-shared](../../gyldan-shared/dev-docs/REQUIREMENTS.md).
- Reclaiming space.

## Settled choices

Choices that need no further decision.

- **A slice of the address table is 4 MiB,** and the table covers addresses
  below 2^48 (MAP-17). The sizes a segment may have are not set here: they
  are gyldan-generations' (MAP-81).
- **CRC-32C protects both the segment contents and the seal record,** with
  a separate checksum for each (MAP-23). Parent-handle entries have no
  file-checksum field; catalogue reports the checksum from each file's own
  kind header (CAT-16).
- **Mapped owns the segment and root header readers.** gyldan-shared passes
  them to the catalogue, which uses their lifetime and checksum observations
  without interpreting either format (CAT-23, CAT-24).
- **Logical sealing protects the body; durable sealing finishes the header.**
  MAP-21 uses mapped body durability, a bounded file-handle seal write and
  file sync, then filesystem read-only protection. Permissions are an extra
  guard and never validation evidence (MAP-90).

## Deferred

Not in the first build. Each is an addition that can be made later without
undoing what is built first.

- **Oversized allocations and sealed EOF trimming.** MAP-80/91 exclude both
  from first-build work. See [Deferred storage features](../../dev-docs/DEFERRED_STORAGE_FEATURES.md)
  for their complete future rationale and constraints.
- **Tuning the configured segment size.** A segment is sealed at a
  publication (MAP-27), not at a size; what can be tuned is the size
  segments are made at. In the first build it is a parameter with a default.
  The right value follows from a target restart time and from how fast
  replay is, which is measured once there is something to measure.
- **Checking a sealed segment's checksum in the background.** In the first
  build it is checked when the segment is first used after a restart.
- **Multiple-parent handle inheritance.** Common headers carry parent lists
  now; this build accepts only an empty root list or one parent for a child.
  This does not restrict concept inheritance, which this repository does
  not interpret.

## Open decisions

No checksum choice remains open in this repository.

Open elsewhere, and referred to here:

- **Whether a segment space holds one tier or several** is open decision 3 of
  [gyldan-generations](../../gyldan-generations/dev-docs/REQUIREMENTS.md).
  MAP-53 and the interface follow what is decided there. That every unit
  has a root file of its own is not open (MAP-52).
- **How a stored pointer finds its table** when one process has segment
  spaces of more than one kind is open decision 4 of gyldan-generations.
  MAP-17 follows what is decided there.
The catalogue design owns the concrete naming proposal under CAT-50 through
CAT-56. MAP-16, MAP-35 and MAP-62 use its shared stem and distinguishing
working-set/file coordinates; replacement selection still requires validation.
