/* Grounded lexical slot extraction for all 32 CapyOS FunctionGemma routes. */
#include "internal/capyai_model_route_internal.h"
#include "string.h"

int fg_word_byte(unsigned char byte)
{
    return byte >= 0x80 || (byte >= 'a' && byte <= 'z') ||
           (byte >= 'A' && byte <= 'Z') || (byte >= '0' && byte <= '9') ||
           byte == '_';
}

static int path_byte(unsigned char byte)
{
    return fg_word_byte(byte) || byte == '-' || byte == '.' ||
           byte == '/' || byte == '\\';
}

static int same_span(struct fg_span left, struct fg_span right)
{
    return left.size == right.size &&
           memcmp(left.start, right.start, left.size) == 0;
}

void fg_copy_span(char *out, size_t out_cap, struct fg_span span)
{
    size_t n = span.size;
    if (!out || out_cap == 0u) return;
    if (n >= out_cap) n = out_cap - 1u;
    if (n && span.start) memcpy(out, span.start, n);
    out[n] = '\0';
}

void fg_propose(struct capy_ai_output *out, const char *action,
                const char *command, enum capy_ai_risk risk,
                struct fg_span target)
{
    fg_copy_span(out->action, sizeof(out->action),
                 (struct fg_span){action, strlen(action)});
    fg_copy_span(out->command, sizeof(out->command),
                 (struct fg_span){command, strlen(command)});
    fg_copy_span(out->path, sizeof(out->path), target);
    out->risk = risk;
}

int fg_note_name(struct fg_span span)
{
    static const char *const exts[] = {
        ".txt", ".md", ".log", ".csv", ".json", ".ini", ".conf"
    };
    size_t matched = 0u;
    if (span.size < 4 || span.size >= CAPY_AI_STR_MAX ||
        span.start[0] == '.' || span.start[0] == '/' || span.start[0] == '-')
        return 0;
    for (size_t e = 0; e < sizeof(exts) / sizeof(exts[0]); ++e) {
        size_t elen = strlen(exts[e]);
        if (span.size <= elen) continue;
        const char *end = span.start + span.size - elen;
        size_t k = 0;
        for (; k < elen; ++k) {
            char c = end[k];
            if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
            if (c != exts[e][k]) break;
        }
        if (k == elen) { matched = elen; break; }
    }
    if (!matched) return 0;
    for (size_t i = 0; i < span.size; ++i) {
        const unsigned char c = (unsigned char)span.start[i];
        if (c == '\\' || c >= 0x80 ||
            (c == '/' && i + 1u < span.size &&
             (span.start[i + 1u] == '/' || span.start[i + 1u] == '.')))
            return 0;
    }
    return 1;
}

static int span_has_parent_traversal(struct fg_span span)
{
    for (size_t i = 0; i + 1u < span.size; ++i) {
        if (span.start[i] == '.' && span.start[i + 1u] == '.') return 1;
    }
    return 0;
}

static const char *quote_end(const char *start, const char *end, size_t *size)
{
    if (*start == '"') { *size = 1; return "\""; }
    if (end - start >= 2 && memcmp(start, "«", 2) == 0) { *size = 2; return "»"; }
    if (end - start >= 3 && memcmp(start, "“", 3) == 0) { *size = 3; return "”"; }
    return NULL;
}

static void extract_unquoted_text(const char *text, size_t bytes,
                                  struct fg_request_args *args)
{
    static const char *const markers[] = {
        " com texto ", " com o texto ", " escrito ", " contendo ",
        " with text ", " con texto ",
    };
    if (args->quotes > 0 || args->files == 0) return;
    for (size_t m = 0; m < sizeof(markers) / sizeof(markers[0]); ++m) {
        size_t mlen = strlen(markers[m]);
        for (size_t i = 0; i + mlen < bytes; ++i) {
            size_t j = 0;
            for (; j < mlen; ++j) {
                char c = text[i + j];
                if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
                if (c != markers[m][j]) break;
            }
            if (j == mlen) {
                size_t start = i + mlen, end = bytes;
                while (start < end && text[start] == ' ') ++start;
                while (end > start && (text[end - 1u] == ' ' || text[end - 1u] == '.'))
                    --end;
                if (end > start && end - start < CAPY_AI_STR_MAX) {
                    args->unquoted_text = (struct fg_span){text + start, end - start};
                    memset(args->syntax + start, ' ', end - start);
                    return;
                }
            }
        }
    }
}

void fg_collect_arguments(const char *text, size_t bytes,
                          struct fg_request_args *args)
{
    const char *end = text + bytes;
    memcpy(args->syntax, text, bytes);
    for (const char *p = text; p < end;) {
        size_t delimiter;
        const char *close = quote_end(p, end, &delimiter);
        if (close) {
            const char *begin = p + delimiter;
            const char *q = begin;
            while (end - q >= (ptrdiff_t)delimiter &&
                   memcmp(q, close, delimiter) != 0)
                ++q;
            if (end - q < (ptrdiff_t)delimiter) {
                args->unclosed_quote = 1;
                return;
            }
            const struct fg_span quote = {begin, (size_t)(q - begin)};
            if (quote.size &&
                (!args->quotes || !same_span(quote, args->quote[0])) &&
                (args->quotes < 2 || !same_span(quote, args->quote[1]))) {
                if (args->quotes < 2) args->quote[args->quotes] = quote;
                ++args->quotes;
            }
            memset(args->syntax + (p - text), ' ', (size_t)(q + delimiter - p));
            p = q + delimiter;
            continue;
        }
        if (!path_byte((unsigned char)*p)) { ++p; continue; }
        const char *start = p++;
        while (p < end && path_byte((unsigned char)*p) &&
               !quote_end(p, end, &delimiter)) ++p;
        struct fg_span token = {start, (size_t)(p - start)};
        while (token.size && start[token.size - 1] == '.') --token.size;
        if (span_has_parent_traversal(token)) args->unsafe_path = 1;
        if (fg_note_name(token)) {
            if (args->files < 2) args->file[args->files] = token;
            ++args->files;
        } else if (token.size > 11 && token.size < CAPYAI_PATH_MAX &&
                   memcmp(token.start, "org.capyos.", 11) == 0) {
            args->pkg = token;
        } else if (token.size > 6 && token.size < CAPY_AI_STR_MAX &&
                   memcmp(token.start, "pasta_", 6) == 0) {
            args->directory = token;
        }
    }
    extract_unquoted_text(text, bytes, args);
    /* If file[0] sits inside a subdirectory ("projetos/resumo.txt"), capture
     * its directory prefix when no explicit directory was captured yet. */
    if (!args->directory.size && args->files >= 1) {
        const char *s = args->file[0].start;
        for (size_t i = 0; i < args->file[0].size; ++i) {
            if (s[i] == '/') {
                args->directory = (struct fg_span){s, i};
                break;
            }
        }
    }
}

static struct fg_span first_word_after_ci(const char *text, size_t bytes,
                                          const char *prefix)
{
    size_t n = strlen(prefix);
    for (size_t i = 0; i + n < bytes; ++i) {
        if (i > 0 && fg_word_byte((unsigned char)text[i - 1])) continue;
        size_t j = 0;
        for (; j < n; ++j) {
            char c = text[i + j];
            if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
            if (c != prefix[j]) break;
        }
        if (j != n) continue;
        size_t s = i + n;
        while (s < bytes && text[s] == ' ') ++s;
        size_t e = s;
        while (e < bytes && (fg_word_byte((unsigned char)text[e]) ||
                             text[e] == '-' || text[e] == '.'))
            ++e;
        while (e > s && text[e - 1] == '.') --e;
        if (e > s && text[s] != '/') return (struct fg_span){text + s, e - s};
    }
    return (struct fg_span){0};
}

void fg_collect_directory_operation(const char *text, size_t bytes,
                                    struct fg_request_args *args)
{
    static const struct { const char *prefix; enum fg_route route; } forms[] = {
        {"crie a pasta ", FG_ROUTE_CREATE_DIR},
        {"crie uma pasta chamada ", FG_ROUTE_CREATE_DIR},
        {"crie uma pasta ", FG_ROUTE_CREATE_DIR},
        {"criar pasta ", FG_ROUTE_CREATE_DIR},
        {"criar diretorio ", FG_ROUTE_CREATE_DIR},
        {"create folder ", FG_ROUTE_CREATE_DIR},
        {"crea la carpeta ", FG_ROUTE_CREATE_DIR},
        {"exclua a pasta ", FG_ROUTE_DELETE_DIR},
        {"apague a pasta ", FG_ROUTE_DELETE_DIR},
        {"apague o diretorio ", FG_ROUTE_DELETE_DIR},
        {"remova a pasta ", FG_ROUTE_DELETE_DIR},
        {"deletar pasta ", FG_ROUTE_DELETE_DIR},
        {"deletar diretorio ", FG_ROUTE_DELETE_DIR},
        {"delete folder ", FG_ROUTE_DELETE_DIR},
    };
    for (size_t i = 0; i < sizeof(forms) / sizeof(forms[0]); ++i) {
        size_t n = strlen(forms[i].prefix);
        if (bytes < n) continue;
        size_t j = 0;
        for (; j < n; ++j) {
            char c = text[j];
            if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
            if (c != forms[i].prefix[j]) break;
        }
        if (j != n) continue;
        if (args->files == 0) args->directory_operation = forms[i].route;
        size_t s = n;
        size_t end = s;
        while (end < bytes &&
               (fg_word_byte((unsigned char)text[end]) || text[end] == '-'))
            ++end;
        if (end > s && (end == bytes || text[end] == '.' ||
                        text[end] == ',' || text[end] == ' ')) {
            args->directory = (struct fg_span){text + s, end - s};
        } else if (args->directory_operation) {
            args->directory = (struct fg_span){0};
        }
        return;
    }
    if (!args->directory.size && !args->files) {
        struct fg_span found = first_word_after_ci(text, bytes, "pasta ");
        if (!found.size) found = first_word_after_ci(text, bytes, "diretorio ");
        if (!found.size) found = first_word_after_ci(text, bytes, "folder ");
        if (found.size && !fg_contains_words(args->syntax, bytes, "pasta atual"))
            args->directory = found;
    }
}

int fg_contains_words(const char *text, size_t bytes, const char *phrase)
{
    size_t size = strlen(phrase);
    for (size_t i = 0; i + size <= bytes; ++i) {
        if ((!i || text[i - 1] == ' ') &&
            (i + size == bytes || text[i + size] == ' ') &&
            memcmp(text + i, phrase, size) == 0)
            return 1;
    }
    return 0;
}

static const char *short_reply(const char *text, size_t bytes)
{
    static const char *const greetings[] = {
        "oi", "ola", "bom dia", "boa tarde", "boa noite"
    };
    for (size_t i = 0; i < sizeof(greetings) / sizeof(greetings[0]); ++i) {
        if (same_span((struct fg_span){text, bytes},
                      (struct fg_span){greetings[i], strlen(greetings[i])}))
            return "Oi! Como posso ajudar no CapyOS?";
    }
    return NULL;
}

static void collect_app_target(const char *text, size_t bytes,
                               struct fg_request_args *args)
{
    static const struct { const char *id; const char *phrase; } table[] = {
        {"editor", "editor de texto"}, {"editor", "editor"},
        {"calculator", "calculadora"}, {"calculator", "calculator"},
        {"files", "gerenciador de arquivos"}, {"files", "file manager"},
        {"tasks", "gerenciador de tarefas"}, {"tasks", "task manager"},
        {"settings", "configuracoes"}, {"settings", "settings"},
        {"capyai", "capyai"},
        {"browser", "navegador"}, {"browser", "browser"},
        {"terminal", "terminal"},
    };
    const char *found = NULL;
    for (size_t i = 0; i < sizeof(table) / sizeof(table[0]); ++i) {
        if (fg_contains_words(text, bytes, table[i].phrase)) {
            if (found && !fg_cstr_eq(found, table[i].id)) return;
            found = table[i].id;
        }
    }
    if (found &&
        (fg_contains_words(text, bytes, "abra") ||
         fg_contains_words(text, bytes, "abrir") ||
         fg_contains_words(text, bytes, "open") ||
         fg_contains_words(text, bytes, "na tela") ||
         fg_contains_words(text, bytes, "iniciar") ||
         fg_contains_words(text, bytes, "feche") ||
         fg_contains_words(text, bytes, "fechar") ||
         fg_contains_words(text, bytes, "close") ||
         fg_contains_words(text, bytes, "encerrar") ||
         fg_contains_words(text, bytes, "cierra"))) {
        args->app = found;
    }
}

static void collect_sys_and_delay(const char *raw_text, size_t raw_bytes,
                                  const char *text, size_t bytes,
                                  struct fg_request_args *args)
{
    for (size_t i = 0; i < raw_bytes; ++i) {
        if (raw_text[i] >= '0' && raw_text[i] <= '9') {
            size_t s = i;
            while (i < raw_bytes && raw_text[i] >= '0' && raw_text[i] <= '9')
                ++i;
            if (i < raw_bytes &&
                (raw_text[i] == 's' || raw_text[i] == 'm' || raw_text[i] == 'h' ||
                 raw_text[i] == 'S' || raw_text[i] == 'M' || raw_text[i] == 'H')) {
                args->delay = (struct fg_span){raw_text + s, (i - s) + 1u};
                break;
            }
        }
    }
    if (fg_contains_words(text, bytes, "memoria") ||
        fg_contains_words(text, bytes, "ram")) {
        args->sys_cmd = "print-mem";
    } else if (fg_contains_words(text, bytes, "processos") ||
               fg_contains_words(text, bytes, "tarefas em execucao")) {
        args->sys_cmd = "print-tasks";
    } else if (fg_contains_words(text, bytes, "diretorio eu estou") ||
               fg_contains_words(text, bytes, "onde estou") ||
               fg_contains_words(text, bytes, "caminho atual")) {
        args->sys_cmd = "mypath";
    } else if (fg_contains_words(text, bytes, "usuarios")) {
        args->sys_cmd = "list-users";
    } else if (fg_contains_words(text, bytes, "tema")) {
        struct fg_span v = first_word_after_ci(raw_text, raw_bytes, "para ");
        if (v.size) { args->sys_cmd = "set-theme"; args->sys_arg = v; }
    } else if (fg_contains_words(text, bytes, "idioma")) {
        struct fg_span v = first_word_after_ci(raw_text, raw_bytes, "para ");
        if (v.size) { args->sys_cmd = "set-language"; args->sys_arg = v; }
    } else if (fg_contains_words(text, bytes, "teclado")) {
        struct fg_span v = first_word_after_ci(raw_text, raw_bytes, "para ");
        if (v.size) { args->sys_cmd = "set-keyboard"; args->sys_arg = v; }
    }
}

void fg_collect_domain_slots(const char *raw_text, size_t raw_bytes,
                             const struct capy_fg_lexical_workspace *work,
                             struct fg_request_args *args)
{
    const char *text = (const char *)work->compact;
    const size_t bytes = work->compact_bytes;
    if (!args->files && !args->quotes)
        args->reply = short_reply(text, bytes);
    args->negated = fg_contains_words(text, bytes, "nao") ||
                    fg_contains_words(text, bytes, "nunca") ||
                    fg_contains_words(text, bytes, "do not") ||
                    fg_contains_words(text, bytes, "never");
    args->task_request = fg_contains_words(text, bytes, "tarefa") ||
                         fg_contains_words(text, bytes, "pendencia") ||
                         fg_contains_words(text, bytes, "atividade") ||
                         fg_contains_words(text, bytes, "task");
    args->edit_cue = fg_contains_words(text, bytes, "editar") ||
                     fg_contains_words(text, bytes, "edite") ||
                     fg_contains_words(text, bytes, "edita") ||
                     fg_contains_words(text, bytes, "edit") ||
                     fg_contains_words(text, bytes, "alterar") ||
                     fg_contains_words(text, bytes, "altere") ||
                     fg_contains_words(text, bytes, "escreva") ||
                     fg_contains_words(text, bytes, "escrever") ||
                     fg_contains_words(text, bytes, "write");
    args->cancel_cue = fg_contains_words(text, bytes, "cancele") ||
                       fg_contains_words(text, bytes, "cancelar") ||
                       fg_contains_words(text, bytes, "cancel");
    args->status_cue = fg_contains_words(text, bytes, "status") ||
                       fg_contains_words(text, bytes, "estado") ||
                       fg_contains_words(text, bytes, "situacao");
    if (fg_contains_words(text, bytes, "pasta atual") ||
        fg_contains_words(text, bytes, "diretorio atual") ||
        fg_contains_words(text, bytes, "esta pasta") ||
        fg_contains_words(text, bytes, "current folder") ||
        fg_contains_words(text, bytes, "current directory"))
        args->directory = (struct fg_span){".", 1};
    collect_app_target(text, bytes, args);
    collect_sys_and_delay(raw_text, raw_bytes, text, bytes, args);
}
