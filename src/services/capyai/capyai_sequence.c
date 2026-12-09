/* Shared CapyAI multi-step TaskPlan v1 sequence planner and verified executor.
 *
 * Proposes ordered concrete steps + SHA-256 plan_digest before any side effect,
 * then executes step-by-step against a caller-issued capyai_capability_grant_v1.
 */
#include "services/capyai.h"
#ifdef CAPYOS_HAVE_FUNCTIONGEMMA
#include "services/capyai_model_worker.h"
#endif

static uint64_t g_sequence_serial = 1u;

static void seq_zero(void *ptr, size_t size) {
    unsigned char *p = (unsigned char *)ptr;
    for (size_t i = 0u; ptr && i < size; ++i) p[i] = 0u;
}

static void seq_copy(char *dst, size_t dst_size, const char *src) {
    size_t i = 0u;
    if (!dst || dst_size == 0u) return;
    while (src && src[i] && i + 1u < dst_size) { dst[i] = src[i]; ++i; }
    dst[i] = '\0';
}

static int seq_streq(const char *a, const char *b) {
    size_t i = 0u;
    if (!a || !b) return 0;
    while (a[i] && b[i] && a[i] == b[i]) ++i;
    return a[i] == '\0' && b[i] == '\0';
}

static void seq_append(char *dst, size_t cap, size_t *len, const char *src) {
    if (!dst || !len || cap == 0u) return;
    while (src && *src && *len + 1u < cap) dst[(*len)++] = *src++;
    dst[*len] = '\0';
}

static void seq_append_uint(char *dst, size_t cap, size_t *len, uint32_t v) {
    char tmp[12];
    int n = 0;
    if (v == 0u) { seq_append(dst, cap, len, "0"); return; }
    while (v > 0u && n < (int)sizeof(tmp)) {
        tmp[n++] = (char)('0' + (v % 10u));
        v /= 10u;
    }
    while (n > 0) {
        char ch[2];
        ch[0] = tmp[--n];
        ch[1] = '\0';
        seq_append(dst, cap, len, ch);
    }
}

static char seq_lower(char c) {
    return (c >= 'A' && c <= 'Z') ? (char)(c + ('a' - 'A')) : c;
}

static int seq_word_char(unsigned char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') || c == '_' || c >= 0x80u;
}

static int seq_has_word(const char *hay, const char *word) {
    size_t i, j, hn = 0u, wn = 0u;
    if (!hay || !word) return 0;
    while (hay[hn]) ++hn;
    while (word[wn]) ++wn;
    if (wn == 0u || hn < wn) return 0;
    for (i = 0u; i + wn <= hn; ++i) {
        if (i > 0u && seq_word_char((unsigned char)hay[i - 1u])) continue;
        if (i + wn < hn && seq_word_char((unsigned char)hay[i + wn])) continue;
        for (j = 0u; j < wn; ++j) {
            if (seq_lower(hay[i + j]) != seq_lower(word[j])) break;
        }
        if (j == wn) return 1;
    }
    return 0;
}

static int seq_text_ext(const char *s, size_t n) {
    static const char *const exts[] = {
        ".txt", ".md", ".log", ".csv", ".json", ".ini", ".conf"
    };
    if (!s || n < 5u || n >= CAPY_AI_STR_MAX ||
        s[0] == '.' || s[0] == '/' || s[0] == '-') return 0;
    for (size_t i = 0u; i < n; ++i) {
        if (s[i] == '\\' || (unsigned char)s[i] >= 0x80u ||
            (s[i] == '/' && i + 1u < n &&
             (s[i + 1u] == '/' || s[i + 1u] == '.')))
            return 0;
    }
    for (size_t e = 0u; e < sizeof(exts) / sizeof(exts[0]); ++e) {
        size_t el = 0u, k = 0u;
        while (exts[e][el]) ++el;
        if (n <= el) continue;
        for (; k < el; ++k) {
            if (seq_lower(s[n - el + k]) != exts[e][k]) break;
        }
        if (k == el) return 1;
    }
    return 0;
}

static void seq_copy_range(char *dst, size_t cap, const char *src, size_t n) {
    size_t i = 0u;
    if (!dst || cap == 0u) return;
    while (src && i < n && i + 1u < cap) { dst[i] = src[i]; ++i; }
    dst[i] = '\0';
}

static void seq_set_step(struct capy_ai_output *st, const char *action,
                         const char *cmd, enum capy_ai_risk risk,
                         const char *path, const char *content) {
    seq_zero(st, sizeof(*st));
    seq_copy(st->action, sizeof(st->action), action);
    seq_copy(st->command, sizeof(st->command), cmd);
    st->risk = risk;
    if (path) seq_copy(st->path, sizeof(st->path), path);
    if (content) seq_copy(st->content, sizeof(st->content), content);
}

static int seq_parse_structured(const char *intent,
                                struct capy_ai_output *steps,
                                uint32_t *out_count, int *unsafe_or_bad) {
    char files[2][CAPYAI_PATH_MAX];
    char quote[CAPY_AI_STR_MAX];
    char dir[CAPYAI_PATH_MAX];
    char mask_buf[CAPY_AI_STR_MAX];
    const char *app = NULL;
    size_t nf = 0u, len = 0u;
    int has_quote = 0, has_dir_cmd, has_create, has_copy, has_append, has_open;
    if (!intent || !steps || !out_count) return 0;
    *out_count = 0u;
    files[0][0] = '\0';
    files[1][0] = '\0';
    quote[0] = '\0';
    dir[0] = '\0';
    while (intent[len]) ++len;
    if (len == 0u || len >= CAPY_AI_STR_MAX) {
        if (unsafe_or_bad) *unsafe_or_bad = 1;
        return 0;
    }
    seq_copy_range(mask_buf, sizeof(mask_buf), intent, len);
    for (size_t i = 0u; i < len;) {
        size_t delim = 0u;
        const char *close = NULL;
        if (intent[i] == '"') { delim = 1u; close = "\""; }
        else if (i + 1u < len && (unsigned char)intent[i] == 0xc2u &&
                 (unsigned char)intent[i + 1u] == 0xabu) {
            delim = 2u;
            close = "\xc2\xbb";
        }
        if (close) {
            size_t j = i + delim;
            while (j + delim <= len) {
                size_t m = 0u;
                while (m < delim && intent[j + m] == close[m]) ++m;
                if (m == delim) break;
                ++j;
            }
            if (j + delim > len) {
                if (unsafe_or_bad) *unsafe_or_bad = 1;
                return 0;
            }
            if (!has_quote && j > i + delim) {
                seq_copy_range(quote, sizeof(quote), intent + i + delim,
                               j - (i + delim));
                has_quote = 1;
            }
            for (size_t k = i; k < j + delim; ++k) mask_buf[k] = ' ';
            i = j + delim;
            continue;
        }
        unsigned char c = (unsigned char)intent[i];
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.' ||
            c == '/') {
            size_t s = i;
            while (i < len) {
                unsigned char ch = (unsigned char)intent[i];
                if (!((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                      (ch >= '0' && ch <= '9') || ch == '_' || ch == '-' ||
                      ch == '.' || ch == '/')) break;
                ++i;
            }
            size_t e = i;
            while (e > s && intent[e - 1u] == '.') --e;
            for (size_t p = s; p + 1u < e; ++p) {
                if (intent[p] == '.' && intent[p + 1u] == '.') {
                    if (unsafe_or_bad) *unsafe_or_bad = 1;
                    return 0;
                }
            }
            if (seq_text_ext(intent + s, e - s) && nf < 2u) {
                seq_copy_range(files[nf], sizeof(files[nf]), intent + s, e - s);
                ++nf;
            }
            continue;
        }
        ++i;
    }
    if (seq_has_word(mask_buf, "nao") || seq_has_word(mask_buf, "nunca") ||
        seq_has_word(mask_buf, "never")) return 0;
    if (nf > 0u) {
        size_t sl = 0u;
        while (files[0][sl] && files[0][sl] != '/') ++sl;
        if (files[0][sl] == '/') seq_copy_range(dir, sizeof(dir), files[0], sl);
    }
    has_dir_cmd = (seq_has_word(mask_buf, "pasta") ||
                   seq_has_word(mask_buf, "diretorio") ||
                   seq_has_word(mask_buf, "folder")) && dir[0] != '\0';
    has_create = seq_has_word(mask_buf, "crie") || seq_has_word(mask_buf, "criar") ||
                 seq_has_word(mask_buf, "gere") || seq_has_word(mask_buf, "salve") ||
                 seq_has_word(mask_buf, "create");
    has_copy = seq_has_word(mask_buf, "copie") || seq_has_word(mask_buf, "copiar") ||
               seq_has_word(mask_buf, "duplique") || seq_has_word(mask_buf, "copy");
    has_append = seq_has_word(mask_buf, "acrescente") ||
                 seq_has_word(mask_buf, "adicione") ||
                 seq_has_word(mask_buf, "inclua") || seq_has_word(mask_buf, "edite") ||
                 seq_has_word(mask_buf, "append");
    has_open = seq_has_word(mask_buf, "abra") || seq_has_word(mask_buf, "abrir") ||
               seq_has_word(mask_buf, "inicie") || seq_has_word(mask_buf, "open");
    if (has_open) {
        if (seq_has_word(mask_buf, "editor")) app = "editor";
        else if (seq_has_word(mask_buf, "calculadora") ||
                 seq_has_word(mask_buf, "calculator")) app = "calculator";
        else if (seq_has_word(mask_buf, "navegador") ||
                 seq_has_word(mask_buf, "browser")) app = "browser";
        else if (seq_has_word(mask_buf, "terminal")) app = "terminal";
    }
    if (has_dir_cmd && has_create && nf == 1u) {
        seq_set_step(&steps[0], "dir_create", "mkdir", CAPY_AI_RISK_WRITE_FILE,
                     dir, "");
        seq_set_step(&steps[1], "file_create", "touch", CAPY_AI_RISK_WRITE_FILE,
                     files[0], quote);
        *out_count = 2u;
        if (app) {
            seq_set_step(&steps[2], "app_open", "app-open", CAPY_AI_RISK_READ_ONLY,
                         app, seq_streq(app, "editor") ? files[0] : "");
            *out_count = 3u;
        }
        return 1;
    }
    if (!has_dir_cmd && has_create && nf == 1u && app) {
        seq_set_step(&steps[0], "file_create", "touch", CAPY_AI_RISK_WRITE_FILE,
                     files[0], quote);
        seq_set_step(&steps[1], "app_open", "app-open", CAPY_AI_RISK_READ_ONLY,
                     app, seq_streq(app, "editor") ? files[0] : "");
        *out_count = 2u;
        return 1;
    }
    if (has_copy && has_append && nf == 2u && has_quote) {
        seq_set_step(&steps[0], "file_copy", "clone", CAPY_AI_RISK_WRITE_FILE,
                     files[0], files[1]);
        seq_set_step(&steps[1], "file_edit_text", "file-edit",
                     CAPY_AI_RISK_WRITE_FILE, files[1], quote);
        *out_count = 2u;
        return 1;
    }
    return 0;
}

int capyai_plan_sequence_v1(const char *model_text, size_t model_len,
                            const char *intent, const char *platform,
                            const char *shell,
                            const struct capyai_session *session,
                            uint32_t user_id, uint64_t now_ms,
                            struct capyai_sequence_proposal_v1 *proposal,
                            struct capyai_plan *fallback_plan) {
    uint32_t count = 0u;
    int matched = 0, bad = 0;
    size_t slen = 0u;
    (void)model_len; (void)platform; (void)shell;
    if (!intent || !proposal) return -1;
    seq_zero(proposal, sizeof(*proposal));
    if (fallback_plan) seq_zero(fallback_plan, sizeof(*fallback_plan));
#ifdef CAPYOS_HAVE_FUNCTIONGEMMA
    if (model_text == capyai_builtin_model(NULL) && capyai_fg_available()) {
        matched = capyai_fg_plan_sequence_v1(intent, session, proposal->steps,
                                             CAPYAI_MAX_PLAN_STEPS, &count);
    }
#else
    (void)model_text; (void)session;
#endif
    if (!matched) matched = seq_parse_structured(intent, proposal->steps, &count, &bad);
    if (!matched && bad) {
        if (fallback_plan) {
            fallback_plan->decision = CAPYAI_DECISION_NEEDS_CLARIFICATION;
            seq_copy(fallback_plan->reason, sizeof(fallback_plan->reason),
                     "Caminho ou aspas invalidas na sequencia solicitada.");
        }
        return 0;
    }
    if (!matched || count < 2u || count > CAPYAI_MAX_PLAN_STEPS) return 0;
    for (uint32_t i = 0u; i < count; ++i) {
        uint32_t adapter = 0u;
        capyai_capability_mask_t caps = CAPYAI_CAP_NONE;
        if (!capyai_typed_dispatch_valid(&proposal->steps[i]) ||
            capyai_native_authority_v1(&proposal->steps[i], &adapter, &caps) != 0)
            return 0;
        proposal->required_capabilities |= caps;
    }
    if (capyai_plan_digest_v1(proposal->steps, count, proposal->plan_digest) != 0)
        return 0;
    proposal->step_count = count;
    proposal->task_meta.abi_version = CAPYAI_POLICY_ABI_V1;
    proposal->task_meta.struct_size = (uint32_t)sizeof(proposal->task_meta);
    proposal->task_meta.task_id = g_sequence_serial++;
    if (proposal->task_meta.task_id == 0u) proposal->task_meta.task_id = g_sequence_serial++;
    proposal->task_meta.plan_id = proposal->task_meta.task_id;
    proposal->task_meta.user_id = user_id;
    proposal->task_meta.step_index = 0u;
    proposal->task_meta.step_count = count;
    proposal->task_meta.status = CAPYAI_TASK_AWAITING_AUTHORIZATION;
    proposal->task_meta.required_capabilities = proposal->required_capabilities;
    proposal->task_meta.flags = CAPYAI_TASK_GENERATIVE_PROPOSAL;
    proposal->task_meta.created_at_ms = now_ms;
    proposal->task_meta.updated_at_ms = now_ms;
    proposal->task_meta.expires_at_ms = now_ms + 300000u;
    for (size_t i = 0u; i < CAPYAI_PLAN_DIGEST_SIZE; ++i)
        proposal->task_meta.plan_digest[i] = proposal->plan_digest[i];
    seq_append(proposal->summary, sizeof(proposal->summary), &slen, "Plano (");
    seq_append_uint(proposal->summary, sizeof(proposal->summary), &slen, count);
    seq_append(proposal->summary, sizeof(proposal->summary), &slen, " passos): ");
    for (uint32_t i = 0u; i < count; ++i) {
        if (i > 0u) seq_append(proposal->summary, sizeof(proposal->summary), &slen, "; ");
        seq_append_uint(proposal->summary, sizeof(proposal->summary), &slen, i + 1u);
        seq_append(proposal->summary, sizeof(proposal->summary), &slen, ") ");
        seq_append(proposal->summary, sizeof(proposal->summary), &slen,
                   proposal->steps[i].command);
        if (proposal->steps[i].path[0]) {
            seq_append(proposal->summary, sizeof(proposal->summary), &slen, " ");
            seq_append(proposal->summary, sizeof(proposal->summary), &slen,
                       proposal->steps[i].path);
        }
    }
    seq_append(proposal->summary, sizeof(proposal->summary), &slen,
               ". Clique Confirmar ou digite confirmar.");
    return 1;
}

static const char *seq_extract_last_file(const struct capy_ai_output *call,
                                         const struct capyai_exec_result *result) {
    static const char copied_prefix[] = "arquivo copiado: ";
    if (!call) return NULL;
    if (seq_streq(call->action, "file_create") ||
        seq_streq(call->action, "file_edit_text"))
        return call->path;
    if (seq_streq(call->action, "file_copy") && result) {
        size_t i = 0u;
        while (copied_prefix[i] && result->detail[i] == copied_prefix[i]) ++i;
        if (!copied_prefix[i] && result->detail[i]) return &result->detail[i];
        return call->content;
    }
    return NULL;
}

int capyai_execute_sequence_v1(struct capyai_sequence_proposal_v1 *proposal,
                               const struct capyai_capability_grant_v1 *grant,
                               uint64_t now_ms,
                               struct capyai_session *session,
                               capyai_typed_dispatch_fn dispatch, void *ctx,
                               struct capyai_policy_result_v1 *policy,
                               struct capyai_exec_result *result,
                               char *summary, size_t summary_size) {
    static const capyai_capability_mask_t mutation_caps =
        CAPYAI_CAP_WRITE | CAPYAI_CAP_EDIT | CAPYAI_CAP_DELETE |
        CAPYAI_CAP_PACKAGE_INSTALL | CAPYAI_CAP_PACKAGE_REMOVE |
        CAPYAI_CAP_SERVICE | CAPYAI_CAP_UPDATE |
        CAPYAI_CAP_SYSTEM_SETTINGS | CAPYAI_CAP_POWER |
        CAPYAI_CAP_USER | CAPYAI_CAP_SECURITY;
    size_t slen = 0u;
    if (!proposal || !grant || !dispatch || !policy || !result ||
        !summary || summary_size == 0u) return -1;
    seq_zero(result, sizeof(*result));
    summary[0] = '\0';
    if (proposal->step_count == 0u || proposal->step_count > CAPYAI_MAX_PLAN_STEPS)
        return -1;
    while (proposal->task_meta.step_index < proposal->step_count) {
        uint32_t idx = proposal->task_meta.step_index;
        const struct capy_ai_output *call = &proposal->steps[idx];
        struct capyai_tool_manifest_v1 tool;
        uint32_t adapter = 0u;
        capyai_capability_mask_t caps = CAPYAI_CAP_NONE;
        if (capyai_native_authority_v1(call, &adapter, &caps) != 0) {
            proposal->task_meta.status = CAPYAI_TASK_FAILED;
            seq_copy(summary, summary_size, "Ferramenta desconhecida no plano.");
            return -1;
        }
        seq_zero(&tool, sizeof(tool));
        tool.abi_version = CAPYAI_POLICY_ABI_V1;
        tool.struct_size = (uint32_t)sizeof(tool);
        tool.schema_version = 1u;
        tool.adapter_kind = adapter;
        tool.required_capabilities = caps;
        tool.flags = CAPYAI_TOOL_SUPPORTS_DRY_RUN;
        if ((caps & mutation_caps) != 0u) tool.flags |= CAPYAI_TOOL_MUTATING;
        if ((caps & CAPYAI_CAP_CRITICAL_MASK) != 0u)
            tool.flags |= CAPYAI_TOOL_REQUIRES_ELEVATION;
        tool.timeout_ms = 5000u;
        seq_copy(tool.name, sizeof(tool.name), call->action);
        seq_copy(tool.verifier, sizeof(tool.verifier),
                 "capyai.native.postcondition");
        if (capyai_execute_step_v1(&proposal->task_meta, proposal->steps,
                                   proposal->step_count, &tool, grant,
                                   now_ms + idx, dispatch, ctx, policy,
                                   result) != 0) {
            if (policy->decision != CAPYAI_POLICY_ALLOWED) {
                seq_copy(summary, summary_size, policy->reason[0]
                             ? policy->reason
                             : "Permissao insuficiente para executar o plano.");
            } else {
                seq_append(summary, summary_size, &slen, "Falha no passo ");
                seq_append_uint(summary, summary_size, &slen, idx + 1u);
                seq_append(summary, summary_size, &slen, ": ");
                seq_append(summary, summary_size, &slen,
                           result->detail[0] ? result->detail : call->command);
            }
            return -1;
        }
        const char *lf = seq_extract_last_file(call, result);
        if (session && lf && lf[0]) capyai_session_note_file(session, lf);
        if (proposal->task_meta.status == CAPYAI_TASK_VERIFIED) break;
    }
    if (session) session->turns++;
    seq_append(summary, summary_size, &slen, "Plano concluido (");
    seq_append_uint(summary, summary_size, &slen, proposal->step_count);
    seq_append(summary, summary_size, &slen, " passos).");
    if (result->detail[0]) {
        seq_append(summary, summary_size, &slen, " ");
        seq_append(summary, summary_size, &slen, result->detail);
    }
    return 0;
}
