# Out-of-bounds read in `repack_get_order_by` (lib/repack.c:976)

Found by `fuzz_indexdef` in about a minute from the shipped seeds. Input file:
`oob-get_order_by-dollar-quoted-commas`, the tail of
`CREATE INDEX fz_idx ON fz.t ((a), (b || $$ ...,,,, ... $$)) WHERE b <> $$...$$`.

    ERROR: AddressSanitizer: heap-buffer-overflow ... READ of size 4
        #0 repack_get_order_by /mayhem/lib/repack.c:976:15     (opfamily = indexRel->rd_opfamily[nattr])

**Cause.** `repack_get_order_by` walks the column list of the `pg_get_indexdef()` text with
`skip_until(index, next, ',')`. That splitter does not know dollar-quoted constants (`$$...$$`),
so commas inside a string literal in an index expression are taken as column separators. `nattr`
then runs past the index's real key-column count, and `indexRel->rd_opfamily[nattr]`,
`rd_opcintype[nattr]` and `TupleDescAttr(..., nattr)` are read out of bounds.

**Reproducing.** The read stays inside PostgreSQL's memory-context block most of the time, so ASan
only reports it when the relcache's `rd_opfamily` array sits at the end of a malloc'd block. A
single replay of the file in a fresh process (`fuzz_indexdef-standalone <file>`) usually does NOT
report it; fuzzing from the seeds reproduces it within a minute or two. The logic error itself is
deterministic: any expression index whose definition contains a comma inside a `$$` constant.

**Impact.** Any user who can create an index on a table, then runs the pg_repack client on it
(the client calls `repack.get_order_by()` for each index) makes the backend read out of bounds and
build a wrong ORDER BY / operator name, or crash.

**Fix.** Stop the loop at `indexRel->rd_index->indnkeyatts` (error out if the text has more
columns), and make `skip_const`/`skip_until` skip `$tag$...$tag$` constants.
