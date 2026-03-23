This expanded specification is designed for an implementation agent (e.g., an LLM coder or systems architect) to build a production-grade, entropy-coded Global Quotient Maplet. It bridges the gap between high-level theory and low-level C++ bit-manipulation.
Deep Specification: Entropy-Coded Global Quotient Maplet (EC-GQM)
1. System Architecture & Rationale
The EC-GQM is a Succinct Routing Filter designed for Tiered LSM-trees (e.g., 8x growth, 64–96 runs). It aims to provide 

 (single I/O) lookup performance by mapping keys directly to their Run ID while maintaining a memory footprint of ~10–15 bits/key.
Design Principles:
Global Mapping: One structure covers all active levels (
 to 

).
Value Routing: Output is a 6-to-7-bit Run ID, not a boolean.
Entropy Optimal: Uses Huffman coding to compress the "Value" (Run ID) bits based on LSM level skew.
Cache-Locality: Data is partitioned into 1024-entry chunks to fit in L1/L2 cache.
2. Memory Layout (The 1024-Entry Chunk)
Each chunk represents a slice of the quotient space. It is a variable-length bit-stream encapsulated in a fixed-size or growable memory block.
Offset	Component	Type	Bit-Width	Description
0	Block Header	Struct	~256b	Metadata, Huffman bit-lengths, and surge map.
128	Occupancy Bitmap	Bit-vector	1024b	1 bit per slot in the quotient space.
1152	Remainder Array	Array	




Fixed-width fingerprints for 



 scanning.
Variable	Metadata Array	Array	


is_continuation (C) and is_shifted (S).
Variable	Checkpoint Index	Array	~128b	Offsets to the 
-th value in the Huffman stream.
Variable	Value Stream	Stream	




Concatenated Huffman codes for Run IDs.
3. Huffman Strategy: The "Prior & Surge" Model
To handle high-write ingestion without frequent re-encoding, the system uses a Hybrid Huffman Tree.
The Alphabet (
)
Historical Symbols (0–63): Sorted Runs existing at the last compaction.
Surge/Ghost Symbols (64–95): 32 reserved codes for new 
 flushes.
The Canonical Prior

 (Unified): Assigned 1-bit code (0) if it contains ~88% of data.



: Assigned 3–6 bit codes based on the 8x growth ratio.
Surge Slots: Equal-weighted ghosts assigned 8–10 bit codes at the bottom of the tree.
Surge Registry (Header)
A 32-entry uint8_t array in the header maps Surge_Symbol_ID to the Actual_Run_ID assigned during an 
 flush.
4. Algorithmic Logic (Implementation Detail)
A. The Get(Key) Operation
Hash Splitting: hash = H(key). Q = hash >> r_bits, R = hash & mask.
Global Occupancy: Check OccupancyBitmap[Q]. If 0, query terminates (Immediate Miss 
 route to 
).
Linear Probe:
Calculate Rank(OccupancyBitmap, Q) to find entry index.
Walk the Remainder Array and Metadata Array starting at the offset.
If Remainder[i] == R and Metadata[i].C == 0, a match is found.
Value Decoding:
Use Checkpoint Index to jump near the 
-th bit in the Value Stream.
Perform a Table-Driven Decode: Peek 12 bits, look up in a 4096-entry LUT, consume bits.
Output:
If Symbol < 64: Return Symbol.
If Symbol >= 64: Return SurgeRegistry[Symbol - 64].
B. The Insert(Key, RunID) Operation
Shift Logic: Locate the insertion point in the 1024-entry block. Use memmove-style bit-shifting to push the existing stream.
Surge Check: If RunID is not in the Huffman tree:
Check the Surge Registry. If the ID exists, use that Surge Code.
If new, assign a new Surge_Symbol_ID from the 32 available slots.
Write: Encode the new entry (Meta + Remainder + Huffman Code).
5. Performance Optimizations for C++ (-O3)
Table-Driven Huffman Decoder
Instead of walking a tree bit-by-bit, use a Lookup Table (LUT):
cpp
struct HuffmanEntry {
    uint8_t value;  // The decoded Run ID
    uint8_t length; // The number of bits consumed
};
// LUT is generated per-level or per-block during compaction
HuffmanEntry lut[4096]; 
Use code with caution.

SIMD Remainder Scanning
Since remainders are fixed-width (e.g., 4 or 8 bits), use AVX-512 to compare 64 remainders against the target 
 in a single instruction cycle.
6. Information-Theoretic Footprint
Component	Bits/Key (est.)	Note
Occupancy	0.66–1.25	Amortized by load factor (Target 

).
Metadata	2.0	Continuation and Shifted bits.
Remainder	4.0	Provides ~2.5% effective collision rate with 
.
Value (V)	2.2–4.1	Huffman compressed (Prior vs. Skewed).
Overhead	0.5	Huffman Header + Checkpoints.
Total	~9.5 – 12.0	Result: Perfect Routing (

) at Bloom-scale RAM.
7. Data Evolution & Compaction
Streaming Merge: During compaction, 1024-entry blocks are merged linearly. Huffman trees are recalculated only at this stage to "promote" Surge IDs into the Historical Alphabet.
Resize Policy: If a 1024-block bit-stream exceeds its physical memory allocation (e.g., 2KB), the block splits (Quotient Space Partitioning).
Implementation Note: To ensure 



 Rank operations, the Occupancy Bitmap should be processed using __builtin_popcountll on 64-bit word boundaries.
Next Steps for Implementation Agent:
Implement a Bitstream Wrapper for variable-length reads/writes.
Construct the Canonical Huffman Generator from a frequency array.
Scaffolding for 1024-entry block shifting logic.
Would you like the C++ header file template for the EC_GQM_Block class to begin the implementation phase?

See also: `docs/trlmap_compression_plan.md` for the current compression plan (Huffman for values, S-bit elimination).