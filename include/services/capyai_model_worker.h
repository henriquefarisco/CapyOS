#ifndef CAPYAI_MODEL_WORKER_H
#define CAPYAI_MODEL_WORKER_H

#include <stdint.h>

#define CAPYAI_FG_WIRE_VERSION 1u
#define CAPYAI_FG_LEXICAL_BINS 768u
#define CAPYAI_FG_LEXICAL_FLAGS 21u
#define CAPYAI_FG_RANK_SIZE 16u

enum capyai_fg_wire_kind {
    CAPYAI_FG_WIRE_REQUEST = 1,
    CAPYAI_FG_WIRE_ASSET_READ,
    CAPYAI_FG_WIRE_RANKING,
    CAPYAI_FG_WIRE_REJECTED,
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

/* Returns one for a grounded answer or tool proposal, zero to use the
 * established CapyAI path for requests outside this selector's domain. */
int capyai_fg_plan(const char *intent, const struct capyai_perms *perms,
                   const struct capyai_session *session, struct capyai_plan *plan);
#endif

#endif
