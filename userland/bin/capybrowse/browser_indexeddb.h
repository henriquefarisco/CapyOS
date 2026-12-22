/*
 * userland/bin/capybrowse/browser_indexeddb.h
 *
 * P16b-2 (Etapa 16B): Origin-scoped transactional IndexedDB-style object store.
 * Pure freestanding C11; enforces monotonic schema versioning, readonly guards,
 * bounded quotas, and atomic rollback on abort/error.
 */
#ifndef CAPYOS_BROWSER_INDEXEDDB_H
#define CAPYOS_BROWSER_INDEXEDDB_H

#include <stddef.h>
#include <stdint.h>

#define IDB_MAX_DBS         8u
#define IDB_MAX_STORES      4u
#define IDB_MAX_RECORDS     64u
#define IDB_MAX_TX_OPS      16u
#define IDB_ORIGIN_MAX      128u
#define IDB_NAME_MAX        48u
#define IDB_KEY_MAX         64u
#define IDB_VAL_MAX         512u

#define IDB_OK              0
#define IDB_ERR_INVAL       (-1)
#define IDB_ERR_NOTFOUND    (-2)
#define IDB_ERR_VERSION     (-3)
#define IDB_ERR_QUOTA       (-4)
#define IDB_ERR_READONLY    (-5)
#define IDB_ERR_ABORTED     (-6)

enum idb_tx_mode {
  IDB_TX_READONLY = 0,
  IDB_TX_READWRITE = 1
};

struct idb_record {
  uint8_t used;
  char key[IDB_KEY_MAX];
  char val[IDB_VAL_MAX];
};

struct idb_store {
  uint8_t used;
  char name[IDB_NAME_MAX];
  struct idb_record records[IDB_MAX_RECORDS];
};

struct idb_db {
  uint8_t used;
  uint32_t version;
  char origin[IDB_ORIGIN_MAX];
  char name[IDB_NAME_MAX];
  struct idb_store stores[IDB_MAX_STORES];
};

struct idb_undo_op {
  uint8_t valid;
  uint8_t existed;
  size_t store_idx;
  size_t rec_idx;
  char key[IDB_KEY_MAX];
  char old_val[IDB_VAL_MAX];
};

struct idb_tx {
  struct idb_db *db;
  enum idb_tx_mode mode;
  int active;
  int aborted;
  struct idb_undo_op undo[IDB_MAX_TX_OPS];
  size_t undo_count;
};

struct idb_engine {
  struct idb_db dbs[IDB_MAX_DBS];
};

void idb_engine_init(struct idb_engine *eng);

/* Open/upgrade database for (origin, name). Rejects version downgrades. */
int idb_open(struct idb_engine *eng, const char *origin, const char *name,
             uint32_t version, struct idb_db **out_db);

int idb_create_store(struct idb_db *db, const char *store_name);

int idb_tx_begin(struct idb_db *db, enum idb_tx_mode mode, struct idb_tx *tx);
int idb_tx_put(struct idb_tx *tx, const char *store_name,
               const char *key, const char *val);
int idb_tx_get(const struct idb_tx *tx, const char *store_name,
               const char *key, char *out_val, size_t out_cap);
int idb_tx_delete(struct idb_tx *tx, const char *store_name, const char *key);
int idb_tx_abort(struct idb_tx *tx);
int idb_tx_commit(struct idb_tx *tx);

#endif /* CAPYOS_BROWSER_INDEXEDDB_H */
