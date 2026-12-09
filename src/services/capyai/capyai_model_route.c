/* Ground FunctionGemma 32-label selector ranks into typed CapyOS tools.
 * No label alone grants authority; arguments and safety gates come from the
 * parsed request and existing policy verifier. */
#include "internal/capyai_model_route_internal.h"
#include "memory/kmem.h"
#include "security/blake2b.h"
#include "string.h"

_Static_assert(FG_ROUTE_STATUS + 1 == CAPYAI_FG_RANK_SIZE,
               "Selector labels differ");

static uint32_t hash_gram(const uint8_t *gram, size_t length)
{
    uint8_t digest[4];
    (void)blake2b(digest, sizeof(digest), NULL, 0, gram, length);
    return (uint32_t)digest[0] | (uint32_t)digest[1] << 8 |
           (uint32_t)digest[2] << 16 | (uint32_t)digest[3] << 24;
}

static int answer(struct capyai_plan *plan, const char *text,
                  enum capyai_decision decision)
{
    plan->decision = decision;
    fg_copy_span(plan->reason, sizeof(plan->reason),
                 (struct fg_span){text, strlen(text)});
    return 1;
}

static int last_file_reply(struct capyai_plan *plan, struct fg_span last)
{
    static const char prefix[] = "O ultimo arquivo em que trabalhei foi ";
    const size_t room = sizeof(plan->reason) - sizeof(prefix);
    if (!last.size || last.size > room)
        return answer(plan, "Ainda nao trabalhei em nenhum arquivo nesta conversa.",
                      CAPYAI_DECISION_REPLY);
    memcpy(plan->reason, prefix, sizeof(prefix) - 1u);
    fg_copy_span(plan->reason + sizeof(prefix) - 1u,
                 sizeof(plan->reason) - (sizeof(prefix) - 1u), last);
    plan->decision = CAPYAI_DECISION_REPLY;
    return 1;
}

static struct fg_span active_text_payload(const struct fg_request_args *args)
{
    if (args->quotes >= 1u) return args->quote[0];
    return args->unquoted_text;
}

static int bind_file_and_dir_rank(enum fg_route label,
                                  const struct fg_request_args *args,
                                  uint32_t flags, struct fg_span last,
                                  struct capy_ai_output *out)
{
    const struct fg_span file = args->file[0];
    const struct fg_span text = active_text_payload(args);
    switch (label) {
    case FG_ROUTE_CREATE_DIR:
    case FG_ROUTE_DELETE_DIR:
        if (args->directory_operation != label || !args->directory.size) return 0;
        fg_propose(out, label == FG_ROUTE_CREATE_DIR ? "dir_create" : "dir_delete",
                   label == FG_ROUTE_CREATE_DIR ? "mkdir" : "kill-dir",
                   CAPY_AI_RISK_WRITE_FILE, args->directory);
        return 1;
    case FG_ROUTE_READ:
    case FG_ROUTE_READ_LAST:
        if (!(flags & FG_CUE_READ) || (flags & (FG_CUE_CREATE | FG_CUE_APPEND)) ||
            args->edit_cue || args->files > 1 ||
            !(label == FG_ROUTE_READ ? file.size : (!args->files && last.size)))
            return 0;
        fg_propose(out, "file_read", "print-file", CAPY_AI_RISK_READ_ONLY,
                   label == FG_ROUTE_READ ? file : last);
        return 1;
    case FG_ROUTE_APPEND:
    case FG_ROUTE_APPEND_LAST:
    case FG_ROUTE_APPEND_COPY:
        if (!((flags & FG_CUE_APPEND) || args->edit_cue) ||
            (flags & (FG_CUE_CREATE | FG_CUE_COPY | FG_CUE_SEQUENCE)) ||
            args->files > 1 || !text.size || text.size >= sizeof(out->content) ||
            !(label == FG_ROUTE_APPEND ? file.size : (!args->files && last.size)))
            return 0;
        fg_propose(out, "file_edit_text", "file-edit", CAPY_AI_RISK_WRITE_FILE,
                   label == FG_ROUTE_APPEND ? file : last);
        fg_copy_span(out->content, sizeof(out->content), text);
        return 1;
    case FG_ROUTE_CREATE:
    case FG_ROUTE_CREATE_APPEND:
        if (!(flags & FG_CUE_CREATE) || (flags & FG_CUE_COPY) || args->files != 1)
            return 0;
        if (label == FG_ROUTE_CREATE_APPEND) {
            if (args->quotes != 2 || !(flags & FG_CUE_APPEND) ||
                args->quote[0].size + args->quote[1].size + 1u >= sizeof(out->content))
                return 0;
            fg_propose(out, "file_create", "touch", CAPY_AI_RISK_WRITE_FILE, file);
            fg_copy_span(out->content, sizeof(out->content), args->quote[0]);
            out->content[args->quote[0].size] = '\n';
            fg_copy_span(out->content + args->quote[0].size + 1u,
                         sizeof(out->content) - args->quote[0].size - 1u,
                         args->quote[1]);
            return 1;
        }
        if (args->quotes > 1 || text.size >= sizeof(out->content)) return 0;
        fg_propose(out, "file_create", "touch", CAPY_AI_RISK_WRITE_FILE, file);
        if (text.size) fg_copy_span(out->content, sizeof(out->content), text);
        return 1;
    case FG_ROUTE_COPY_FILE:
        if (!(flags & FG_CUE_COPY) || (flags & FG_CUE_APPEND) ||
            args->files != 2 || args->file[1].size >= sizeof(out->content))
            return 0;
        fg_propose(out, "file_copy", "clone", CAPY_AI_RISK_WRITE_FILE, file);
        fg_copy_span(out->content, sizeof(out->content), args->file[1]);
        return 1;
    case FG_ROUTE_MOVE_FILE:
        if (!(flags & FG_CUE_MOVE) || args->files != 2 ||
            args->file[1].size >= sizeof(out->content))
            return 0;
        fg_propose(out, "file_move", "move", CAPY_AI_RISK_WRITE_FILE, file);
        fg_copy_span(out->content, sizeof(out->content), args->file[1]);
        return 1;
    case FG_ROUTE_DELETE_FILE:
        if (!(flags & FG_CUE_DELETE) || args->files != 1 || args->directory_operation)
            return 0;
        fg_propose(out, "file_delete", "kill-file", CAPY_AI_RISK_WRITE_FILE, file);
        return 1;
    case FG_ROUTE_LIST:
        if (!(flags & FG_CUE_LIST)) return 0;
        fg_propose(out, "dir_list", "list", CAPY_AI_RISK_READ_ONLY,
                   args->directory.size ? args->directory : (struct fg_span){".", 1});
        return 1;
    default:
        return 0;
    }
}

static int bind_ops_rank(enum fg_route label, const struct fg_request_args *args,
                         uint32_t flags, struct capy_ai_output *out)
{
    switch (label) {
    case FG_ROUTE_OPEN:
    case FG_ROUTE_CLOSE_APP:
        if (!args->app || !(flags & FG_CUE_APP)) return 0;
        fg_propose(out, label == FG_ROUTE_OPEN ? "app_open" : "app_close",
                   label == FG_ROUTE_OPEN ? "app-open" : "app-close",
                   label == FG_ROUTE_OPEN ? CAPY_AI_RISK_READ_ONLY
                                          : CAPY_AI_RISK_SYSTEM_CHANGE,
                   (struct fg_span){args->app, strlen(args->app)});
        if (label == FG_ROUTE_OPEN && fg_cstr_eq(args->app, "editor") &&
            args->files == 1) {
            fg_copy_span(out->content, sizeof(out->content), args->file[0]);
        }
        return 1;
    case FG_ROUTE_NET_STATUS:
        if (!(flags & FG_CUE_SYS)) return 0;
        fg_propose(out, "net_status", "net-status", CAPY_AI_RISK_READ_ONLY,
                   (struct fg_span){0});
        return 1;
    case FG_ROUTE_PKG_LIST:
        if (!(flags & FG_CUE_PKG) || !(flags & FG_CUE_LIST)) return 0;
        fg_propose(out, "pkg_list", "pkg-list", CAPY_AI_RISK_READ_ONLY,
                   (struct fg_span){0});
        return 1;
    case FG_ROUTE_PKG_INSTALL:
    case FG_ROUTE_PKG_REMOVE:
        if (!(flags & FG_CUE_PKG) || !args->pkg.size) return 0;
        fg_propose(out, label == FG_ROUTE_PKG_INSTALL ? "pkg_install" : "pkg_remove",
                   label == FG_ROUTE_PKG_INSTALL ? "pkg-install" : "pkg-remove",
                   CAPY_AI_RISK_SYSTEM_CHANGE, args->pkg);
        return 1;
    case FG_ROUTE_POWER_REBOOT:
    case FG_ROUTE_POWER_SHUTDOWN:
        if (!(flags & FG_CUE_POWER)) return 0;
        fg_propose(out, "power_control",
                   label == FG_ROUTE_POWER_REBOOT ? "power-reboot" : "power-shutdown",
                   CAPY_AI_RISK_SYSTEM_CHANGE, (struct fg_span){0});
        return 1;
    case FG_ROUTE_POWER_SCHEDULE:
        if (!(flags & FG_CUE_POWER)) return 0;
        if (args->cancel_cue) {
            fg_propose(out, "power_schedule_cancel", "power-schedule-cancel",
                       CAPY_AI_RISK_SYSTEM_CHANGE, (struct fg_span){0});
            return 1;
        }
        if (args->status_cue) {
            fg_propose(out, "power_schedule_status", "power-schedule-status",
                       CAPY_AI_RISK_READ_ONLY, (struct fg_span){0});
            return 1;
        }
        if (!args->delay.size) return 0;
        fg_propose(out, "power_schedule", "power-schedule-reboot",
                   CAPY_AI_RISK_SYSTEM_CHANGE, args->delay);
        return 1;
    case FG_ROUTE_SYSTEM_CONTROL:
        if (!args->sys_cmd) return 0;
        if (fg_cstr_eq(args->sys_cmd, "set-theme") ||
            fg_cstr_eq(args->sys_cmd, "set-language") ||
            fg_cstr_eq(args->sys_cmd, "set-keyboard")) {
            if (!args->sys_arg.size) return 0;
            fg_propose(out, "system_customize", args->sys_cmd,
                       CAPY_AI_RISK_SYSTEM_CHANGE, args->sys_arg);
            return 1;
        }
        fg_propose(out, "system_info", args->sys_cmd, CAPY_AI_RISK_READ_ONLY,
                   (struct fg_span){0});
        return 1;
    default:
        return 0;
    }
}

struct fg_route_scratch {
    struct capy_fg_lexical_workspace ws;
    struct capy_fg_lexical_result features;
    struct capy_fg_lexical_result syntax;
    struct fg_request_args args;
    struct fg_span last;
};

static struct fg_route_scratch *prepare_features(
    const char *intent, size_t bytes, const struct capyai_session *session)
{
    struct fg_route_scratch *sc = kalloc(sizeof(*sc));
    if (!sc) return NULL;
    memset(sc, 0, sizeof(*sc));
    fg_collect_arguments(intent, bytes, &sc->args);
    if (session) {
        sc->last = (struct fg_span){session->last_file, strlen(session->last_file)};
        if (!fg_note_name(sc->last)) sc->last.size = 0;
    }
    uint32_t context = sc->last.size ? 1u : 0u;
    if (sc->args.files < 3) context |= 1u << (5 + sc->args.files);
    if (sc->args.quotes < 3) context |= 1u << (8 + sc->args.quotes);
    int rc = capy_fg_lexical_features(intent, bytes, context, hash_gram,
                                      &sc->ws, &sc->features);
    if (rc == 0)
        rc = capy_fg_lexical_features(sc->args.syntax, bytes, context,
                                      hash_gram, &sc->ws, &sc->syntax);
    if (rc == 0) fg_collect_domain_slots(intent, bytes, &sc->ws, &sc->args);
    fg_collect_directory_operation(intent, bytes, &sc->args);
    if (rc != 0) {
        kfree(sc);
        return NULL;
    }
    return sc;
}

static int fill_sequence_for_route(enum fg_route label,
                                   const struct fg_request_args *args,
                                   uint32_t flags,
                                   struct capy_ai_output *steps,
                                   size_t max_steps, uint32_t *out_count)
{
    const struct fg_span text = active_text_payload(args);
    uint32_t count = 0u;
    if (!steps || !out_count || max_steps < 2u) return 0;
    if (label == FG_ROUTE_CREATE_DIR_NOTE) {
        if (!args->directory.size || args->files != 1 || !(flags & FG_CUE_CREATE) ||
            text.size >= sizeof(steps[1].content))
            return 0;
        if (max_steps < (args->app ? 3u : 2u)) return 0;
        memset(&steps[0], 0, sizeof(steps[0]));
        memset(&steps[1], 0, sizeof(steps[1]));
        fg_propose(&steps[0], "dir_create", "mkdir", CAPY_AI_RISK_WRITE_FILE,
                   args->directory);
        fg_propose(&steps[1], "file_create", "touch", CAPY_AI_RISK_WRITE_FILE,
                   args->file[0]);
        if (text.size) fg_copy_span(steps[1].content, sizeof(steps[1].content), text);
        count = 2u;
        if (args->app) {
            memset(&steps[2], 0, sizeof(steps[2]));
            fg_propose(&steps[2], "app_open", "app-open", CAPY_AI_RISK_READ_ONLY,
                       (struct fg_span){args->app, strlen(args->app)});
            if (fg_cstr_eq(args->app, "editor"))
                fg_copy_span(steps[2].content, sizeof(steps[2].content), args->file[0]);
            count = 3u;
        }
        *out_count = count;
        return 1;
    }
    if (label == FG_ROUTE_CREATE_NOTE_OPEN) {
        if (args->files != 1 || !args->app || !(flags & FG_CUE_CREATE) ||
            text.size >= sizeof(steps[0].content))
            return 0;
        memset(&steps[0], 0, sizeof(steps[0]));
        memset(&steps[1], 0, sizeof(steps[1]));
        fg_propose(&steps[0], "file_create", "touch", CAPY_AI_RISK_WRITE_FILE,
                   args->file[0]);
        if (text.size) fg_copy_span(steps[0].content, sizeof(steps[0].content), text);
        fg_propose(&steps[1], "app_open", "app-open", CAPY_AI_RISK_READ_ONLY,
                   (struct fg_span){args->app, strlen(args->app)});
        if (fg_cstr_eq(args->app, "editor"))
            fg_copy_span(steps[1].content, sizeof(steps[1].content), args->file[0]);
        *out_count = 2u;
        return 1;
    }
    if (label == FG_ROUTE_COPY_APPEND) {
        if (args->files != 2 || !text.size || !(flags & FG_CUE_COPY) ||
            !((flags & FG_CUE_APPEND) || args->edit_cue) ||
            args->file[1].size >= sizeof(steps[0].content) ||
            text.size >= sizeof(steps[1].content))
            return 0;
        memset(&steps[0], 0, sizeof(steps[0]));
        memset(&steps[1], 0, sizeof(steps[1]));
        fg_propose(&steps[0], "file_copy", "clone", CAPY_AI_RISK_WRITE_FILE,
                   args->file[0]);
        fg_copy_span(steps[0].content, sizeof(steps[0].content), args->file[1]);
        fg_propose(&steps[1], "file_edit_text", "file-edit", CAPY_AI_RISK_WRITE_FILE,
                   args->file[1]);
        fg_copy_span(steps[1].content, sizeof(steps[1].content), text);
        *out_count = 2u;
        return 1;
    }
    return 0;
}

int capyai_fg_plan_sequence_v1(const char *intent,
                               const struct capyai_session *session,
                               struct capy_ai_output *steps, size_t max_steps,
                               uint32_t *out_count)
{
    size_t bytes;
    struct fg_route_scratch *sc;
    uint8_t rank[CAPYAI_FG_RANK_SIZE];
    int result = 0;
    if (!intent || !steps || !out_count || max_steps < 2u) return 0;
    *out_count = 0u;
    bytes = strlen(intent);
    if (!bytes || bytes >= CAPY_AI_STR_MAX) return 0;
    sc = prepare_features(intent, bytes, session);
    if (!sc) return 0;
    if (!sc->args.negated && !sc->args.unclosed_quote && !sc->args.unsafe_path &&
        capyai_fg_infer(intent, bytes, sc->features.bins, sc->features.flags, rank) == 0) {
        for (size_t i = 0; i < sizeof(rank); ++i) {
            if (fill_sequence_for_route((enum fg_route)rank[i], &sc->args,
                                        sc->syntax.flags, steps, max_steps,
                                        out_count)) {
                result = 1;
                break;
            }
        }
    }
    kfree(sc);
    return result;
}

static int fg_plan_with_scratch(const char *intent, size_t bytes,
                                const struct capyai_perms *perms,
                                const struct capyai_session *session,
                                struct fg_route_scratch *sc,
                                struct capyai_plan *plan)
{
    uint8_t rank[CAPYAI_FG_RANK_SIZE];
    if (sc->args.negated) {
        memset(plan, 0, sizeof(*plan));
        return answer(plan, "Certo. Mantive tudo como esta.", CAPYAI_DECISION_REPLY);
    }
    if (sc->args.unsafe_path) {
        memset(plan, 0, sizeof(*plan));
        return answer(plan, "Caminho invalido: uso de '..' nao e permitido.",
                      CAPYAI_DECISION_NEEDS_CLARIFICATION);
    }
    if (sc->args.directory_operation && !sc->args.directory.size) {
        memset(plan, 0, sizeof(*plan));
        return answer(plan, "Qual e o nome da pasta?",
                      CAPYAI_DECISION_NEEDS_CLARIFICATION);
    }
    memset(plan, 0, sizeof(*plan));
    if (sc->args.reply) return answer(plan, sc->args.reply, CAPYAI_DECISION_REPLY);
    if (sc->args.unclosed_quote)
        return answer(plan, "Pode fechar as aspas do texto que voce quer usar?",
                      CAPYAI_DECISION_NEEDS_CLARIFICATION);
    if (capyai_fg_infer(intent, bytes, sc->features.bins, sc->features.flags, rank) != 0)
        return answer(plan, "O modelo local ainda esta indisponivel. Tente novamente em instantes.",
                      CAPYAI_DECISION_REPLY);
    for (size_t i = 0; i < sizeof(rank); ++i) {
        const enum fg_route label = (enum fg_route)rank[i];
        if (sc->args.directory_operation && label != sc->args.directory_operation)
            return answer(plan, "Pode confirmar a operacao e o nome da pasta?",
                          CAPYAI_DECISION_NEEDS_CLARIFICATION);
        plan->out.matched_label = rank[i];
        if (bind_file_and_dir_rank(label, &sc->args, sc->syntax.flags, sc->last, &plan->out) ||
            bind_ops_rank(label, &sc->args, sc->syntax.flags, &plan->out)) {
            capyai_plan_prediction(intent, perms, session, plan);
            return 1;
        }
        if (label == FG_ROUTE_REPLY &&
            !(sc->args.edit_cue && active_text_payload(&sc->args).size > 0u &&
              sc->args.quotes <= 1 && sc->args.files <= 1 &&
              (sc->args.files == 1 || sc->last.size) &&
              !(sc->syntax.flags & (FG_CUE_CREATE | FG_CUE_COPY | FG_CUE_SEQUENCE))))
            return answer(plan, (sc->features.flags & FG_CUE_CONVERSATION)
                              ? "Oi! Como posso ajudar no CapyOS?"
                              : "Posso ajudar com arquivos, pastas e aplicativos do CapyOS.",
                          CAPYAI_DECISION_REPLY);
        if (label == FG_ROUTE_ASK_CONTENT && !active_text_payload(&sc->args).size &&
            (sc->features.flags & (FG_CUE_CREATE | FG_CUE_APPEND)))
            return answer(plan, "Qual texto voce quer escrever?",
                          CAPYAI_DECISION_NEEDS_CLARIFICATION);
        if (label == FG_ROUTE_ASK_PATH && !sc->args.files && !sc->last.size)
            return answer(plan, "Qual arquivo voce quer usar?",
                          CAPYAI_DECISION_NEEDS_CLARIFICATION);
        if (label == FG_ROUTE_STATUS && sc->args.task_request &&
            (sc->syntax.flags & FG_CUE_STATUS))
            return last_file_reply(plan, sc->last);
        if ((label == FG_ROUTE_ASK_TASK || label == FG_ROUTE_RESUME ||
             label == FG_ROUTE_STATUS) && sc->args.task_request &&
            (sc->features.flags & (FG_CUE_STATUS | FG_CUE_RESUME)))
            return answer(plan, "Qual tarefa voce quer consultar ou retomar?",
                          CAPYAI_DECISION_NEEDS_CLARIFICATION);
        if (label == FG_ROUTE_COPY_APPEND && (sc->features.flags & FG_CUE_COPY))
            return answer(plan, "Qual arquivo devo copiar e qual texto vai na copia?",
                          CAPYAI_DECISION_NEEDS_CLARIFICATION);
    }
    return answer(plan, "Pode me dizer o que fazer e indicar o arquivo ou aplicativo?",
                  CAPYAI_DECISION_NEEDS_CLARIFICATION);
}

int capyai_fg_plan(const char *intent, const struct capyai_perms *perms,
                   const struct capyai_session *session,
                   struct capyai_plan *plan)
{
    const size_t bytes = intent ? strlen(intent) : 0u;
    struct fg_route_scratch *sc;
    int result;
    if (!bytes || bytes >= CAPY_AI_STR_MAX || !plan) return 0;
    sc = prepare_features(intent, bytes, session);
    if (!sc) return 0;
    result = fg_plan_with_scratch(intent, bytes, perms, session, sc, plan);
    kfree(sc);
    return result;
}
