/* Typed CapyAI native operations adapter for network, packages, system info,
 * and customization settings. Runs directly against kernel/service APIs without
 * serializing shell command text.
 */
#include "services/capyai.h"

#include "auth/privilege.h"
#include "auth/user.h"
#include "auth/user_prefs.h"
#include "core/system_init.h"
#include "drivers/input/keyboard.h"
#include "kernel/task_iter.h"
#include "lang/localization.h"
#include "memory/kmem.h"
#include "memory/pmm.h"
#include "net/stack.h"
#include "services/capypkg.h"
#include "shell/core.h"

static int ops_streq(const char *a, const char *b) {
    size_t i = 0u;
    if (!a || !b) return 0;
    while (a[i] && b[i] && a[i] == b[i]) ++i;
    return a[i] == '\0' && b[i] == '\0';
}

static void ops_append(char *dst, size_t cap, size_t *len, const char *src) {
    size_t i = 0u;
    if (!dst || !len || cap == 0u) return;
    while (src && src[i] && *len + 1u < cap) dst[(*len)++] = src[i++];
    dst[*len] = '\0';
}

static void ops_append_u64(char *dst, size_t cap, size_t *len, uint64_t val) {
    char tmp[24];
    int n = 0;
    if (val == 0u) { ops_append(dst, cap, len, "0"); return; }
    while (val > 0u && n < (int)sizeof(tmp)) {
        tmp[n++] = (char)('0' + (val % 10u));
        val /= 10u;
    }
    while (n > 0) {
        char ch[2];
        ch[0] = tmp[--n];
        ch[1] = '\0';
        ops_append(dst, cap, len, ch);
    }
}

static const char *ops_normalize_theme(const char *name) {
    if (!name || !name[0]) return NULL;
    if (ops_streq(name, "capyos") || ops_streq(name, "dark")) return "capyos";
    if (ops_streq(name, "classic-modern") || ops_streq(name, "classic") ||
        ops_streq(name, "light") || ops_streq(name, "ubuntu7"))
        return "classic-modern";
    if (ops_streq(name, "ocean")) return "ocean";
    if (ops_streq(name, "forest")) return "forest";
    if (ops_streq(name, "love") || ops_streq(name, "rosa") ||
        ops_streq(name, "pink"))
        return "love";
    if (ops_streq(name, "high-contrast")) return "high-contrast";
    return NULL;
}

static int ops_net_status(char *detail, size_t size) {
    struct net_stack_status st;
    char ip[16], gw[16], dns[16];
    size_t len = 0u;
    if (net_stack_status(&st) != 0) {
        ops_append(detail, size, &len, "pilha de rede indisponivel");
        return -1;
    }
    net_ipv4_format(st.ipv4.addr, ip);
    net_ipv4_format(st.ipv4.gateway, gw);
    net_ipv4_format(st.ipv4.dns, dns);
    ops_append(detail, size, &len, st.ready ? "rede ativa (" : "rede inativa (");
    ops_append(detail, size, &len, net_driver_name(st.nic.kind));
    ops_append(detail, size, &len, ") ip=");
    ops_append(detail, size, &len, ip);
    ops_append(detail, size, &len, " gw=");
    ops_append(detail, size, &len, gw);
    ops_append(detail, size, &len, " dns=");
    ops_append(detail, size, &len, dns);
    return 0;
}

static int ops_packages(struct shell_context *ctx,
                        const struct capy_ai_output *call,
                        char *detail, size_t size) {
    const struct session_context *sess = shell_context_session(ctx);
    size_t len = 0u;
    if (ops_streq(call->action, "pkg_list")) {
        size_t installed = capypkg_installed_count();
        size_t avail = capypkg_available_count();
        ops_append(detail, size, &len, "instalados=");
        ops_append_u64(detail, size, &len, (uint64_t)installed);
        ops_append(detail, size, &len, " disponiveis=");
        ops_append_u64(detail, size, &len, (uint64_t)avail);
        if (installed > 0u) {
            ops_append(detail, size, &len, ": ");
            for (size_t i = 0u; i < installed && i < 6u; ++i) {
                struct capypkg_entry ent;
                if (capypkg_installed_get_at(i, &ent) == 0) {
                    if (i > 0u) ops_append(detail, size, &len, ", ");
                    ops_append(detail, size, &len, ent.name);
                }
            }
        }
        return 0;
    }
    if (!privilege_session_is_admin(sess)) {
        privilege_log_denied(call->action, session_user(sess));
        ops_append(detail, size, &len, "permissao negada: requer administrador");
        return 126;
    }
    if (!call->path[0]) return -1;
    int rc = ops_streq(call->action, "pkg_install")
                 ? capypkg_install(call->path)
                 : capypkg_remove(call->path);
    if (rc != CAPYPKG_OK) {
        ops_append(detail, size, &len, "capypkg: ");
        ops_append(detail, size, &len, capypkg_result_label(rc));
        return rc;
    }
    ops_append(detail, size, &len,
               ops_streq(call->action, "pkg_install") ? "pacote instalado: "
                                                      : "pacote removido: ");
    ops_append(detail, size, &len, call->path);
    return 0;
}

static int ops_system_info(struct shell_context *ctx,
                           const struct capy_ai_output *call,
                           char *detail, size_t size) {
    size_t len = 0u;
    if (ops_streq(call->command, "print-mem")) {
        struct pmm_stats ps;
        pmm_stats_get(&ps);
        ops_append(detail, size, &len, "RAM livre=");
        ops_append_u64(detail, size, &len, ps.free_bytes / (1024u * 1024u));
        ops_append(detail, size, &len, " MiB de ");
        ops_append_u64(detail, size, &len, (ps.total_pages * PMM_PAGE_SIZE) / (1024u * 1024u));
        ops_append(detail, size, &len, " MiB (heap=");
        ops_append_u64(detail, size, &len, (uint64_t)(kheap_used() / 1024u));
        ops_append(detail, size, &len, " KiB)");
        return 0;
    }
    if (ops_streq(call->command, "print-tasks")) {
        struct task_iter it;
        struct task_stats st;
        uint32_t count = 0u;
        ops_append(detail, size, &len, "tarefas: ");
        for (int ok = task_iter_first(&it, &st); ok; ok = task_iter_next(&it, &st)) {
            if (count > 0u) ops_append(detail, size, &len, ", ");
            if (count < 8u) ops_append(detail, size, &len, st.name);
            count++;
        }
        ops_append(detail, size, &len, " (total=");
        ops_append_u64(detail, size, &len, count);
        ops_append(detail, size, &len, ")");
        return 0;
    }
    if (ops_streq(call->command, "mypath")) {
        const struct session_context *sess = shell_context_session(ctx);
        const char *cwd = session_cwd(sess);
        ops_append(detail, size, &len, "diretorio atual: ");
        ops_append(detail, size, &len, cwd ? cwd : "/");
        return 0;
    }
    if (ops_streq(call->command, "list-users")) {
        char *db = NULL;
        size_t db_len = 0u;
        size_t line_start = 0u;
        uint32_t count = 0u;
        if (shell_read_file(USER_DB_PATH, &db, &db_len) != 0 || !db) {
            ops_append(detail, size, &len, "nao foi possivel ler usuarios");
            return -1;
        }
        ops_append(detail, size, &len, "usuarios: ");
        for (size_t i = 0u; i <= db_len; ++i) {
            if (i == db_len || db[i] == '\n') {
                if (i > line_start) {
                    size_t sep = line_start;
                    char name[USER_NAME_MAX];
                    size_t nlen;
                    while (sep < i && db[sep] != ':') ++sep;
                    nlen = sep - line_start;
                    if (nlen > 0u && nlen < sizeof(name)) {
                        for (size_t k = 0u; k < nlen; ++k) name[k] = db[line_start + k];
                        name[nlen] = '\0';
                        if (count > 0u) ops_append(detail, size, &len, ", ");
                        ops_append(detail, size, &len, name);
                        count++;
                    }
                }
                line_start = i + 1u;
            }
        }
        kfree(db);
        return 0;
    }
    return -1;
}

static int ops_customize(struct shell_context *ctx,
                         const struct capy_ai_output *call,
                         char *detail, size_t size) {
    struct session_context *sess = shell_context_session(ctx);
    size_t len = 0u;
    if (ops_streq(call->command, "set-language")) {
        const char *lang = localization_normalize_language(call->path);
        const struct user_record *user = session_user(sess);
        if (!lang) {
            ops_append(detail, size, &len, "idioma invalido (use pt-BR, en ou es)");
            return -1;
        }
        if (sess) {
            shell_copy(sess->prefs.language, sizeof(sess->prefs.language), lang);
            if (user) (void)user_prefs_save_language(user, lang);
        }
        ops_append(detail, size, &len, "idioma alterado para ");
        ops_append(detail, size, &len, lang);
        return 0;
    }
    if (!privilege_session_is_admin(sess)) {
        privilege_log_denied(call->command, session_user(sess));
        ops_append(detail, size, &len, "permissao negada: requer administrador");
        return 126;
    }
    if (ops_streq(call->command, "set-theme")) {
        const char *theme = ops_normalize_theme(call->path);
        struct system_settings *mut =
            (struct system_settings *)shell_context_settings(ctx);
        if (!theme) {
            ops_append(detail, size, &len, "tema desconhecido");
            return -1;
        }
        if (mut) {
            shell_copy(mut->theme, sizeof(mut->theme), theme);
            system_apply_theme(mut);
        }
        (void)system_save_theme(theme);
        ops_append(detail, size, &len, "tema alterado para ");
        ops_append(detail, size, &len, theme);
        return 0;
    }
    if (ops_streq(call->command, "set-keyboard")) {
        if (keyboard_set_layout_by_name(call->path) != 0) {
            ops_append(detail, size, &len, "layout de teclado desconhecido");
            return -1;
        }
        (void)system_save_keyboard_layout(call->path);
        ops_append(detail, size, &len, "teclado alterado para ");
        ops_append(detail, size, &len, call->path);
        return 0;
    }
    return -1;
}

int capyai_native_ops_dispatch(void *opaque,
                               const struct capy_ai_output *tool_call,
                               char *detail, size_t detail_size) {
    struct shell_context *ctx = (struct shell_context *)opaque;
    if (!tool_call || !detail || detail_size == 0u ||
        !capyai_typed_dispatch_valid(tool_call))
        return -1;
    detail[0] = '\0';
    if (ops_streq(tool_call->action, "net_status"))
        return ops_net_status(detail, detail_size);
    if (ops_streq(tool_call->action, "pkg_list") ||
        ops_streq(tool_call->action, "pkg_install") ||
        ops_streq(tool_call->action, "pkg_remove"))
        return ops_packages(ctx, tool_call, detail, detail_size);
    if (ops_streq(tool_call->action, "system_info"))
        return ops_system_info(ctx, tool_call, detail, detail_size);
    if (ops_streq(tool_call->action, "system_customize"))
        return ops_customize(ctx, tool_call, detail, detail_size);
    return -1;
}
