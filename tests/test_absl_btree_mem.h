#ifndef TEST_ABSL_BTREE_MEM_H
#define TEST_ABSL_BTREE_MEM_H

// Measures VmRSS (/proc/self/status) and glibc mallinfo2 uordblks before/after filling an
// absl::btree_map<uint64_t,uint64_t> with sequential keys and random values. Optional
// `--num-deletions`: a permuted list of every key id in [0, num_insertions) is built and shuffled
// **before** the first memory snapshot so insert vs delete deltas are not confounded by allocating
// that table after the post-insert measurement; then the first M ids in that order are erased
// (each key at most once).
[[nodiscard]] int RunAbseilBtreeMemTest(int argc, char** argv);

#endif  // TEST_ABSL_BTREE_MEM_H
