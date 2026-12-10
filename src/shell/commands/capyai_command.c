/*
 * capyai — terminal front-end for the CapyAI assistant.
 *
 * Usage:
 *   capyai <pedido em linguagem natural>     one-shot
 *   capyai                                   interactive chat (sair para sair)
 * Flags (anywhere in argv):
 *   --yes                 libera acoes de escrita (write_file)
 *   --allow-delete        libera acoes de deletar
 *   --allow-system-change libera mudancas de sistema
 *
 * Pipeline: intent -> capyai_plan() (capy-ai-core inference + risk gates) ->
 * if ALLOWED, dispatch the predicted capysh command through the normal shell
 * command runner -> capyai_summary() prints a PT-BR summary.
 *
 * When the CapyAI sibling core is absent at build time the command compiles to
 * a stub that explains the module is unavailable (mirrors the desktop gate).
 */
#include "shell/commands.h"
#include "shell/core.h"

#ifdef CAPYOS_HAVE_CAPYAI

#include "services/capyai.h"
#include "services/capyai_system_actions.h"
#include "drivers/console/tty.h"
#if defined(CAPYOS_HAVE_FUNCTIONGEMMA) && defined(CAPYOS_FUNCTIONGEMMA_SMOKE)
#include "services/capyai_model_store.h"
#include "services/capyai_model_worker.h"
#include "auth/session.h"
#include "drivers/timer/pit.h"
#include "memory/kmem.h"
#include "net/http.h"
#include "security/blake2b.h"
#include <string.h>
#endif
#ifndef CAPYOS_PROFILE_CORE_ONLY
#include "apps/capyai_chat.h"
#include "gui/desktop_runtime.h"
#endif

/*
 * Built-in default model (capy-ai-core v0 artifact, keyword naive-Bayes over
 * CapyOS-native commands). Slice 4 replaces this with a trained model shipped
 * by the CapyAI sibling. All labels share prior/negdenom; each keyword adds a
 * fixed positive delta, so argmax = the label whose keywords best match.
 */
#ifndef CAPYOS_CAPYAI_EMBED_MODEL
static const char CAPYAI_DEFAULT_MODEL[] =
    "capyaicore 0\n"
    "scale 1000000\n"
    "labels 10\n"
    /* L0 list files (read_only) */
    "L 0\nprior -100000\nnegdenom -1000000\naction shell_command\ncommand list\n"
    "risk read_only\npath\nclar 0\nquestion\n"
    "T -100000 listar\nT -100000 liste\nT -100000 arquivos\nT -100000 lista\n"
    "T -100000 mostrar\nT -100000 conteudo\nE\n"
    /* L1 current path (read_only) */
    "L 1\nprior -100000\nnegdenom -1000000\naction shell_command\ncommand mypath\n"
    "risk read_only\npath\nclar 0\nquestion\n"
    "T -100000 onde\nT -100000 estou\nT -100000 caminho\nT -100000 atual\n"
    "T -100000 local\nE\n"
    /* L2 packages (read_only) */
    "L 2\nprior -100000\nnegdenom -1000000\naction shell_command\ncommand pkg-list\n"
    "risk read_only\npath\nclar 0\nquestion\n"
    "T -100000 pacotes\nT -100000 pacote\nT -100000 instalados\nT -100000 modulos\n"
    "T -100000 aplicativos\nT -100000 programas\nE\n"
    /* L3 users (read_only) */
    "L 3\nprior -100000\nnegdenom -1000000\naction shell_command\ncommand list-users\n"
    "risk read_only\npath\nclar 0\nquestion\n"
    "T -100000 usuarios\nT -100000 usuario\nT -100000 contas\nT -100000 quem\nE\n"
    /* L4 network (read_only) */
    "L 4\nprior -100000\nnegdenom -1000000\naction shell_command\ncommand net-status\n"
    "risk read_only\npath\nclar 0\nquestion\n"
    "T -100000 rede\nT -100000 internet\nT -100000 conexao\nT -100000 ip\n"
    "T -100000 conectado\nE\n"
    /* L5 clear screen (read_only) */
    "L 5\nprior -100000\nnegdenom -1000000\naction shell_command\ncommand mess\n"
    "risk read_only\npath\nclar 0\nquestion\n"
    "T -100000 limpar\nT -100000 limpe\nT -100000 limpa\nT -100000 tela\nE\n"
    /* L6 help (read_only) */
    "L 6\nprior -100000\nnegdenom -1000000\naction shell_command\ncommand help-any\n"
    "risk read_only\npath\nclar 0\nquestion\n"
    "T -100000 ajuda\nT -100000 comandos\nT -100000 socorro\nT -100000 disponiveis\nE\n"
    /* L7 make dir (write_file) */
    "L 7\nprior -100000\nnegdenom -1000000\naction dir_create\ncommand mkdir\n"
    "risk write_file\npath\nclar 0\nquestion\n"
    "T -100000 criar\nT -100000 cria\nT -100000 crie\nT -100000 pasta\n"
    "T -100000 diretorio\nT -100000 nova\nE\n"
    /* L8 make file (write_file) */
    "L 8\nprior -100000\nnegdenom -1000000\naction file_create\ncommand touch\n"
    "risk write_file\npath\nclar 0\nquestion\n"
    "T -100000 criar\nT -100000 cria\nT -100000 crie\nT -100000 arquivo\n"
    "T -100000 texto\nT -100000 novo\nE\n"
    /* L9 delete file (write_file + delete gate) */
    "L 9\nprior -100000\nnegdenom -1000000\naction file_delete\ncommand kill-file\n"
    "risk write_file\npath\nclar 0\nquestion\n"
    "T -100000 deletar\nT -100000 apagar\nT -100000 excluir\nT -100000 remova\nE\n";
#endif /* !CAPYOS_CAPYAI_EMBED_MODEL */

#ifdef CAPYOS_CAPYAI_EMBED_MODEL
/* Trained CapyOS model artifact embedded from ../CapyAI/artifacts by the
 * Makefile (objcopy -> .rodata). Accessed RIP-relative like embedded_progs. */
extern const uint8_t _binary_capyai_model_start[];
extern const uint8_t _binary_capyai_model_end[];
const char *capyai_builtin_model(size_t *out_len) {
    const uint8_t *start;
    const uint8_t *end;
    __asm__ volatile("lea _binary_capyai_model_start(%%rip), %0" : "=r"(start));
    __asm__ volatile("lea _binary_capyai_model_end(%%rip), %0" : "=r"(end));
    if (out_len) *out_len = (size_t)(end - start);
    return (const char *)start;
}
#else
const char *capyai_builtin_model(size_t *out_len) {
    if (out_len) *out_len = sizeof(CAPYAI_DEFAULT_MODEL) - 1u;
    return CAPYAI_DEFAULT_MODEL;
}
#endif

/* Dispatch an allowed command line through the normal shell command runner.
 * Returns the command's handler rc, or -1 if the command is unknown. */
static int capyai_dispatch(void *opaque, const char *command) {
    struct shell_context *ctx = (struct shell_context *)opaque;
    char line[192];
    char *argv[SHELL_MAX_ARGS];
    int argc;
    const struct shell_command *cmd;
    size_t i = 0u;
    for (; command[i] && i + 1u < sizeof(line); ++i) line[i] = command[i];
    line[i] = '\0';
    argc = shell_parse_line(line, argv, SHELL_MAX_ARGS);
    if (argc == 0) return -1;
    cmd = shell_find_command(argv[0]);
    if (!cmd) return -1;
    return cmd->handler(ctx, argc, argv);
}

static int capyai_action_equal(const char *value, const char *literal) {
    size_t i = 0u;
    if (!value || !literal) return 0;
    while (value[i] && literal[i] && value[i] == literal[i]) ++i;
    return value[i] == '\0' && literal[i] == '\0';
}

static int capyai_typed_dispatch(void *opaque,
                                 const struct capy_ai_output *tool_call,
                                 char *detail, size_t detail_size) {
    if (!tool_call) return 127;
    if (capyai_action_equal(tool_call->action, "file_read") ||
        capyai_action_equal(tool_call->action, "dir_list") ||
        capyai_action_equal(tool_call->action, "dir_find") ||
        capyai_action_equal(tool_call->action, "dir_create") ||
        capyai_action_equal(tool_call->action, "dir_delete") ||
        capyai_action_equal(tool_call->action, "file_create") ||
        capyai_action_equal(tool_call->action, "file_edit_text") ||
        capyai_action_equal(tool_call->action, "file_move") ||
        capyai_action_equal(tool_call->action, "file_copy") ||
        capyai_action_equal(tool_call->action, "file_delete")) {
        return capyai_native_file_dispatch(opaque, tool_call, detail,
                                           detail_size);
    }
    if (capyai_action_equal(tool_call->action, "net_status") ||
        capyai_action_equal(tool_call->action, "pkg_list") ||
        capyai_action_equal(tool_call->action, "pkg_install") ||
        capyai_action_equal(tool_call->action, "pkg_remove") ||
        capyai_action_equal(tool_call->action, "system_info") ||
        capyai_action_equal(tool_call->action, "system_customize")) {
        return capyai_native_ops_dispatch(opaque, tool_call, detail,
                                          detail_size);
    }
    return capyai_native_system_dispatch(opaque, tool_call, detail,
                                         detail_size);
}

static void capyai_process(struct shell_context *ctx, const char *intent,
                           const struct capyai_perms *perms) {
    struct capyai_plan plan;
    struct capyai_exec_result result;
    char summary[CAPYAI_SUMMARY_MAX];
    size_t mlen = 0u;
    const char *model = capyai_builtin_model(&mlen);
    struct capyai_session task_session;
    size_t i;
    for (i = 0u; i < sizeof(task_session); ++i)
        ((unsigned char *)&task_session)[i] = 0u;
    if (ctx && ctx->session) {
        for (i = 0u; ctx->session->assistant_last_file[i] &&
                     i + 1u < sizeof(task_session.last_file); ++i) {
            task_session.last_file[i] = ctx->session->assistant_last_file[i];
        }
        task_session.last_file[i] = '\0';
        task_session.turns = ctx->session->assistant_turns;
    }
    (void)capyai_execute_intent_v2(
        model, mlen, intent, "capy", "capysh", perms,
        &task_session, capyai_dispatch, ctx,
        capyai_typed_dispatch, ctx, &plan, &result);
    if (ctx && ctx->session) {
        for (i = 0u; task_session.last_file[i] &&
                     i + 1u < sizeof(ctx->session->assistant_last_file); ++i) {
            ctx->session->assistant_last_file[i] = task_session.last_file[i];
        }
        ctx->session->assistant_last_file[i] = '\0';
        ctx->session->assistant_turns = task_session.turns;
    }
    capyai_summary(&plan, &result, summary, sizeof(summary));
    shell_print("[capyai] ");
    shell_print(summary);
    shell_newline();
}

static void capyai_collect(int argc, char **argv, struct capyai_perms *perms,
                           char *intent, size_t intent_size) {
    size_t len = 0u;
    intent[0] = '\0';
    for (int i = 1; i < argc; ++i) {
        const char *a = argv[i];
        if (shell_string_equal(a, "--yes")) { perms->allow_write = 1; continue; }
        if (shell_string_equal(a, "--allow-delete")) { perms->allow_delete = 1; continue; }
        if (shell_string_equal(a, "--allow-system-change")) { perms->allow_system_change = 1; continue; }
        /* append this token to the intent */
        if (len > 0u && len + 1u < intent_size) intent[len++] = ' ';
        for (size_t j = 0u; a[j] && len + 1u < intent_size; ++j) intent[len++] = a[j];
        intent[len] = '\0';
    }
}

#if defined(CAPYOS_HAVE_FUNCTIONGEMMA) && defined(CAPYOS_FUNCTIONGEMMA_SMOKE)
static int fetch_model_fixture(void *opaque, const char *asset, void *out,
                               size_t capacity, size_t *bytes) {
    unsigned *requests = opaque;
    static const char origin[] = "http://10.0.2.2:18082/";
    char url[160];
    const size_t len = strlen(asset);
    if (sizeof(origin) + len > sizeof(url))
        return -1;
    memcpy(url, origin, sizeof(origin) - 1);
    memcpy(url + sizeof(origin) - 1, asset, len + 1);
    if (++*requests <= 2 || *requests % 16 == 0) {
        shell_print("[capyai-model-smoke] fetching ");
        shell_print(asset);
        shell_print("\n");
    }
    const uint64_t start = pit_ticks();
    const int rc = http_download(url, out, capacity, bytes);
    if (*requests <= 2 || *requests % 16 == 0) {
        shell_print("[capyai-model-smoke] transfer ticks=");
        shell_print_number((uint32_t)(pit_ticks() - start));
        shell_print(" bytes=");
        shell_print_number((uint32_t)*bytes);
        shell_newline();
    }
    return rc;
}

static int capyai_model_smoke(int stage) {
    if (stage) {
        shell_print("[capyai-model-smoke] preparing store\n");
        const size_t bytes = capyai_fg_store_buffer_bytes();
        void *buffer = kalloc(bytes);
        if (!buffer) {
            shell_print("[capyai-model-smoke] no staging memory\n");
            return 1;
        }
        struct session_context *previous = session_active();
        session_set_active(NULL);
        unsigned requests = 0;
        const int rc = capyai_fg_store_stage(fetch_model_fixture, &requests, buffer, bytes);
        session_set_active(previous);
        kfree(buffer);
        if (rc != CAPYAI_FG_STAGE_OK) {
            if (rc == CAPYAI_FG_STAGE_FETCH) shell_print("[capyai-model-smoke] fetch failed\n");
            else if (rc == CAPYAI_FG_STAGE_INTEGRITY) shell_print("[capyai-model-smoke] asset integrity failed\n");
            else if (rc == CAPYAI_FG_STAGE_CAPACITY) shell_print("[capyai-model-smoke] insufficient volume\n");
            else shell_print("[capyai-model-smoke] staging failed\n");
            return 1;
        }
        shell_print("[capyai-model-smoke] store sealed\n");
    }
    const char greeting[] = "Oi";
    int16_t bins[CAPYAI_FG_LEXICAL_BINS] = {0};
    uint8_t hash[4], rank[CAPYAI_FG_RANK_SIZE];
    if (blake2b(hash, sizeof(hash), NULL, 0, (const uint8_t *)"oi", 2) != 0)
        return 1;
    const uint32_t gram = hash[0] | (uint32_t)hash[1] << 8 |
                         (uint32_t)hash[2] << 16 | (uint32_t)hash[3] << 24;
    bins[gram % CAPYAI_FG_LEXICAL_BINS] = gram > UINT32_C(2147483648) ? 1 : -1;
    const uint32_t flags = (1u << 5) | (1u << 8) | (1u << 12);
    struct capyai_fg_runtime_stats st;
    uint32_t infer1_ticks = 0u, infer2_ticks = 0u;
    capyai_fg_window_opened();
    if (capyai_fg_warmup() != 0) {
        capyai_fg_window_closed();
        shell_print("[capyai-model-smoke] worker failed\n");
        return 1;
    }
    if (capyai_fg_infer(greeting, sizeof(greeting) - 1, bins, flags, rank) != 0) {
        capyai_fg_window_closed();
        shell_print("[capyai-model-smoke] worker failed\n");
        return 1;
    }
    if (rank[0] != 19u) {
        capyai_fg_window_closed();
        shell_print("[capyai-model-smoke] wrong rank\n");
        return 1;
    }
    capyai_fg_stats_get(&st);
    infer1_ticks = (uint32_t)st.last_infer_ticks;
    if (capyai_fg_infer(greeting, sizeof(greeting) - 1, bins, flags, rank) != 0) {
        capyai_fg_window_closed();
        shell_print("[capyai-model-smoke] worker failed\n");
        return 1;
    }
    if (rank[0] != 19u) {
        capyai_fg_window_closed();
        shell_print("[capyai-model-smoke] wrong rank\n");
        return 1;
    }
    capyai_fg_stats_get(&st);
    infer2_ticks = (uint32_t)st.last_infer_ticks;
    capyai_fg_window_closed();
    capyai_fg_stats_get(&st);
    shell_print("[capyai-model-smoke] telemetry pre_open_mib=");
    shell_print_number((uint32_t)(st.pre_open_free_bytes / (1024u * 1024u)));
    shell_print(" warm_mib=");
    shell_print_number((uint32_t)(st.warm_free_bytes / (1024u * 1024u)));
    shell_print(" post_close_mib=");
    shell_print_number((uint32_t)(st.post_close_free_bytes / (1024u * 1024u)));
    shell_print(" warmup_ticks=");
    shell_print_number((uint32_t)st.warmup_ticks);
    shell_print(" infer1_ticks=");
    shell_print_number(infer1_ticks);
    shell_print(" infer2_ticks=");
    shell_print_number(infer2_ticks);
    shell_newline();
    shell_print("[capyai-model-smoke] ring3 no_action OK\n");
    return 0;
}
#endif

static int cmd_capyai(struct shell_context *ctx, int argc, char **argv) {
    struct capyai_perms perms = {0, 0, 0};
    char intent[256];

#if defined(CAPYOS_HAVE_FUNCTIONGEMMA) && defined(CAPYOS_FUNCTIONGEMMA_SMOKE)
    if (argc == 2 && shell_string_equal(argv[1], "--model-stage-smoke"))
        return capyai_model_smoke(1);
    if (argc == 2 && shell_string_equal(argv[1], "--model-read-smoke"))
        return capyai_model_smoke(0);
#ifndef CAPYOS_PROFILE_CORE_ONLY
    if (argc == 2 && shell_string_equal(argv[1], "--gui-plan-smoke")) {
        capyai_chat_gui_plan_smoke_arm();
        (void)desktop_launch_capyai();
        return desktop_runtime_start(ctx);
    }
#endif
#endif

    if (shell_help_requested(argc, argv)) {
        shell_print("Uso: capyai <pedido>            (uma pergunta)\n");
        shell_print("     capyai                     (chat interativo; 'sair' encerra)\n");
        shell_print("Flags: --yes (escrita), --allow-delete, --allow-system-change\n");
        return 0;
    }

    capyai_collect(argc, argv, &perms, intent, sizeof(intent));

    if (intent[0] != '\0') {
        capyai_process(ctx, intent, &perms);
        return 0;
    }

#ifndef CAPYOS_PROFILE_CORE_ONLY
    /* The graphical terminal invokes command handlers synchronously from a
     * window callback while the compositor frame guard is held. Entering the
     * blocking TTY readline loop here would prevent that callback from ever
     * returning and pin the entire desktop. Open/focus the graphical chat and
     * return instead; interactive readline remains valid on the text console. */
    if (desktop_is_active()) {
        if (desktop_launch_capyai() != 0) {
            shell_print_error("CapyAI nao abriu: memoria de superficie insuficiente.");
            return 1;
        }
        shell_print("CapyAI grafico aberto.\n");
        return 0;
    }
#endif

    /* interactive chat */
    shell_print("CapyAI: assistente do sistema. Escreva um pedido ('sair' encerra).\n");
    for (;;) {
        char line[256];
        size_t n;
        shell_print("capyai> ");
        n = tty_readline(line, sizeof(line));
        if (n == 0u) continue;
        if (shell_string_equal(line, "sair") || shell_string_equal(line, "exit") ||
            shell_string_equal(line, "bye")) {
            break;
        }
        capyai_process(ctx, line, &perms);
    }
    return 0;
}

/* ── boot self-test (smoke) ────────────────────────────────────────────
 * Emits markers to the kernel debug console (port 0xE9) proving the full
 * pipeline runs at runtime: inference (capy-ai-core) + risk gates + PT-BR
 * summary. Driven by the `smoke-x64-capyai` target (-DCAPYOS_SMOKE_CAPYAI).
 * Self-contained port write so it needs no arch-internal header. */
static void capyai_dbg(const char *s) {
    for (; s && *s; ++s) {
        __asm__ volatile("outb %0, %1" : : "a"((uint8_t)*s), "Nd"((uint16_t)0xE9));
    }
}

void capyai_selftest_run(void) {
    struct capyai_plan plan;
    struct capyai_perms none = {0, 0, 0};
    struct capyai_perms wr = {1, 0, 0};
    struct capyai_session sess;
    char summary[CAPYAI_SUMMARY_MAX];
    size_t mlen = 0u;
    const char *model = capyai_builtin_model(&mlen);
    size_t i;
    for (i = 0u; i < sizeof(sess); ++i) ((char *)&sess)[i] = 0;

    capyai_dbg("[capyai-smoke] begin\n");

    /* read-only intent -> ALLOWED regardless of perms, command = list */
    capyai_plan(model, mlen, "liste os arquivos da pasta",
                "capy", "capysh", &none, &sess, &plan);
    capyai_dbg("[capyai-smoke] ro command=");
    capyai_dbg(plan.out.command);
    capyai_dbg(plan.decision == CAPYAI_DECISION_ALLOWED ? " decision=allowed\n"
                                                        : " decision=other\n");
    capyai_summary(&plan, NULL, summary, sizeof(summary));
    capyai_dbg("[capyai-smoke] summary=");
    capyai_dbg(summary);
    capyai_dbg("\n");

    /* write intent, no perms -> BLOCKED_RISK */
    capyai_plan(model, mlen, "criar uma pasta chamada teste",
                "capy", "capysh", &none, &sess, &plan);
    capyai_dbg(plan.decision == CAPYAI_DECISION_BLOCKED_RISK
                   ? "[capyai-smoke] write-noperm=blocked\n"
                   : "[capyai-smoke] write-noperm=other\n");

    /* write intent, --yes -> ALLOWED, command = mkdir */
    capyai_plan(model, mlen, "criar uma pasta chamada teste",
                "capy", "capysh", &wr, &sess, &plan);
    capyai_dbg("[capyai-smoke] write-perm command=");
    capyai_dbg(plan.out.command);
    capyai_dbg(plan.decision == CAPYAI_DECISION_ALLOWED ? " decision=allowed\n"
                                                        : " decision=other\n");
    /* v1 slot extraction: "chamada teste" -> path "teste" */
    capyai_dbg("[capyai-smoke] slot path=");
    capyai_dbg(plan.out.path[0] ? plan.out.path : "(none)");
    capyai_dbg("\n");

    capyai_dbg("[capyai-smoke] OK\n");
}

#else /* !CAPYOS_HAVE_CAPYAI */

static int cmd_capyai(struct shell_context *ctx, int argc, char **argv) {
    (void)ctx;
    (void)argc;
    (void)argv;
    shell_print_error("Modulo de IA (capyai) nao esta disponivel nesta build.");
    shell_print("Compile com o repo irmao ../CapyAI presente para habilitar.\n");
    return 1;
}

#endif /* CAPYOS_HAVE_CAPYAI */

int capyai_command_register(struct shell_command *slot) {
    if (!slot) return -1;
    slot->name = "capyai";
    slot->handler = cmd_capyai;
    return 0;
}
