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

### Segment files

- **MAP-10.** A segment is one file. It starts with the common header of
  gyldan-catalog, with the kind `segment`, followed by the segment's own
  header.
- **MAP-11.** The segment's own header holds its number, its tier, its size,
  a checksum of those three (MAP-87), and its seal.
- **MAP-12.** A segment's file is made whole, at a fixed size, with its
  storage allocated (FILES-43 of gyldan-files), and is never moved,
  lengthened or shortened. A full disk is therefore an error from making the
  file, and never a fault when the segment's memory is later written. Only
  on a file system that cannot allocate storage ahead can a later write fail
  for want of space, as FILES-43 says.
- **MAP-13.** A segment's number, tier and size are fixed for its life. A
  number stays bound to its segment for as long as the open lasts, even
  while the segment is unmapped: the same segment can be mapped again, at
  another address if need be, and no other segment can take its number. The
  one exception that may be made is for a segment no published transaction
  has allocated into, which open decision 2 of gyldan-generations may have
  made again at another size (MAP-20).
- **MAP-14.** Segment numbers belong to one segment space (MAP-53) in one
  open of a database. The same database can be opened more than once in a
  process, each open with its own mappings.
- **MAP-15.** A segment that a pointer names and this open has not mapped is
  mapped then, if the database has it.
- **MAP-16.** Segment files are created through gyldan-catalog, so a segment
  never exists under its name half written. The catalogue gives every
  creator of one segment the same name (CAT-54 there); gyldan-mapped tells
  it one segment of a unit from another by the segment's number. So two
  creators of one segment cannot both succeed.

### Making and mapping segments

- **MAP-80.** Segments are normally of the configured size. When
  gyldan-generations asks for a larger one, for an allocation that does not
  fit in an empty segment of the configured size, the segment is made at the
  size asked. Such a segment is made when it is asked for; MAP-20 does not
  apply to it.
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
  address table's slice size (MAP-17), and the addresses from its end up to
  the next multiple are kept free (FILES-40 of gyldan-files), so that every
  slice belongs to at most one segment. A mapping is asked to lie wholly
  within the addresses the table covers (FILES-70 there). One the system
  places outside them is not kept, and gyldan-files' refusal reaches the
  caller.
- **MAP-82.** Before a segment file is mapped, its length is checked against
  the size its header records, and that size against MAP-81. A file of
  another length is refused by that name, and a header whose size is not
  valid is refused as damaged (MAP-70). Neither is mapped: touching a missing
  part of a mapping would fault.
- **MAP-83.** A segment creation that fails leaves the open as it was. The
  number stays free, and neither a file nor a leftover remains. The error is
  an I/O error, not "already there". The same open can make the segment on a
  later try, and maps the segment if another process makes it meanwhile.
- **MAP-84.** Leftovers of segment creations that were interrupted are
  removed by the holder of the writer's lock of the unit the segments belong
  to, when gyldan-shared says (SHR-84 there), and by nobody else. Only a
  file that the catalogue lists as a leftover of that unit (CAT-65 of
  gyldan-catalog) is removed. No other file in the folder is touched,
  however like a leftover its name is, and a creation that another unit's
  writer has under way is never disturbed.
- **MAP-85.** An open can say whether it has mapped a given segment, without
  mapping it.

### From an address to its segment

- **MAP-17.** It supplies the table gyldan-generations uses to find the
  segment file that holds a given address (GEN-13 and GEN-18 there). There
  is one for all the segment files of a process, whatever databases, units
  and opens they belong to. How a stored pointer comes to the right table in
  a process that also holds segments in ordinary memory is
  gyldan-generations' to say (open decision 4 there). The table has one
  entry for each fixed-size slice of the address space, so a lookup is a
  shift, a load and one comparison with the segment's end, with no lock and
  no search.
- **MAP-18.** Mapping a segment enters its whole range in the table, and only
  once the segment is fully set up, so a lookup never finds a segment that is
  half made. Unmapping it clears those entries.
- **MAP-19.** The table itself is address space reserved through gyldan-files
  and uses physical memory only for the slices that hold segments. On
  Windows the whole table is committed, because reading memory that is only
  reserved faults there, and so it counts against the system's commit limit.

### Sealing

- **MAP-20.** The next segment's file is made before it is needed, so that no
  commit waits for a file to be made. Making it ahead never changes where an
  allocation lands or what size its segment has (GEN-32 of
  gyldan-generations). What is done with a segment that exists at another
  size than the next allocation needs is open decision 2 of
  gyldan-generations, and gyldan-mapped does what is decided there.
- **MAP-21.** A segment is sealed in this order, each step through the
  mapping (FILES-46 and FILES-47 of gyldan-files):
  1. its contents are made durable;
  2. a seal record is written in the segment's own header;
  3. the file is made durable again.
- **MAP-22.** The seal record is in the header at the front of the file.
  Nothing is written after the contents to mark the end.
- **MAP-23.** The seal record holds a mark that the segment is sealed, the
  length of its contents, a checksum of its contents, the number of MAP-29,
  and a checksum of the record itself, which is CRC-32C. Open decision 1
  says which checksum is taken of the contents.
- **MAP-24.** A seal record that fails its own checksum means the segment is
  not sealed. A power loss during sealing therefore leaves an unsealed
  segment, never a wrongly sealed one.
- **MAP-25.** A sealed segment is mapped read-only by every process,
  including the writer. A stray write faults at once. The writer changes its
  own mapping from read-write to read-only in place, so the segment keeps
  its address.
- **MAP-26.** Sealing does not hold up commits. From the moment the request
  to seal returns, the segment is reported as sealed (GEN-91 and GEN-100 of
  gyldan-generations) and is written no more, whether or not its seal is
  durable yet. A restart of the system that finds the seal not durable
  finds the segment unsealed (MAP-24).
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
  seal. It looks for the seals of the segments it has mapped for writing
  when it is asked to, and gyldan-shared asks each time it takes the unit's
  writer's lock, before it writes. A segment first mapped after it was
  sealed is mapped read-only.

### What is current

- **MAP-30.** The word that names the current generation of a unit is kept
  in a file that is never sealed, and is mapped by every process that opens
  the unit.
- **MAP-31.** That file also records what the mapped state depends on being
  true: the boot of the system it was last written in, and whether it has
  been replaced.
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
  others are refused as "already there" and leave nothing behind, and the
  winner holds the files that a later open finds.
- **MAP-36.** A root file that is damaged, is of another kind, or is of a
  format this code does not know is refused by name (MAP-70), as a segment
  is.
- **MAP-87.** gyldan-mapped protects its two kinds' own headers itself: the
  common header's checksum does not cover them (CAT-14 of gyldan-catalog).
  The part of a segment's own header that never changes, which is its
  number, tier and size, is under a CRC-32C checksum written when the file
  is made, and a segment whose header fails it is refused as damaged. The
  seal record has its own (MAP-23). In a root file the boot record is under
  a CRC-32C checksum of its own, and one that fails it counts as no boot
  recorded, so the state is not trusted. The publication word and the
  replaced mark are one word each, written with one store.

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
  replaced mark. Every segment belongs to one unit, has that unit's tier,
  and carries the unit's UUID in its common header. Each unit's files are
  created, opened, trusted, made again and marked as replaced on their own,
  so nothing here makes the writer of one unit wait for the writer of
  another.
- **MAP-53.** Whether one segment space holds one unit, with a series of
  segment numbers of its own, or several units under one series is open
  decision 3 of gyldan-generations, and gyldan-mapped does what is decided
  there. The interface below is written for the first, as that repository's
  is: a space is one unit's, and an open of a database holds a space for
  each unit it uses.

### Access

- **MAP-60.** A process that only reads maps every segment file read-only.
- **MAP-61.** A read-only open writes nothing: not to a segment file, not to
  a root file, and no boot record or replaced mark. It can still say all an
  opener must know before it reads: that a file is missing or damaged
  (MAP-70), that the state is not trusted (MAP-41), and that the files were
  replaced (MAP-45).
- **MAP-62.** An open made while a rebuild is putting new files in the place
  of a unit's old ones maps files of one set only. It finds the old set and
  is refused as replaced, or the new set before the rebuild has recorded
  the boot in it (MAP-44), which it reports as not trusted, or the complete
  new set. It never maps a segment of one set under the root file of the
  other. How a segment of one set is told from the same segment of the
  other follows from how the catalogue names the files a rebuild makes,
  which is open decision 3 of gyldan-catalog.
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
  its header records; replaced.
- **MAP-71.** A file that cannot be looked at, opened or mapped because the
  system failed, for want of permission or of address space, say, is
  reported as the I/O error of gyldan-files, with its cause. It is never
  reported as a refusal of MAP-70, because the same file may open later.

## Interface (proposed)

Namespace `gyldan::mapped`.

```cpp
struct SealRecord {
    base::ByteCount contents;
    Checksum checksum;                               // of the contents (MAP-23); open decision 1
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
    damaged, foreign_database, wrong_segment_number, wrong_length, replaced,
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
    static SegmentFiles create(catalog::Catalog<Folder>&, catalog::DatabaseId, catalog::UnitId, SpaceOptions);
    // Throws DatabaseRefused; a failure of the system is files::IoError (MAP-71).
    static SegmentFiles open(catalog::Catalog<Folder>&, const catalog::DatabaseFiles&, catalog::UnitId, Access);

    generations::SegmentView view(generations::SegmentNumber) const;                  // MAP-15, MAP-45
    SegmentState state(generations::SegmentNumber) const noexcept;                    // MAP-85: maps nothing
    void unmap(generations::SegmentNumber);                                           // MAP-5, MAP-13: no thread may still use its memory
    // MAP-80 to MAP-83, MAP-89; throws generations::SegmentRefused (MAP-81).
    generations::SegmentView create_segment(generations::SegmentNumber, base::ByteCount size);
    // MAP-21, MAP-27, MAP-29. The shape of this call, with the number it
    // carries, is WritableSpace's (GEN-94 of gyldan-generations).
    generations::SegmentView seal_segment(generations::SegmentNumber, generations::GenerationNumber sealed_by);
    SealCheck check_seal(generations::SegmentNumber) const;                           // MAP-41: matches, differs, not_sealed
    std::optional<generations::GenerationNumber> sealed_by(generations::SegmentNumber) const;   // MAP-29: none if not sealed
    void refresh_seals();                                                             // MAP-86
    const generations::Publication& publication() const;                              // MAP-30

    Trust trust() const;                                                              // MAP-41
    void record_boot();                                                               // MAP-44: by the holder of the unit's writer's lock
    Standing standing() const noexcept;                                               // MAP-45
    void mark_replaced();                                                             // MAP-43
    catalog::DatabaseId database() const noexcept;
    catalog::UnitId unit() const noexcept;                                            // MAP-52
};

enum class Access { read_only, read_write };
struct SpaceOptions { base::ByteCount segment_size; generations::Tier tier; };
```

## Tests required

- Every test of gyldan-generations, on segment files.
- Creating and opening again: a new unit has its first generation published
  and no boot recorded (MAP-34); segments are mapped only when
  first named, as MAP-85 shows; each refusal of MAP-70 is provoked and
  named, for a segment and for the root file (MAP-36).
- A file that the system will not open is reported as an I/O error, not as a
  refusal (MAP-71).
- Sizes: each size MAP-81 refuses, and a number that is taken, each refused
  with gyldan-generations' reason and with the number still free after a
  refused size; an allocation larger than the configured size gets a segment
  of its own (MAP-80); a segment file of the wrong length is refused by that
  name before it is mapped (MAP-82).
- A segment unmapped and mapped again at another address: a runtime pointer
  kept across it still names the same object, as the test of GEN-28 of
  gyldan-generations asks (MAP-13).
- A full disk, simulated by making the file's creation fail: the error comes
  from making the segment, and nothing is left (MAP-12, MAP-83).
- A segment creation that fails at the step that gives the file its name:
  the open is unchanged, the error is an I/O error, no file or leftover
  remains, the same open makes the segment on the next try, and it maps the
  segment when another open makes it instead (MAP-83).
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
  segment; a sealed segment whose contents are then damaged is reported. The
  power loss is simulated with a copy of the file that is brought up to date
  only when gyldan-files reports a range made durable (FILES-71 there).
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
- The kinds' own headers: a segment whose number, tier or size is damaged is
  refused as damaged though its common header checks; a boot record that
  fails its checksum is reported as not trusted (MAP-87).
- A segment made by one process and first named by a pointer in another is
  mapped there (MAP-15).
- A simulated restart: the state is reported as not trusted, and so is a
  root file with no boot recorded (MAP-41). The boot is recorded before a
  generation is visible (MAP-44).
- A rebuild under a reader: the reader is told the files were replaced. A
  segment that goes missing or changes after the mark is refused as
  replaced, files that carry the mark are refused on opening, and the mark
  is never cleared (MAP-45).
- A read-only open of a unit whose files are sound, missing, damaged, not
  trusted and replaced in turn: each is reported by its name, and no byte of
  any file is changed (MAP-61).
- Opens made again and again while another process replaces a unit's files:
  each is refused as replaced, reports the state as not trusted, or opens
  the complete new set, and none maps files of both sets (MAP-62).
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

## Deferred

Not in the first build. Each is an addition that can be made later without
undoing what is built first.

- **Tuning the configured segment size.** A segment is sealed at a
  publication (MAP-27), not at a size; what can be tuned is the size
  segments are made at. In the first build it is a parameter with a default.
  The right value follows from a target restart time and from how fast
  replay is, which is measured once there is something to measure.
- **Checking a sealed segment's checksum in the background.** In the first
  build it is checked when the segment is first used after a restart.

## Open decisions

1. **Which checksum a seal record holds of its segment's contents**
   (MAP-23). The options:
   - CRC-32C, as for the headers. It is cheap to take over a whole segment,
     and it finds damage, which is all MAP-41 asks of it;
   - SHA-256, which is what a dependency on a file that never changes would
     carry if the catalogue compares it with the seal (CAT-16 of
     gyldan-catalog);
   - both.

   It is settled with open decision 1 of gyldan-catalog, which says how the
   catalogue learns what a seal holds.

Open elsewhere, and referred to here:

- **Whether a segment space holds one tier or several** is open decision 3 of
  [gyldan-generations](../../gyldan-generations/dev-docs/REQUIREMENTS.md).
  MAP-53 and the interface follow what is decided there. That every unit
  has a root file of its own is not open (MAP-52).
- **A segment that exists at another size than is needed** is open decision 2
  of gyldan-generations. MAP-13, MAP-20 and MAP-28 follow what is decided
  there.
- **How a stored pointer finds its table** when one process has segment
  spaces of more than one kind is open decision 4 of gyldan-generations.
  MAP-17 follows what is decided there.
- **What a name is made from,** and so how the files a rebuild makes are
  named apart from the files they replace, is open decision 3 of
  [gyldan-catalog](../../gyldan-catalog/dev-docs/REQUIREMENTS.md). MAP-16,
  MAP-35 and MAP-62 follow what is decided there.
