#include "snapshot_namespace_engine.h"
// Compile the exact shared workload and model with only the mount owner changed.
// No measurement loops, phase ordering, model checks or engine settings differ.
#define SnapshotEngine SnapshotNamespaceEngine
#include "snapshot_reads.cpp"
#undef SnapshotEngine
