#ifndef CAPYAI_MODEL_ROUTE_INTERNAL_H
#define CAPYAI_MODEL_ROUTE_INTERNAL_H

#include "services/capyai.h"
#include "services/capyai_model_worker.h"
#include "capy_functiongemma_lexical.h"

enum fg_route {
    FG_ROUTE_APPEND = 0,
    FG_ROUTE_APPEND_COPY,
    FG_ROUTE_APPEND_LAST,
    FG_ROUTE_ASK_CONTENT,
    FG_ROUTE_ASK_PATH,
    FG_ROUTE_ASK_TASK,
    FG_ROUTE_CLOSE_APP,
    FG_ROUTE_COPY_APPEND,
    FG_ROUTE_COPY_FILE,
    FG_ROUTE_CREATE_APPEND,
    FG_ROUTE_CREATE_DIR,
    FG_ROUTE_CREATE_DIR_NOTE,
    FG_ROUTE_CREATE,
    FG_ROUTE_CREATE_NOTE_OPEN,
    FG_ROUTE_DELETE_DIR,
    FG_ROUTE_DELETE_FILE,
    FG_ROUTE_LIST,
    FG_ROUTE_MOVE_FILE,
    FG_ROUTE_NET_STATUS,
    FG_ROUTE_REPLY,
    FG_ROUTE_OPEN,
    FG_ROUTE_PKG_INSTALL,
    FG_ROUTE_PKG_LIST,
    FG_ROUTE_PKG_REMOVE,
    FG_ROUTE_POWER_REBOOT,
    FG_ROUTE_POWER_SCHEDULE,
    FG_ROUTE_POWER_SHUTDOWN,
    FG_ROUTE_READ,
    FG_ROUTE_READ_LAST,
    FG_ROUTE_RESUME,
    FG_ROUTE_SYSTEM_CONTROL,
    FG_ROUTE_STATUS,
};

enum fg_cue {
    FG_CUE_DELETE = 1u << 11,
    FG_CUE_CONVERSATION = 1u << 12,
    FG_CUE_RESUME = 1u << 13,
    FG_CUE_STATUS = 1u << 14,
    FG_CUE_LIST = 1u << 15,
    FG_CUE_READ = 1u << 16,
    FG_CUE_CREATE = 1u << 17,
    FG_CUE_APPEND = 1u << 18,
    FG_CUE_COPY = 1u << 19,
    FG_CUE_SEQUENCE = 1u << 20,
    FG_CUE_MOVE = 1u << 21,
    FG_CUE_DIR = 1u << 22,
    FG_CUE_APP = 1u << 23,
    FG_CUE_PKG = 1u << 24,
    FG_CUE_SYS = 1u << 25,
    FG_CUE_POWER = 1u << 26,
};

struct fg_span {
    const char *start;
    size_t size;
};

struct fg_request_args {
    struct fg_span file[2];
    struct fg_span quote[2];
    struct fg_span unquoted_text;
    struct fg_span directory;
    struct fg_span pkg;
    struct fg_span delay;
    struct fg_span sys_arg;
    const char *app;
    const char *sys_cmd;
    const char *reply;
    char syntax[CAPY_AI_STR_MAX];
    unsigned files;
    unsigned quotes;
    int unclosed_quote;
    int unsafe_path;
    int negated;
    int task_request;
    int edit_cue;
    int cancel_cue;
    int status_cue;
    enum fg_route directory_operation;
};

int fg_word_byte(unsigned char byte);
int fg_contains_words(const char *text, size_t bytes, const char *phrase);
void fg_copy_span(char *out, size_t out_cap, struct fg_span span);
void fg_propose(struct capy_ai_output *out, const char *action,
                const char *command, enum capy_ai_risk risk,
                struct fg_span target);
void fg_collect_arguments(const char *text, size_t bytes,
                          struct fg_request_args *args);
void fg_collect_directory_operation(const char *text, size_t bytes,
                                    struct fg_request_args *args);
void fg_collect_domain_slots(const char *raw_text, size_t raw_bytes,
                             const struct capy_fg_lexical_workspace *work,
                             struct fg_request_args *args);
int fg_note_name(struct fg_span span);

static inline int fg_cstr_eq(const char *a, const char *b) {
    size_t i = 0u;
    if (!a || !b) return 0;
    while (a[i] && b[i] && a[i] == b[i]) ++i;
    return a[i] == '\0' && b[i] == '\0';
}

#endif /* CAPYAI_MODEL_ROUTE_INTERNAL_H */
