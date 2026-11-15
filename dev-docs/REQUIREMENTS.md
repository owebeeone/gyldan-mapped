# gyldan-mapped: requirements

Status: 16 November 2026. Requirements, with proposed interfaces. A signature
marked *proposed* is a starting point for review, not a decision.

## Purpose

gyldan-mapped is the segment space that several processes share. It keeps
each segment in a file, maps those files into every process that opens the
database, and gives gyldan-generations what it needs to run on them: where
each segment is, how much of it exists, and the one word that says which
generation is current.

It holds no data structure and no generation logic. It is segment files.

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
  gyldan-generations. Every test gyldan-generations runs on heap segments is
  run again here on segment files.
- **MAP-3.** It makes no operating-system call of its own. Files, mapping and
  locks come from gyldan-files.
- **MAP-4.** It works on macOS, Linux and Windows.

### Segment files

- **MAP-10.** A segment is one file. It starts with the common header of
  gyldan-catalog, with the kind `segment`, followed by the segment's own
  header.
- **MAP-11.** The segment's own header holds its number, its tier, its size,
  and its seal.
- **MAP-12.** A segment's file is made whole, at a fixed size, and is never
  moved or resized.
- **MAP-13.** A segment's number, tier and size are fixed for its life.
- **MAP-14.** Segment numbers belong to one open of a database. The same
  database can be opened more than once in a process, each open with its own
  mappings.
- **MAP-15.** A segment that a pointer names and this open has not mapped is
  mapped then, if the database has it.
- **MAP-16.** Segment files are created through gyldan-catalog, so a segment
  never exists under its name half written, and two creators of one segment
  cannot both succeed.

### From an address to its segment

- **MAP-17.** It supplies the table gyldan-generations uses to find the
  segment that holds a given address. There is one for the whole process. It
  has one entry for each fixed-size slice of the address space, so a lookup
  is a shift and a load, with no lock and no search.
- **MAP-18.** Mapping a segment enters its whole reserved range in the table.
  Unmapping it clears those entries.
- **MAP-19.** The table itself is address space reserved through gyldan-files
  and uses memory only for the slices that hold segments.

### Sealing

- **MAP-20.** The next segment's file is made before it is needed, so that no
  commit waits for a file to be made.
- **MAP-21.** A segment is sealed in this order:
  1. its contents are made durable;
  2. a seal record is written in the segment's own header;
  3. the file is made durable again.
- **MAP-22.** The seal record is in the header at the front of the file.
  Nothing is written after the contents to mark the end.
- **MAP-23.** The seal record holds a mark that the segment is sealed, the
  length of its contents, a checksum of its contents, and a checksum of the
  record itself.
- **MAP-24.** A seal record that fails its own checksum means the segment is
  not sealed. A power loss during sealing therefore leaves an unsealed
  segment, never a wrongly sealed one.
- **MAP-25.** A sealed segment is mapped read-only by every process,
  including the writer. A stray write faults at once.
- **MAP-26.** Sealing does not hold up commits. The next segment is already
  being written, and a segment whose seal is not yet durable is simply
  unsealed until it is.

### What is current

- **MAP-30.** The word that names the current generation is kept in a file
  that is never closed for good or made read-only, and is mapped by every
  process that opens the database.
- **MAP-31.** That file also records what the mapped state depends on being
  true: the byte order it was written in, the boot of the system it was last
  written in, and whether it has been replaced.
- **MAP-32.** A database written in the other byte order is refused, by name.

### Trust

- **MAP-40.** Segment files are not made durable at each commit. The journal
  is. Within one boot of the system every process sees what any process
  wrote, synced or not; after a power loss any page that was not synced may
  be lost.
- **MAP-41.** A sealed segment is trusted by its seal: after a restart of the
  system it is used as it is if its contents match the checksum in its seal
  record. The unsealed segment and the root file are trusted only if they
  were last written in the boot running now; the writer records that boot
  when it first publishes. What is not trusted is reported, and gyldan-shared
  rebuilds it.
- **MAP-42.** The source of the current boot is a collaborator, so a test can
  simulate a restart.
- **MAP-43.** When a database's files are replaced by a rebuild, the old root
  file is marked as replaced first. A process that still has the old files
  mapped learns of it at its next look at what is current and is told to open
  the database again. It is never moved onto the new files in place.

### Tiers

- **MAP-50.** Each segment records its tier. The tier of a segment is given to
  gyldan-generations with the segment, which enforces the rule about tiers.
- **MAP-51.** Segments of several tiers can be open together in one open of a
  database.

### Access

- **MAP-60.** A process that only reads maps every segment file read-only.

### Refusals

- **MAP-70.** Each way a database or a segment can be refused has a name:
  missing; already there; not a segment; a segment of another kind; a format
  this code does not know; the other byte order; damaged; a segment of
  another database; a segment whose header gives another number; last written
  in another boot; replaced.

## Interface (proposed)

Namespace `gyldan::mapped`.

```cpp
struct SealRecord { base::ByteCount contents; Checksum checksum; };

struct SegmentHeader {                 // the segment's own part, after the common header
    generations::SegmentNumber number;
    generations::Tier tier;
    base::ByteCount size;
    std::optional<SealRecord> seal;    // MAP-22, MAP-23
};

enum class Refusal {
    missing, already_exists, not_a_segment, other_kind, unsupported_format, other_byte_order,
    damaged, foreign_database, wrong_segment_number, other_boot, replaced,
};
class DatabaseRefused : public std::runtime_error {
public:
    Refusal refusal() const noexcept;
};

enum class Trust { this_boot, not_trusted };

template<files::Folder Folder, files::BootSource Boot = files::SystemBoot>
class SegmentFiles {                   // meets generations::WritableSpace and DatabaseSpace
public:
    static SegmentFiles create(catalog::Catalog<Folder>&, catalog::DatabaseId, SpaceOptions);
    static SegmentFiles open(catalog::Catalog<Folder>&, const catalog::DatabaseFiles&, Access);

    generations::SegmentView view(generations::SegmentNumber) const;                  // MAP-15
    generations::SegmentView create_segment(generations::SegmentNumber, base::ByteCount size);
    generations::SegmentView seal_segment(generations::SegmentNumber);                // MAP-21
    SealCheck check_seal(generations::SegmentNumber) const;                           // MAP-41: matches, differs, not_sealed
    const generations::Publication& publication() const;                              // MAP-30

    Trust trust() const;                                                              // MAP-41
    void record_boot();                                                               // by the writer
    void mark_replaced();                                                             // MAP-43
    catalog::DatabaseId database() const noexcept;
};

enum class Access { read_only, read_write };
struct SpaceOptions { base::ByteCount segment_size; generations::Tier tier; };
```

## Tests required

- Every test of gyldan-generations, on segment files.
- Creating and opening again; segments mapped only when first named; each
  refusal of MAP-70 provoked and named.
- Real processes:
  - readers in other processes following a writer, each generation whole;
  - a writer killed at every point of a commit, and what the next opener
    finds;
  - several processes creating the same database at once, one succeeding.
- Sealing: a power loss simulated at each step of MAP-21 leaves an unsealed
  segment; a sealed segment whose contents are then damaged is reported.
- A segment made by one process and first named by a pointer in another is
  mapped there (MAP-15).
- A simulated restart: the state is reported as not trusted.
- A rebuild under a reader: the reader is told the files were replaced.
- A write through a read-only mapping faults.

## Out of scope

- Generations, snapshots, allocation and pointers:
  [gyldan-generations](../../gyldan-generations/dev-docs/REQUIREMENTS.md).
- Rebuilding a database's files from its journals:
  [gyldan-shared](../../gyldan-shared/dev-docs/REQUIREMENTS.md).
- Reclaiming space.

## Deferred

Not in the first build. Each is an addition that can be made later without
undoing what is built first.

- **Tuning the size at which a segment is sealed.** In the first build it is
  a parameter with a default. The right value follows from a target restart
  time and from how fast replay is, which is measured once there is
  something to measure.
- **Checking a sealed segment's checksum in the background.** In the first
  build it is checked when the segment is first used after a restart.

## Open decisions

None.
