// In-process KV store (spec E.4: a partition per shard). The implementation lives in memory.cpp:
// GCC 16 cannot read back an interface holding these coroutines ("Bad file data").
export module cbot.storage.providers.memory;
import std;
import cbot.core;
import cbot.storage;

export namespace cbot::storage {
// In-process map; nothing survives a restart. One partition per shard of the calling thread's
// runtime (1 outside shards::run): a key lives in the partition of shard_of(hint), or of its hash
// without a hint, and only that shard's thread touches it; other shards reach it with on_shard.
std::unique_ptr<kv_store> make_memory_kv(std::size_t partitions = shard_count());
// Tests: operations each partition has served.
std::vector<std::size_t> memory_partition_ops(const kv_store& kv);
}  // namespace cbot::storage
