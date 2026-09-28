#!/usr/bin/env python3
"""Exact source overlay for a future adapter-only build; no historical edits."""
import hashlib

BASE_SHA256 = '9be57fef4f7d01e25c29eda4afe839eb73f1d4e6ce8b70c2b44b98922afe34db'


def replace_one(text, old, new):
    if text.count(old) != 1:
        raise ValueError('qualified Rocks source changed: ' + old[:80])
    return text.replace(old, new)


def transform(source):
    if hashlib.sha256(source.encode()).hexdigest() != BASE_SHA256:
        raise ValueError('qualified Rocks adapter hash mismatch')
    source = replace_one(source, 'void PrintMemoryProperties(rocksdb::DB *db, const char *phase) {', '''// Explicitly preserve the one-shard microcache default; capacity-study
// configurations choose larger shard counts without retuning other options.
int MicrocacheShardBits(const utils::Properties &props) {
  const std::string value = props.GetProperty("rocksdb.cache_shard_bits", "0");
  unsigned bits = 0;
  if (value.empty()) {
    throw utils::Exception("rocksdb.cache_shard_bits must be decimal 0..19");
  }
  for (const char digit : value) {
    if (digit < '0' || digit > '9' || bits > 19) {
      throw utils::Exception("rocksdb.cache_shard_bits must be decimal 0..19");
    }
    bits = bits * 10 + static_cast<unsigned>(digit - '0');
  }
  if (bits > 19) {
    throw utils::Exception("rocksdb.cache_shard_bits must be decimal 0..19");
  }
  return static_cast<int>(bits);
}

void PrintMemoryProperties(rocksdb::DB *db, const char *phase) {''')
    source = replace_one(source, '    (void)MicrocacheCapacity(props);',
                         '    (void)MicrocacheCapacity(props);\n    (void)MicrocacheShardBits(props);')
    source = replace_one(source, '''        // One shard: the 512 KiB default shard-size heuristic is not a cache
        // capacity floor. Full charging includes cache-entry bookkeeping.''',
                         '''        // One shard by default; larger-cache trials choose explicit sharding.
        // Full charging includes cache-entry bookkeeping.''')
    source = replace_one(source, '        const size_t capacity = MicrocacheCapacity(props);',
                         '        const size_t capacity = MicrocacheCapacity(props);\n'
                         '        const int shard_bits = MicrocacheShardBits(props);')
    source = replace_one(source, '            capacity, 0, false, 0.5, nullptr, rocksdb::kDefaultToAdaptiveMutex,',
                         '            capacity, shard_bits, false, 0.5, nullptr, rocksdb::kDefaultToAdaptiveMutex,')
    source = replace_one(source, '                  << " num_shard_bits=0 shards=1 strict_capacity_limit=0"',
                         '''                  << " num_shard_bits=" << MicrocacheShardBits(props)
                  << " shards=" << (1u << MicrocacheShardBits(props))
                  << " strict_capacity_limit=0"''')
    return source
