/*
 * userland/bin/capybrowse/browser_indexeddb.c
 *
 * P16b-2 (Etapa 16B): Origin-scoped transactional IndexedDB engine.
 * Every write records an undo entry so abort() or quota failure restores the
 * store to its exact pre-transaction snapshot.
 */
#include "browser_indexeddb.h"

static size_t idb_len(const char *s) {
  size_t n = 0u;
  if (!s) return 0u;
  while (s[n]) n++;
  return n;
}

static int idb_eq(const char *a, const char *b) {
  size_t i = 0u;
  if (!a || !b) return 0;
  while (a[i] && b[i]) {
    if (a[i] != b[i]) return 0;
    i++;
  }
  return a[i] == b[i];
}

static int idb_copy(char *dst, size_t cap, const char *src) {
  size_t n = idb_len(src), i;
  if (!dst || !src || n + 1u > cap) return IDB_ERR_INVAL;
  for (i = 0u; i <= n; ++i) dst[i] = src[i];
  return IDB_OK;
}

static void idb_zero(void *p, size_t n) {
  uint8_t *b = (uint8_t *)p;
  for (size_t i = 0u; i < n; ++i) b[i] = 0u;
}

void idb_engine_init(struct idb_engine *eng) {
  if (!eng) return;
  idb_zero(eng, sizeof(*eng));
}

int idb_open(struct idb_engine *eng, const char *origin, const char *name,
             uint32_t version, struct idb_db **out_db) {
  size_t i, free_idx = IDB_MAX_DBS;
  if (!eng || !origin || !origin[0] || !name || !name[0] || version == 0u ||
      !out_db)
    return IDB_ERR_INVAL;
  for (i = 0u; i < IDB_MAX_DBS; ++i) {
    struct idb_db *db = &eng->dbs[i];
    if (db->used && idb_eq(db->origin, origin) && idb_eq(db->name, name)) {
      if (version < db->version) return IDB_ERR_VERSION;
      db->version = version;
      *out_db = db;
      return IDB_OK;
    }
    if (!db->used && free_idx == IDB_MAX_DBS) free_idx = i;
  }
  if (free_idx == IDB_MAX_DBS) return IDB_ERR_QUOTA;
  if (idb_copy(eng->dbs[free_idx].origin, IDB_ORIGIN_MAX, origin) != IDB_OK ||
      idb_copy(eng->dbs[free_idx].name, IDB_NAME_MAX, name) != IDB_OK)
    return IDB_ERR_INVAL;
  eng->dbs[free_idx].used = 1u;
  eng->dbs[free_idx].version = version;
  *out_db = &eng->dbs[free_idx];
  return IDB_OK;
}

static int idb_find_store(const struct idb_db *db, const char *name,
                          size_t *out_idx) {
  for (size_t i = 0u; i < IDB_MAX_STORES; ++i) {
    if (db->stores[i].used && idb_eq(db->stores[i].name, name)) {
      if (out_idx) *out_idx = i;
      return IDB_OK;
    }
  }
  return IDB_ERR_NOTFOUND;
}

int idb_create_store(struct idb_db *db, const char *store_name) {
  size_t i, free_idx = IDB_MAX_STORES;
  if (!db || !db->used || !store_name || !store_name[0]) return IDB_ERR_INVAL;
  for (i = 0u; i < IDB_MAX_STORES; ++i) {
    if (db->stores[i].used && idb_eq(db->stores[i].name, store_name))
      return IDB_OK;
    if (!db->stores[i].used && free_idx == IDB_MAX_STORES) free_idx = i;
  }
  if (free_idx == IDB_MAX_STORES) return IDB_ERR_QUOTA;
  if (idb_copy(db->stores[free_idx].name, IDB_NAME_MAX, store_name) != IDB_OK)
    return IDB_ERR_INVAL;
  db->stores[free_idx].used = 1u;
  return IDB_OK;
}

int idb_tx_begin(struct idb_db *db, enum idb_tx_mode mode, struct idb_tx *tx) {
  if (!db || !db->used || !tx) return IDB_ERR_INVAL;
  idb_zero(tx, sizeof(*tx));
  tx->db = db;
  tx->mode = mode;
  tx->active = 1;
  return IDB_OK;
}

int idb_tx_put(struct idb_tx *tx, const char *store_name,
               const char *key, const char *val) {
  size_t sidx = 0u, ridx = IDB_MAX_RECORDS;
  struct idb_store *st;
  int existed = 0;
  if (!tx || !tx->active || tx->aborted) return IDB_ERR_ABORTED;
  if (tx->mode != IDB_TX_READWRITE) return IDB_ERR_READONLY;
  if (!store_name || !key || !key[0] || !val) return IDB_ERR_INVAL;
  if (idb_len(key) >= IDB_KEY_MAX || idb_len(val) >= IDB_VAL_MAX)
    return IDB_ERR_INVAL;
  if (idb_find_store(tx->db, store_name, &sidx) != IDB_OK)
    return IDB_ERR_NOTFOUND;
  if (tx->undo_count >= IDB_MAX_TX_OPS) {
    (void)idb_tx_abort(tx);
    return IDB_ERR_QUOTA;
  }
  st = &tx->db->stores[sidx];
  for (size_t i = 0u; i < IDB_MAX_RECORDS; ++i) {
    if (st->records[i].used && idb_eq(st->records[i].key, key)) {
      ridx = i;
      existed = 1;
      break;
    }
    if (!st->records[i].used && ridx == IDB_MAX_RECORDS) ridx = i;
  }
  if (ridx == IDB_MAX_RECORDS) {
    (void)idb_tx_abort(tx);
    return IDB_ERR_QUOTA;
  }
  {
    struct idb_undo_op *u = &tx->undo[tx->undo_count++];
    u->valid = 1u;
    u->existed = (uint8_t)existed;
    u->store_idx = sidx;
    u->rec_idx = ridx;
    (void)idb_copy(u->key, IDB_KEY_MAX, key);
    if (existed) (void)idb_copy(u->old_val, IDB_VAL_MAX, st->records[ridx].val);
    else u->old_val[0] = '\0';
  }
  st->records[ridx].used = 1u;
  (void)idb_copy(st->records[ridx].key, IDB_KEY_MAX, key);
  (void)idb_copy(st->records[ridx].val, IDB_VAL_MAX, val);
  return IDB_OK;
}

int idb_tx_get(const struct idb_tx *tx, const char *store_name,
               const char *key, char *out_val, size_t out_cap) {
  size_t sidx = 0u;
  const struct idb_store *st;
  if (!tx || !tx->active || tx->aborted) return IDB_ERR_ABORTED;
  if (!store_name || !key || !out_val || out_cap == 0u) return IDB_ERR_INVAL;
  if (idb_find_store(tx->db, store_name, &sidx) != IDB_OK)
    return IDB_ERR_NOTFOUND;
  st = &tx->db->stores[sidx];
  for (size_t i = 0u; i < IDB_MAX_RECORDS; ++i) {
    if (st->records[i].used && idb_eq(st->records[i].key, key))
      return idb_copy(out_val, out_cap, st->records[i].val);
  }
  return IDB_ERR_NOTFOUND;
}

int idb_tx_delete(struct idb_tx *tx, const char *store_name, const char *key) {
  size_t sidx = 0u;
  struct idb_store *st;
  if (!tx || !tx->active || tx->aborted) return IDB_ERR_ABORTED;
  if (tx->mode != IDB_TX_READWRITE) return IDB_ERR_READONLY;
  if (!store_name || !key || !key[0]) return IDB_ERR_INVAL;
  if (idb_find_store(tx->db, store_name, &sidx) != IDB_OK)
    return IDB_ERR_NOTFOUND;
  st = &tx->db->stores[sidx];
  for (size_t i = 0u; i < IDB_MAX_RECORDS; ++i) {
    if (st->records[i].used && idb_eq(st->records[i].key, key)) {
      if (tx->undo_count >= IDB_MAX_TX_OPS) {
        (void)idb_tx_abort(tx);
        return IDB_ERR_QUOTA;
      }
      struct idb_undo_op *u = &tx->undo[tx->undo_count++];
      u->valid = 1u;
      u->existed = 1u;
      u->store_idx = sidx;
      u->rec_idx = i;
      (void)idb_copy(u->key, IDB_KEY_MAX, key);
      (void)idb_copy(u->old_val, IDB_VAL_MAX, st->records[i].val);
      st->records[i].used = 0u;
      st->records[i].key[0] = '\0';
      st->records[i].val[0] = '\0';
      return IDB_OK;
    }
  }
  return IDB_OK;
}

int idb_tx_abort(struct idb_tx *tx) {
  if (!tx || !tx->active) return IDB_ERR_INVAL;
  while (tx->undo_count > 0u) {
    struct idb_undo_op *u = &tx->undo[--tx->undo_count];
    struct idb_record *r;
    if (!u->valid) continue;
    r = &tx->db->stores[u->store_idx].records[u->rec_idx];
    if (u->existed) {
      r->used = 1u;
      (void)idb_copy(r->key, IDB_KEY_MAX, u->key);
      (void)idb_copy(r->val, IDB_VAL_MAX, u->old_val);
    } else {
      r->used = 0u;
      r->key[0] = '\0';
      r->val[0] = '\0';
    }
    u->valid = 0u;
  }
  tx->aborted = 1;
  tx->active = 0;
  return IDB_OK;
}

int idb_tx_commit(struct idb_tx *tx) {
  if (!tx || !tx->active || tx->aborted) return IDB_ERR_ABORTED;
  tx->undo_count = 0u;
  tx->active = 0;
  return IDB_OK;
}
