-- One-time move of a SQLite bot database from the single cbot_kv table (phase 3 and early phase 4)
-- to the library's collections (storage spec 5.1). Run it once, with the bot stopped, on a copy
-- first:
--   cp cbot.db cbot.db.bak && sqlite3 cbot.db < lib/tools/migrate_cbot_kv.sql
-- Old keys and where their rows go (values are kept as they are: the same JSON):
--   fsm:<chat>:<user>     -> cbot_fsm        key <chat>\x1f<user>
--   btn:<hex>             -> cbot_buttons    key <hex>
--   job:<id>              -> cbot_jobs       key <id>
--   user:<id>:<type>      -> cbot_user_data  key <type>\x1f<id>, the value in column "text"
--   chat:<id>:<type>      -> cbot_chat_data  key <type>\x1f<id>, the value in column "text"
--   anything else         -> cbot_kv         (the facade's c.db().get/set), with a version column
-- Every moved row gets version 1 (0 means "absent" to compare_and_set). expires_at is kept, in unix
-- milliseconds (a value that looks like seconds is converted). The tables are created as the library
-- creates them; tables that already exist are filled, not replaced (a key already there wins).
-- Statements are separated by ";" at a line end (lib/tests/test_migrate_kv.cpp runs them one by one).

BEGIN;

ALTER TABLE cbot_kv RENAME TO cbot_kv_legacy;

CREATE TABLE IF NOT EXISTS "cbot_kv"("key" TEXT PRIMARY KEY, "value" TEXT NOT NULL, "expires_at" INTEGER, "version" INTEGER NOT NULL);
CREATE TABLE IF NOT EXISTS "cbot_fsm"("key" TEXT PRIMARY KEY, "value" TEXT NOT NULL, "expires_at" INTEGER, "version" INTEGER NOT NULL);
CREATE TABLE IF NOT EXISTS "cbot_user_data"("key" TEXT PRIMARY KEY, "text" TEXT NOT NULL, "expires_at" INTEGER, "version" INTEGER NOT NULL);
CREATE TABLE IF NOT EXISTS "cbot_chat_data"("key" TEXT PRIMARY KEY, "text" TEXT NOT NULL, "expires_at" INTEGER, "version" INTEGER NOT NULL);
CREATE TABLE IF NOT EXISTS "cbot_buttons"("key" TEXT PRIMARY KEY, "value" TEXT NOT NULL, "expires_at" INTEGER, "version" INTEGER NOT NULL);
CREATE TABLE IF NOT EXISTS "cbot_jobs"("key" TEXT PRIMARY KEY, "value" TEXT NOT NULL, "expires_at" INTEGER, "version" INTEGER NOT NULL);

-- the old expiry in milliseconds (seconds before 5138 AD are < 10^11)
CREATE TEMP VIEW legacy AS
  SELECT key, value,
         CASE WHEN expires_at IS NOT NULL AND expires_at < 100000000000 THEN expires_at * 1000 ELSE expires_at END AS expires_at,
         -- "<scope>:<id>:<rest>" -> id, rest (a type name may hold ':')
         substr(key, instr(key, ':') + 1, instr(substr(key, instr(key, ':') + 1), ':') - 1) AS id,
         substr(key, instr(key, ':') + instr(substr(key, instr(key, ':') + 1), ':') + 1) AS rest
  FROM cbot_kv_legacy;

INSERT OR IGNORE INTO "cbot_fsm"("key", "value", "expires_at", "version")
  SELECT id || char(31) || rest, value, expires_at, 1 FROM legacy WHERE substr(key, 1, 4) = 'fsm:';

INSERT OR IGNORE INTO "cbot_buttons"("key", "value", "expires_at", "version")
  SELECT substr(key, 5), value, expires_at, 1 FROM legacy WHERE substr(key, 1, 4) = 'btn:';

INSERT OR IGNORE INTO "cbot_jobs"("key", "value", "expires_at", "version")
  SELECT substr(key, 5), value, expires_at, 1 FROM legacy WHERE substr(key, 1, 4) = 'job:';

INSERT OR IGNORE INTO "cbot_user_data"("key", "text", "expires_at", "version")
  SELECT rest || char(31) || id, value, expires_at, 1 FROM legacy WHERE substr(key, 1, 5) = 'user:';

INSERT OR IGNORE INTO "cbot_chat_data"("key", "text", "expires_at", "version")
  SELECT rest || char(31) || id, value, expires_at, 1 FROM legacy WHERE substr(key, 1, 5) = 'chat:';

INSERT OR IGNORE INTO "cbot_kv"("key", "value", "expires_at", "version")
  SELECT key, value, expires_at, 1 FROM legacy
  WHERE substr(key, 1, 4) NOT IN ('fsm:', 'btn:', 'job:') AND substr(key, 1, 5) NOT IN ('user:', 'chat:');

DROP VIEW legacy;
DROP TABLE cbot_kv_legacy;

COMMIT;
