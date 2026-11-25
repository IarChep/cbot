// "memory" storage under shards: one SQLite :memory: connection on shard 0, reached from the others.
export module cbot.storage.providers.shard_sql;
import std;
import cbot.storage;
import cbot.storage.database;

export namespace cbot::storage {

// The database of shard 0 (open_storage("memory") there) as another shard of the same runtime
// sees it: the same KV store (the sharded memory store) and its SQL, run on shard 0 with on_shard,
// transactions included (the body runs here, its statements on shard 0). Keep shard 0's database
// alive until every shard has stopped: the SQL store must be destroyed after the shards' loops.
database shard_view(const database& on_shard0);

}  // namespace cbot::storage
