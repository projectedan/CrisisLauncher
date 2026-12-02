# Archived experiments — outside the reference build

These source-only patches preserve unfinished work; no generated game code or
captures are included. Both passed `git apply --check` after removal.

| Patch | Evidence | Status |
|---|---|---|
| `vu1_const_cache.patch` | Static proof of invariant matrix operands | Not verified or benchmarked |
| `gs_bulk_seed.patch` | 117 reader comparisons and full synthetic surfaces matched; about 5x faster reads | No live/captured-render integration comparison |

Apply only in a separate experiment checkout with a comparison baseline. The
bulk patch restores its standalone tests at their original tool paths.

Other rejected trials remain in ignored historical logs: upload deduplication,
clean operands, event-skipping waits and temporary phase instrumentation.
The failed larger-queue switch was removed. The reference uses the original
16 jobs / 64MiB queued-payload bounds with tested backpressure.
