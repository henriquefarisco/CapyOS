/*
 * tests/userland/test_p16_indexeddb.c — P16b-2 host ASan/UBSan test for
 * transactional IndexedDB engine (origin isolation, versioning, readonly,
 * atomic commit, and full rollback on abort/quota overflow).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "browser_indexeddb.h"

int main(void) {
  int f = 0;
  struct idb_engine *eng = (struct idb_engine *)calloc(1u, sizeof(*eng));
  struct idb_db *db_a = NULL, *db_b = NULL;
  struct idb_tx tx;
  char val[128];

  idb_engine_init(eng);
  if (idb_open(eng, "https://a.test", "app", 2u, &db_a) != IDB_OK) f++;
  if (idb_open(eng, "https://a.test", "app", 1u, &db_a) != IDB_ERR_VERSION) f++;
  if (idb_open(eng, "https://b.test", "app", 1u, &db_b) != IDB_OK || db_a == db_b) f++;
  if (idb_create_store(db_a, "docs") != IDB_OK) f++;
  if (idb_create_store(db_b, "docs") != IDB_OK) f++;

  /* 1. Readonly transaction rejects writes. */
  if (idb_tx_begin(db_a, IDB_TX_READONLY, &tx) != IDB_OK) f++;
  if (idb_tx_put(&tx, "docs", "k1", "v1") != IDB_ERR_READONLY) f++;
  if (idb_tx_commit(&tx) != IDB_OK) f++;

  /* 2. Committed write is isolated per origin. */
  if (idb_tx_begin(db_a, IDB_TX_READWRITE, &tx) != IDB_OK) f++;
  if (idb_tx_put(&tx, "docs", "k1", "alpha") != IDB_OK) f++;
  if (idb_tx_commit(&tx) != IDB_OK) f++;

  if (idb_tx_begin(db_b, IDB_TX_READONLY, &tx) != IDB_OK) f++;
  if (idb_tx_get(&tx, "docs", "k1", val, sizeof(val)) != IDB_ERR_NOTFOUND) f++;
  (void)idb_tx_commit(&tx);

  /* 3. Aborted transaction rolls back updates, inserts, and deletes atomically. */
  if (idb_tx_begin(db_a, IDB_TX_READWRITE, &tx) != IDB_OK) f++;
  if (idb_tx_put(&tx, "docs", "k1", "dirty") != IDB_OK) f++;
  if (idb_tx_put(&tx, "docs", "k2", "ghost") != IDB_OK) f++;
  if (idb_tx_delete(&tx, "docs", "k1") != IDB_OK) f++;
  if (idb_tx_abort(&tx) != IDB_OK) f++;

  if (idb_tx_begin(db_a, IDB_TX_READONLY, &tx) != IDB_OK) f++;
  if (idb_tx_get(&tx, "docs", "k1", val, sizeof(val)) != IDB_OK ||
      strcmp(val, "alpha") != 0) f++;
  if (idb_tx_get(&tx, "docs", "k2", val, sizeof(val)) != IDB_ERR_NOTFOUND) f++;
  (void)idb_tx_commit(&tx);

  /* 4. Exceeding per-transaction op limit triggers automatic rollback. */
  if (idb_tx_begin(db_a, IDB_TX_READWRITE, &tx) != IDB_OK) f++;
  for (size_t i = 0u; i < IDB_MAX_TX_OPS; ++i) {
    char k[16];
    snprintf(k, sizeof(k), "t%zu", i);
    if (idb_tx_put(&tx, "docs", k, "tmp") != IDB_OK) f++;
  }
  if (idb_tx_put(&tx, "docs", "overflow", "x") != IDB_ERR_QUOTA) f++;
  if (idb_tx_begin(db_a, IDB_TX_READONLY, &tx) != IDB_OK) f++;
  if (idb_tx_get(&tx, "docs", "t0", val, sizeof(val)) != IDB_ERR_NOTFOUND) f++;
  if (idb_tx_get(&tx, "docs", "k1", val, sizeof(val)) != IDB_OK ||
      strcmp(val, "alpha") != 0) f++;
  (void)idb_tx_commit(&tx);

  free(eng);
  printf("[test_p16_indexeddb] failures=%d\n", f);
  return f ? 1 : 0;
}
