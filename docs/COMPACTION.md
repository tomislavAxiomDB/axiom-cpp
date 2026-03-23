# Compaction workflow – implemented pieces

This document describes what is implemented so far to support compaction: run format, reader, and test. Compaction will consume one or more runs and produce new SST(s) in the same format.

---

## 1. Run stream format (KV stream on disk)

- **Logical stream:** A run is a contiguous byte stream of key-value pairs, no record boundaries.
- **Encoding per entry:**
  - Varint: key length (bytes)
  - Key bytes (length given above)
  - Varint: value length (bytes)
  - Value bytes (length given above)
- **End of run:** A key-length varint of `0` is a termination marker (no key/value bytes after it). The reader treats this as end-of-stream.

---

## 2. Page layout (all SST pages)

- **Page size:** 4096 bytes.
- **Header:** Every page reserves a **2-byte header** at the start. The run reader does **not** use vpmeta for layout: it skips 2 bytes at the start of **every** page and treats the rest as payload (4094 bytes per page).
- **Valid pages (vpmeta):** The flush path sets a “valid page” bit for pages where the first key in the page is written (used for get/index logic: separators, offset in page, etc.). The **run reader ignores vpmeta for layout**; it only needs it to open (file exists). Continuation pages also reserve the 2-byte header; the reader skips it on all pages.

---

## 3. Files per run

- **SSTs:** One or more `.sst` files, in order. The run’s logical stream is the concatenation of each file’s payload (after skipping 2 bytes per page in the reader).
- **vpmeta:** One `.vpmeta` file per bucket (run): bitmap, 1 bit per page, 8 pages per byte. Used by get/index logic; run reader does not use it to decide how to interpret page bytes.

---

## 4. SortedRunReader

- **Purpose:** Read a single sorted run (one or more SSTs) as a stream of KVs in key order.
- **API:**
  - `Open(sst_paths, vpmeta_path)` – `sst_paths` in order; vpmeta path required for open but not used for stream layout.
  - `Next(key, value)` – Fills `key` and `value` with the next pair; returns `true` if a pair was read, `false` on end-of-run or error.
  - `LastKeySpannedPages()` / `LastValueSpannedPages()` – Whether the last returned key/value crossed page boundaries (refill occurred).
- **Implementation details:**
  - Reads in page chunks (e.g. 4 pages at a time), O_DIRECT-aligned.
  - For **every** page: skip first 2 bytes, append remaining 4094 bytes to the logical stream buffer.
  - Parses varints with refill when the varint spans a buffer boundary; copies key/value in chunks when they span boundaries.
  - `LogicalToFileOffset(logical_offset)` maps logical stream position to file byte offset using the same rule: every page has payload at `page_index * 4096 + 2`, length 4094.

---

## 5. Test: `--test-sorted-run-reader`

- **What it does:** Inserts KVs (with optional WAL/memtables), force-flushes to SST(s), then reads the run with `SortedRunReader` and checks every KV against a reference.
- **Reference:** For each key, keep the value with the maximum sequence number; then sort by key. The reader must return exactly this sequence.
- **Example:**
  ```bash
  ./axiom-cpp --test-sorted-run-reader --clear-data --num-insertions 50000 \
    --min-key-len 24 --max-key-len 1000 --min-value-len 128 --max-value-len 6000
  ```
- **Options:** `--clear-data`, `--seed`, `--num-insertions`, `--min-key-len`, `--max-key-len`, `--min-value-len`, `--max-value-len`, `--log-entries`, `--dump-mismatch-hex`.

---

## 6. What compaction will build on

- **Input:** One or more runs (each run = ordered list of SST paths + vpmeta path). Each run is read via a `SortedRunReader` and yields a sorted KV stream.
- **Output:** New SST(s) and vpmeta in the same format (same page layout: 2-byte header per page; same KV encoding).
- **Merge:** Compaction will drive multiple `SortedRunReader`s (or a single one for rewrite), merge by key, apply retention (e.g. keep latest seq), and write the merged stream using the same flush/format rules so that the result is again readable by `SortedRunReader` and consistent with get logic (vpmeta valid bits, etc.).

---

## 7. Recovery plan (after crash or stop during compaction)

*Compaction can be implemented and tested without implementing recovery. This section records the recovery design so we don’t forget it. Recovery logic can be added later.*

During compaction we may free input SSTs incrementally (once an output SST is finalized and covers those inputs). If the process stops or crashes, we can be left with: partial output run (some SSTs finalized, maybe one open); some input runs partially freed (some SSTs unlinked, some still on disk). We do **not** rely on a progress log. On recovery we infer a safe truncation point and trim the result run, then resume.

**Recovery steps:**

1. **Source “starts”**  
   For each source run, some of its SSTs may already be unlinked. The “start” for that run is the **first key of the lowest (first) SST that still exists** in that run. So we have one key per source run: the minimum key in the first remaining SST.

2. **Cutoff key K**  
   Walk the **result** run forward (SST by SST, KV by KV). Find the **highest key K** in the result such that **K &lt; min(all source run starts)**. Keep all result data with key ≤ K; drop everything after that.

3. **Finding the truncation point**  
   While walking the result forward, record the **position** of the first KV with key ≥ min(source starts)—i.e. the first KV we will drop. That gives us: which result SST, and where (at a KV boundary) to truncate. Drop entirely any result SSTs that lie entirely after that point. For the result SST that contains K, truncate at that KV boundary (so the last KV we keep is K). Truncation is at KV granularity; the last kept page may be only partially filled.

4. **Resume write point**  
   That partial page at the truncation point is the page we **continue writing into** when we resume compaction. New KVs are appended there until the page is full, then we write new pages as usual.

5. **vpmeta and csmeta**  
   We know the result run’s **page index** from which we truncated onward. For the result run, drop the **tail** of vpmeta and csmeta: remove all entries for pages at or after that index. (Same idea for any other per-page or per-chunk metadata for the result run; trim from that page onward.)

6. **Resume compaction**  
   After truncation we have: result run with keys ≤ K (and valid vpmeta/csmeta only for those pages); source runs with their remaining SSTs (each run’s “start” is as in step 1). Resume the k-way merge from the key range above K, reading from the remaining source runs and appending to the result run (into the partial page, then new pages). No need to re-output keys ≤ K.

**Summary:** No progress log. On recovery, compute source run starts from what’s left on disk; find K in the result; truncate result (and result metadata) at K; resume merge from the partial page onward.

---

## 8. How flush does k-way merge

- **Input:** One iterator per memtable (btree begin/end over each memtable's secondary buffer).
- **Loop:** (1) Linear scan over all iterators to find the **minimum key** among current positions; skip exhausted (iterator == end). (2) **Dedup:** among all iterators with that key, pick the one with **highest sequence number**; that gives the winning (key, value). (3) Build a single **kv_buf**: `[varint key_len][key][varint value_len][value]` (EncodeVarint + memcpy). (4) **Page logic:** first key in a page → write 2-byte offset in page header; set valid-page bit; compute separator from last_key to key, push to separator_acc / chunk logic (chunk_num_pages, zstd compress, ChunkEntry, etc.). (5) Copy kv_buf into the aligned **output_buffer** (respecting page boundaries: rem_in_page = 4096 - (last_byte_pos % 4096), copy in chunks; when we cross a page, `last_byte_pos += 2` for the next page header). (6) When **pages_written == pages_before_flush**: write buffer to sst, bitpack valid pages into output_valid_pages, reset ovp_acc / last_byte_pos / pages_written, total_pages_written += pages_before_flush. (7) When **total_pages_written == 16384**: finish current SST (write remaining chunk entries to bmeta, fsync sst/bmeta, trl_map TakeSstableSegment + write .trl, close sst), open next .sst, reset total_pages_written and related state. (8) **Advance** all iterators that had the winning key (++iterator for each where current_key == min_key).
- **After loop:** Write remaining pages (actual_pages from last_byte_pos), final chunk, pack final vpmeta bytes; fsync sst/bmeta; write vpmeta, csmeta; build BucketMetadata (bucket_id, bucket_number, valid_pages_bitmap, sstable_ids, chunks, chunk_separators) and return.

---

## 9. Implementation plan for CompactRuns

**Goal:** Implement `CompactRuns` so that it k-way merges one or more runs (from `input_bucket_ids`) into a single new run (`output_bucket_id`), writing the same format as flush (SSTs, vpmeta, bmeta, csmeta, optional .trl and trl_map), and returns `BucketMetadata` for the new run.

### 9.1 Input discovery and reader setup

- Validate: `data_directory` usable, `input_bucket_ids` non-empty, `output_bucket_id` distinct (or allow same for rewrite), `pages_before_flush` / `chunk_num_pages` satisfy same constraints as flush (power of 2, divisible by 8, divide 16384, etc.).
- For each `input_bucket_id`: discover SSTs under `data_directory` by scanning for files matching `bucket_id-*.sst` (same pattern as main.cpp: filename `{bucket_id}-{hex_id}.sst`, parse hex_id, collect `(id, path)`), sort by id, build `sst_paths`; set `vpmeta_path = data_directory + "/" + bucket_id + ".vpmeta"`. Skip or error if vpmeta or any sst is missing.
- Open one `SortedRunReader` per input run: `Open(sst_paths, vpmeta_path)`. Prime each with `Next(key, value)` and store the current (key, value) and a "has_current" flag (false when `Next` returns false). This gives the same "cursor per run" structure as the test (RunCursor).

### 9.2 Output setup (mirror flush)

- Create output paths for `output_bucket_id`: first SST `bucket_id-0000.sst`, bmeta, csmeta (same names as flush). Open first .sst with O_DIRECT, bmeta/csmeta append. Allocate aligned output buffer of size `4096 * pages_before_flush`. Initialize: `last_byte_pos = 2` (first page header reserved), `pages_written = 0`, `total_pages_written = 0`, ovp_acc, separator_acc, chunk_objects, chunk_seps, chunk_start_page, sstable_id = 0, last_key empty, etc. Extract bucket number from output_bucket_id for metadata.

### 9.3 K-way merge loop

- **Min key:** Over all runs with `has_current`, find the run index `min_idx` with the smallest `key` (lexicographic). If none (all exhausted), break.
- **Dedup:** The SST stream does not encode sequence numbers. When the same key appears from multiple runs, choose one (e.g. **first** run that had that key, i.e. `min_idx`; or later, if we add seq to value format, keep max-seq). So winner = (key, value) from `min_idx`.
- **Build kv_buf:** Same as flush: `kv_size = VarintSize(key.len) + key.len + VarintSize(value.len) + value.len`; EncodeVarint for key length, memcpy key, EncodeVarint for value length, memcpy value.
- **Page/valid/separator/chunk logic:** Reuse the same structure as flush: if first key in page, write 2-byte offset in header, set ovp_acc[pages_written] = 1, compute separator from last_key to key, push to separator_acc / chunk logic (num_seps, chunk_num_pages, zstd compress, ChunkEntry, chunk_seps). Then copy kv_buf into output_buffer in page-sized chunks (rem_in_page, to_copy, last_byte_pos += to_copy; when page boundary crossed, `last_byte_pos += 2` for next page header; pages_written when we fill a page).
- **Buffer full:** When `pages_written == pages_before_flush`: write buffer to sst, pack vpmeta bytes into output_valid_pages, reset ovp_acc, last_byte_pos, pages_written, total_pages_written += pages_before_flush.
- **SST full:** When `total_pages_written == 16384`: write any pending chunk entries to bmeta, fsync sst and bmeta, optionally trl_map TakeSstableSegment and write .trl for current segment, close sst, open next `bucket_id-{next_id}.sst`, reset total_pages_written and related state (last_key, etc.).
- **Advance readers:** For every run index `i` where `has_current` and `key == min_key`, call `Next(key, value)`; set `has_current = reader->Next(key, value)` (and update stored key/value). Optionally: when `has_current` becomes false, that run is exhausted; can free that run's input SSTs + vpmeta now (incremental free) or defer to end.

### 9.4 After merge loop

- **Remaining pages and final chunk:** Same as flush: compute actual_pages from last_byte_pos; if there is a final chunk (separator_acc / compressed_chunks), create final ChunkEntry and write to bmeta. Pack remaining valid-page bits into output_valid_pages. Write remaining buffer bytes to sst (only up to actual_pages * 4096 if needed), fsync sst and bmeta.
- **trl_map:** If non-null, TakeSstableSegment for current segment, compress, write .trl, fsync.
- **Metadata files:** Write vpmeta (output_valid_pages), csmeta (chunk_seps serialized with varint length per separator). Close all fds.
- **BucketMetadata:** Set bucket_id = output_bucket_id, bucket_number, valid_pages_bitmap = output_valid_pages, sstable_ids = list of sstable ids created, chunks = chunk_objects, chunk_separators = chunk_seps. Return metadata.
- **Optional:** If trl_map is non-null, update it so the bucket points at the new run (same as flush does for new buckets).

### 9.5 Incremental free (defer or implement)

- When a run's reader is exhausted: can unlink that run's .sst files and .vpmeta after ensuring output has been flushed (e.g. after the next buffer write or at least once per exhausted run). For first version, can skip and free all input runs' files only after compaction completes successfully.

### 9.6 Order of work (suggested)

1. Implement 9.1 (discovery + open readers + prime).  
2. Implement 9.2 (output files + buffer init).  
3. Implement 9.3 merge loop with min-key, dedup (first-wins), kv_buf, and **only** the minimal page logic: copy into buffer, advance last_byte_pos (with 2-byte header on new page), no separators/chunks yet (or stub). Get buffer-full and sst-full handling (write, open next sst). Advance readers.  
4. Add full page/valid/separator/chunk logic from flush (2-byte header, ovp_acc, separator_acc, ChunkEntry, bmeta writes at 16384 pages and at end).  
5. Implement 9.4 (final pages, vpmeta, csmeta, BucketMetadata).  
6. Add trl_map and .trl writing if needed.  
7. Add incremental free (optional) or batch free at end.

---

## 10. Summary table

| Component        | Role |
|-----------------|------|
| Flush           | Writes memtable → SST(s) + vpmeta; KV stream format; 2-byte header on every page; sets valid bits for get logic. |
| SortedRunReader | Reads one run (multi-SST); skips 2-byte header on **all** pages; produces sorted KV stream via `Next()`. |
| vpmeta          | Used by get/index logic; run reader does **not** use it for page layout. |
| Test            | Validates flush + reader round-trip (reference = max-seq per key, sorted). |
