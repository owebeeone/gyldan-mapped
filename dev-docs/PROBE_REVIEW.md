# MacBook mapped probe reuse

Inspected read-only at
`zt-macbook:/Volumes/projects/limbo/gyldan-wz/gyldan-mapped/scratch/probe-src`.
No scratch directory was copied into this workspace or into GCI bundles.

`prop4` contributes the direct 4 MiB/48-bit address-table mechanism, stable
descriptors, per-open segment-number indexing and aligned-mapping tests.
`prop8` contributes independent-open behavior, control/publication ideas,
boot/replacement notification and reader/writer/abrupt-exit test scenarios.
These mechanisms were adapted to current semantic types and public providers.

The new implementation replaces incremental file growth with fixed-capacity
preparation, segment-zero control with a separate Catalog root, private names
and headers with Catalog's immutable envelope, and host-order markers with
canonical fields. It implements exact-extent CRC-32C sealing, first-use
admission, explicit readiness and retained snapshot behavior. Automatic stale
staging cleanup is deliberately removed: only Shared-authorized Catalog
leftovers may be removed.

Old pointers/allocators are not duplicated; those belong to generations.
Probe platform support files and several old test dependencies are absent
from the supplied subset. Existing gyldan-files services replace that old
infrastructure, with no native API imported into mapped. Historical README
platform claims were not treated as current validation evidence.
