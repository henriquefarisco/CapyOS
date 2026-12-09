#ifndef CAPYAI_MODEL_WORKER_H
#define CAPYAI_MODEL_WORKER_H

#include <stdint.h>

#define CAPYAI_FG_CACHE_VADDR UINT64_C(0x2000000000)
void capyai_fg_window_opened(void);
void capyai_fg_window_closed(void);

#define CAPYAI_FG_WIRE_VERSION 2u
#define CAPYAI_FG_LEXICAL_BINS 768u
#define CAPYAI_FG_LEXICAL_FLAGS 27u
#define CAPYAI_FG_RANK_SIZE 32u

enum capyai_fg_wire_kind {
    CAPYAI_FG_WIRE_REQUEST = 1,
    CAPYAI_FG_WIRE_ASSET_READ,
    CAPYAI_FG_WIRE_RANKING,
    CAPYAI_FG_WIRE_REJECTED,
    CAPYAI_FG_WIRE_WARMUP,
    CAPYAI_FG_WIRE_WARMUP_OK,
};

/* Native little-endian x86-64 pipe ABI. A request carries 768 signed int16_t
 * lexical bins and bytes of UTF-8 after the frame. The frame holds the 21
 * boolean feature flags. For an asset read, the broker replies with a
 * uint32 status (zero on success) and exactly bytes bytes on success.
 * The ranking frame is followed by bytes label indices in descending order. */
struct capyai_fg_wire_frame {
    uint32_t version;
    uint32_t kind;
    uint32_t request_id;
    uint32_t component;
    uint32_t offset;
    uint32_t bytes;
    uint32_t flags;
};

#ifndef __ASSEMBLER__
#include <stddef.h>

/* Task context. The returned rank is a proposal and grants no authority to
 * execute a user action. Zero means that the complete rank was verified. */
int capyai_fg_infer(const char *text, size_t bytes, const int16_t *bins,
                    uint32_t flags, uint8_t rank[CAPYAI_FG_RANK_SIZE]);

struct capyai_plan;
struct capyai_perms;
struct capyai_session;
struct capy_ai_output;

struct capyai_fg_runtime_stats {
    uint32_t worker_running;
    uint32_t warm_loaded;
    uint32_t infer_count;
    uint64_t warmup_ticks;
    uint64_t last_infer_ticks;
    uint64_t pre_open_free_bytes;
    uint64_t warm_free_bytes;
    uint64_t post_close_free_bytes;
};

int capyai_fg_available(void);
int capyai_fg_warmup(void);
void capyai_fg_stats_get(struct capyai_fg_runtime_stats *out);

/* Returns one for a grounded answer or tool proposal, zero to use the
 * established CapyAI path for requests outside this selector's domain. */
int capyai_fg_plan(const char *intent, const struct capyai_perms *perms,
                   const struct capyai_session *session, struct capyai_plan *plan);

/* Plan a multi-step typed tool sequence (2..max_steps) for TaskPlan v1.
 * Returns 1 and fills *out_count when a concrete sequence matches, 0 when
 * single-step/reply routing should be used instead. */
int capyai_fg_plan_sequence_v1(const char *intent,
                               const struct capyai_session *session,
                               struct capy_ai_output *steps, size_t max_steps,
                               uint32_t *out_count);
#endif

#endif
