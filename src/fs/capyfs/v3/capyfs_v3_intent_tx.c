#include "internal/capyfs_v3_internal.h"

int v3_intent_open_or_format(struct capyfs_v3_mount *mnt, int first_format) {
    if (!mnt || !mnt->dev) return -1;
    uint64_t j_start = (uint64_t)mnt->super.intent_start;
    uint32_t j_blocks = mnt->super.intent_blocks;
    if (j_blocks < 4u) return 0;

    if (first_format) {
        int rc = mnt->auth_keyed
                     ? journal_format_authenticated(&mnt->intent_jrnl, mnt->dev,
                                                    j_start, j_blocks,
                                                    mnt->k_meta, 32u)
                     : journal_format(&mnt->intent_jrnl, mnt->dev,
                                      j_start, j_blocks);
        if (rc != 0) return -1;
        mnt->intent_ready = 1;
        return 0;
    }

    capyfs_journal_set_recovery_cause(CAPYFS_JOURNAL_RECOVERY_NONE);
    if (journal_init(&mnt->intent_jrnl, mnt->dev, j_start, j_blocks) != 0) {
        /* A failed read cannot distinguish a clean journal from a pending
         * transaction. Preserve the journal for a later mount or repair. */
        return -1;
    }

    const uint32_t expected_version = mnt->auth_keyed ? JOURNAL_VERSION_AUTH : JOURNAL_VERSION;
    if (mnt->intent_jrnl.sb.version != expected_version ||
        (mnt->auth_keyed && journal_set_hmac_key(&mnt->intent_jrnl, mnt->k_meta, 32u) != 0)) {
        kfree(mnt->intent_jrnl.buffer);
        mnt->intent_jrnl.buffer = NULL;
        return -1;
    }

    if (journal_needs_replay(&mnt->intent_jrnl)) {
        if (journal_replay(&mnt->intent_jrnl) != 0) {
            capyfs_journal_set_recovery_cause(
                CAPYFS_JOURNAL_RECOVERY_WAL_REPLAY_FAILED);
            if (mnt->intent_jrnl.buffer) {
                kfree(mnt->intent_jrnl.buffer);
                mnt->intent_jrnl.buffer = NULL;
            }
            return -1;
        }
        buffer_cache_invalidate(mnt->dev);
        capyfs_journal_set_recovery_cause(CAPYFS_JOURNAL_RECOVERY_WAL_REPLAY);
    }
    mnt->intent_ready = 1;
    return 0;
}

int v3_tx_sync(struct capyfs_v3_mount *mnt, int flush_device) {
    if (!mnt || !mnt->dev) return -1;
    return v3_commit_super(mnt, flush_device);
}

int v3_tx_needs_pace(const struct capyfs_v3_mount *mnt) {
    if (!mnt || !mnt->dev) return 0;
    uint32_t max_pinned = JOURNAL_ENTRY_MAX_BLOCKS - 2u;
    if (mnt->intent_ready && mnt->intent_jrnl.sb.block_count > 4u) {
        uint32_t j_cap = mnt->intent_jrnl.sb.block_count - 4u;
        if (j_cap < max_pinned) max_pinned = j_cap;
    }
    uint32_t pin_thresh = max_pinned > 8u ? (max_pinned - 6u) : 3u;
    uint32_t pinned = buffer_cache_wal_pinned_count(mnt->dev);
    if (pinned >= pin_thresh ||
        mnt->deferred_free_count >= CAPYFS_V3_DEFERRED_FREE_CAP - 16u) {
        return 1;
    }
    return 0;
}

int v3_tx_maybe_pace(struct capyfs_v3_mount *mnt, uint64_t live_ino,
                     struct capy_inode_v3 *live_inode) {
    if (!mnt || !mnt->dev) return -1;
    if (!v3_tx_needs_pace(mnt)) return 0;
    if (live_inode && live_ino != 0ULL) {
        if (v3_write_inode(mnt, live_ino, live_inode) != 0) return -1;
    }
    return v3_tx_sync(mnt, 0);
}
