# TRLMap compression plan

Planned and in-scope compression improvements for the TRLMap, without sacrificing FPR (lookahead/remainder bits stay as-is).

## 1. Huffman coding for values (run/bucket ID)

- **What:** Encode the value (run ID / bucket ID) field with Huffman (or similar entropy coding) instead of fixed width.
- **Why:** Value distribution is skewed—e.g. one run (e.g. oldest level) often dominates; Huffman gives shorter codes for frequent run IDs.
- **Scope:** Global encoding (one table per TRLMap or per snapshot); no per-chunk run dictionary (chunks are mutable and any run can appear in any chunk).
- **Benefit:** ~1–2+ bits per entry when distribution is flat (top tiers only); larger savings when a single run dominates (e.g. full tree including deepest level).
- **Details:** See `trlmap_huffman_primer.md` for EC-GQM layout, prior/surge model, and table-driven decode. Simulator: `tools/huffman_sim.py`.

## 2. Eliminate the S (lookahead_consumed) bit

- **What:** Stop storing the lookahead_consumed (S) bit per entry; derive it at query time instead.
- **Idea:** After a split, the chunk (or world) has “consumed” one more lookahead bit. New entries (inserted after the split) don’t need that bit stripped. Only entries whose **run ID** is in the “pre-split, not yet compacted” set need lookahead stripped when comparing. So S = f(run_id, split/compaction state).
- **Why:** Saves 1 bit per entry of metadata with no FPR change (same comparison, computed from value + global state).
- **Requirements:** A clear, cheap rule: “consumed = true iff run_id is in set X” where X is defined by split/compaction; no case where two entries with the same run_id need different S; chunk splits and compactions keep that global state correct.

---

*Other options considered but not in scope for now: per-chunk run dictionary (mutable chunks, any run in any chunk); XOR-ing lookahead with value (same trade as shrinking lookahead, hurts FPR); Elias–Fano on the whole stream (EF is for monotone position sets, not general bitstrings).*
