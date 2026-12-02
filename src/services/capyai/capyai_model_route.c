/*
 * Ground the trained selector's ranks in the user's message. The rank only
 * chooses a compiled action. Targets and payloads come from the request or
 * the current session, and existing plan/dispatch checks still authorize it.
 */
#include "services/capyai.h"
#include "services/capyai_model_worker.h"
#include "capy_functiongemma_lexical.h"
#include "memory/kmem.h"
#include "security/blake2b.h"
#include "string.h"

enum route {
    APPEND, APPEND_COPY, APPEND_LAST, ASK_CONTENT, ASK_PATH, ASK_TASK,
    COPY_APPEND, CREATE_APPEND, CREATE, LIST, REPLY, OPEN, READ, READ_LAST,
    RESUME, STATUS,
};
_Static_assert(STATUS + 1 == CAPYAI_FG_RANK_SIZE, "Selector labels differ");

enum feature {
    CUE_OUTSIDE = 1u << 11,
    CUE_CONVERSATION = 1u << 12,
    CUE_RESUME = 1u << 13,
    CUE_STATUS = 1u << 14,
    CUE_LIST = 1u << 15,
    CUE_READ = 1u << 16,
    CUE_CREATE = 1u << 17,
    CUE_APPEND = 1u << 18,
    CUE_COPY = 1u << 19,
    CUE_SEQUENCE = 1u << 20,
};

struct span {
    const char *start;
    size_t size;
};

struct request_args {
    struct span file[2];
    struct span quote[2];
    struct span directory;
    const char *app;
    const char *reply;
    char syntax[CAPY_AI_STR_MAX];
    unsigned files;
    unsigned quotes;
    int unclosed_quote;
    int negated;
    int task_request;
    int legacy_file_operation;
};

static uint32_t hash_gram(const uint8_t *gram, size_t length)
{
    uint8_t digest[4];
    (void)blake2b(digest, sizeof(digest), NULL, 0, gram, length);
    return (uint32_t)digest[0] | (uint32_t)digest[1] << 8 |
           (uint32_t)digest[2] << 16 | (uint32_t)digest[3] << 24;
}

static int word_byte(unsigned char byte)
{
    return byte >= 0x80 || (byte >= 'a' && byte <= 'z') ||
           (byte >= 'A' && byte <= 'Z') || (byte >= '0' && byte <= '9') || byte == '_';
}

static int path_byte(unsigned char byte)
{
    return word_byte(byte) || byte == '-' || byte == '.' || byte == '/' || byte == '\\';
}

static int same_span(struct span left, struct span right)
{
    return left.size == right.size && memcmp(left.start, right.start, left.size) == 0;
}

static int note_name(struct span span)
{
    if (span.size < 5 || span.size >= CAPY_AI_STR_MAX || span.start[0] == '.' ||
        span.start[0] == '/' || span.start[0] == '-')
        return 0;
    const char *end = span.start + span.size - 4;
    if (!(end[0] == '.' && (end[1] == 't' || end[1] == 'T') &&
          (end[2] == 'x' || end[2] == 'X') && (end[3] == 't' || end[3] == 'T')))
        return 0;
    for (size_t i = 0; i < span.size; ++i) {
        const unsigned char c = span.start[i];
        if (c == '\\' || c >= 0x80 ||
            (c == '/' && (span.start[i + 1] == '/' || span.start[i + 1] == '.')))
            return 0;
    }
    return 1;
}

static const char *quote_end(const char *start, const char *end, size_t *size)
{
    if (*start == '"') { *size = 1; return "\""; }
    if (end - start >= 2 && memcmp(start, "«", 2) == 0) { *size = 2; return "»"; }
    if (end - start >= 3 && memcmp(start, "“", 3) == 0) { *size = 3; return "”"; }
    return NULL;
}

static void collect_arguments(const char *text, size_t bytes, struct request_args *args)
{
    const char *end = text + bytes;
    memcpy(args->syntax, text, bytes);
    for (const char *p = text; p < end;) {
        size_t delimiter;
        const char *close = quote_end(p, end, &delimiter);
        if (close) {
            const char *begin = p + delimiter;
            const char *q = begin;
            while (end - q >= (ptrdiff_t)delimiter && memcmp(q, close, delimiter) != 0)
                ++q;
            if (end - q < (ptrdiff_t)delimiter) {
                args->unclosed_quote = 1;
                return;
            }
            const struct span quote = {begin, (size_t)(q - begin)};
            if (quote.size && (!args->quotes || !same_span(quote, args->quote[0])) &&
                (args->quotes < 2 || !same_span(quote, args->quote[1]))) {
                if (args->quotes < 2) args->quote[args->quotes] = quote;
                ++args->quotes;
            }
            memset(args->syntax + (p - text), ' ', (size_t)(q + delimiter - p));
            p = q + delimiter;
            continue;
        }
        if (!path_byte(*p)) { ++p; continue; }
        const char *start = p++;
        while (p < end && path_byte(*p) && !quote_end(p, end, &delimiter)) ++p;
        struct span token = {start, (size_t)(p - start)};
        while (token.size && start[token.size - 1] == '.') --token.size;
        if (note_name(token)) {
            if (args->files < 2) args->file[args->files] = token;
            ++args->files;
        } else if (token.size > 6 && token.size < CAPY_AI_STR_MAX &&
                   memcmp(token.start, "pasta_", 6) == 0) {
            args->directory = token;
        }
    }
}

static int contains_words(const char *text, size_t bytes, const char *phrase)
{
    size_t size = strlen(phrase);
    for (size_t i = 0; i + size <= bytes; ++i) {
        if ((!i || text[i - 1] == ' ') && (i + size == bytes || text[i + size] == ' ') &&
            memcmp(text + i, phrase, size) == 0)
            return 1;
    }
    return 0;
}

static const char *short_reply(const char *text, size_t bytes)
{
    static const char *const greetings[] = {"oi", "ola", "bom dia", "boa tarde", "boa noite"};
    for (size_t i = 0; i < sizeof(greetings) / sizeof(greetings[0]); ++i) {
        if (same_span((struct span){text, bytes},
                      (struct span){greetings[i], strlen(greetings[i])}))
            return "Oi! Como posso ajudar no CapyOS?";
    }
    return NULL;
}

static void app_or_directory(const struct capy_fg_lexical_workspace *work, struct request_args *args)
{
    const char *text = (const char *)work->compact;
    const size_t bytes = work->compact_bytes;
    if (!args->files && !args->quotes)
        args->reply = short_reply(text, bytes);
    args->negated = contains_words(text, bytes, "nao") || contains_words(text, bytes, "nunca") ||
                    contains_words(text, bytes, "do not") || contains_words(text, bytes, "never");
    args->task_request = contains_words(text, bytes, "tarefa") || contains_words(text, bytes, "pendencia") ||
                         contains_words(text, bytes, "atividade") || contains_words(text, bytes, "task");
    args->legacy_file_operation = contains_words(text, bytes, "mova") || contains_words(text, bytes, "mover") ||
                                  contains_words(text, bytes, "renomeie") || contains_words(text, bytes, "renomear") ||
                                  contains_words(text, bytes, "move") || contains_words(text, bytes, "rename");
    if (contains_words(text, bytes, "pasta atual") || contains_words(text, bytes, "diretorio atual") ||
        contains_words(text, bytes, "esta pasta") || contains_words(text, bytes, "current folder") ||
        contains_words(text, bytes, "current directory"))
        args->directory = (struct span){".", 1};
    const int editor = contains_words(text, bytes, "editor");
    const int calculator = contains_words(text, bytes, "calculadora") || contains_words(text, bytes, "calculator");
    const int files = contains_words(text, bytes, "gerenciador de arquivos") || contains_words(text, bytes, "file manager");
    if (editor + calculator + files == 1 &&
        (contains_words(text, bytes, "abra") || contains_words(text, bytes, "abrir") ||
         contains_words(text, bytes, "open") || contains_words(text, bytes, "na tela")))
        args->app = editor ? "editor" : calculator ? "calculator" : "files";
}

static void copy_span(char *out, struct span span)
{
    if (span.size) memcpy(out, span.start, span.size);
    out[span.size] = '\0';
}

static void propose(struct capy_ai_output *out, const char *action, const char *command,
                     enum capy_ai_risk risk, struct span target)
{
    copy_span(out->action, (struct span){action, strlen(action)});
    copy_span(out->command, (struct span){command, strlen(command)});
    copy_span(out->path, target);
    out->risk = risk;
}

static int answer(struct capyai_plan *plan, const char *text, enum capyai_decision decision)
{
    plan->decision = decision;
    copy_span(plan->reason, (struct span){text, strlen(text)});
    return 1;
}

static int last_file_reply(struct capyai_plan *plan, struct span last)
{
    static const char prefix[] = "O último arquivo em que trabalhei foi ";
    const size_t room = sizeof(plan->reason) - sizeof(prefix);
    if (!last.size || last.size > room)
        return answer(plan, "Ainda não trabalhei em nenhum arquivo nesta conversa.", CAPYAI_DECISION_REPLY);
    memcpy(plan->reason, prefix, sizeof(prefix) - 1);
    copy_span(plan->reason + sizeof(prefix) - 1, last);
    plan->decision = CAPYAI_DECISION_REPLY;
    return 1;
}

static int bind_rank(enum route label, const struct request_args *args, uint32_t flags,
                     struct span last, struct capyai_plan *plan)
{
    const struct span file = args->file[0];
    const struct span quote = args->quote[0];
    struct capy_ai_output *out = &plan->out;
    switch (label) {
    case READ:
    case READ_LAST:
        if (!(flags & CUE_READ) || args->files > 1 ||
            !(label == READ ? file.size : (!args->files && last.size))) return 0;
        propose(out, "file_read", "print-file", CAPY_AI_RISK_READ_ONLY, label == READ ? file : last);
        return 1;
    case APPEND:
    case APPEND_LAST:
        if (!(flags & CUE_APPEND) || (flags & (CUE_CREATE | CUE_COPY | CUE_SEQUENCE)) ||
            args->files > 1 || args->quotes != 1 || quote.size >= sizeof(out->content) ||
            !(label == APPEND ? file.size : (!args->files && last.size))) return 0;
        propose(out, "file_edit_text", "file-edit", CAPY_AI_RISK_WRITE_FILE, label == APPEND ? file : last);
        copy_span(out->content, quote);
        return 1;
    case CREATE:
    case CREATE_APPEND:
        if (!(flags & CUE_CREATE) || (flags & CUE_COPY) || args->files != 1) return 0;
        if (label == CREATE ? (args->quotes != 1 || quote.size >= sizeof(out->content))
                            : (args->quotes != 2 || !(flags & CUE_APPEND) ||
                               quote.size + args->quote[1].size + 1 >= sizeof(out->content))) return 0;
        propose(out, "file_create", "touch", CAPY_AI_RISK_WRITE_FILE, file);
        copy_span(out->content, quote);
        if (label == CREATE_APPEND) {
            out->content[quote.size] = '\n';
            copy_span(out->content + quote.size + 1, args->quote[1]);
        }
        return 1;
    case LIST:
        if (!(flags & CUE_LIST) || !args->directory.size) return 0;
        propose(out, "shell_command", "list", CAPY_AI_RISK_READ_ONLY, args->directory);
        return 1;
    case OPEN:
        if (!args->app) return 0;
        propose(out, "app_open", "app-open", CAPY_AI_RISK_READ_ONLY,
                (struct span){args->app, strlen(args->app)});
        return 1;
    default:
        return 0;
    }
}

int capyai_fg_plan(const char *intent, const struct capyai_perms *perms,
                   const struct capyai_session *session, struct capyai_plan *plan)
{
    const size_t bytes = strlen(intent);
    if (!bytes || bytes >= CAPY_AI_STR_MAX)
        return 0;
    struct request_args args = {0};
    collect_arguments(intent, bytes, &args);
    struct span last = {0};
    if (session) {
        last = (struct span){session->last_file, strlen(session->last_file)};
        if (!note_name(last)) last.size = 0;
    }
    uint32_t context = last.size ? 1u : 0u;
    if (args.files < 3) context |= 1u << (5 + args.files);
    if (args.quotes < 3) context |= 1u << (8 + args.quotes);
    struct capy_fg_lexical_workspace *workspace = kalloc(sizeof(*workspace));
    if (!workspace)
        return 0;
    struct capy_fg_lexical_result features;
    struct capy_fg_lexical_result syntax;
    int prepared = capy_fg_lexical_features(intent, bytes, context, hash_gram, workspace, &features);
    if (prepared == 0)
        prepared = capy_fg_lexical_features(args.syntax, bytes, context, hash_gram, workspace, &syntax);
    if (prepared == 0)
        app_or_directory(workspace, &args);
    kfree(workspace);
    if (prepared != 0 ||
        (!args.negated && (args.legacy_file_operation || (syntax.flags & CUE_OUTSIDE))) ||
        (!args.files && !args.quotes && !args.directory.size && !args.app &&
         !(features.flags & CUE_CONVERSATION) &&
         !(args.task_request && (features.flags & (CUE_RESUME | CUE_STATUS))) &&
         !(last.size && (features.flags & (CUE_READ | CUE_APPEND)))))
        return 0;

    memset(plan, 0, sizeof(*plan));
    if (args.reply)
        return answer(plan, args.reply, CAPYAI_DECISION_REPLY);
    if (args.unclosed_quote)
        return answer(plan, "Pode fechar as aspas do texto que você quer usar?",
                      CAPYAI_DECISION_NEEDS_CLARIFICATION);
    if (args.negated)
        return answer(plan, "Certo. Mantive tudo como está.", CAPYAI_DECISION_REPLY);
    uint8_t rank[CAPYAI_FG_RANK_SIZE];
    if (capyai_fg_infer(intent, bytes, features.bins, features.flags, rank) != 0) {
        /* This request was selected for grounded routing. A model failure
         * must not turn it into a different command under the same grant. */
        return answer(plan, "O modelo local ainda está indisponível. Tente novamente em instantes.",
                      CAPYAI_DECISION_REPLY);
    }
    for (size_t i = 0; i < sizeof(rank); ++i) {
        const enum route label = rank[i];
        plan->out.matched_label = rank[i];
        if (bind_rank(label, &args, syntax.flags, last, plan)) {
            capyai_plan_prediction(intent, perms, session, plan);
            return 1;
        }
        if (label == REPLY)
            return answer(plan, features.flags & CUE_CONVERSATION
                         ? "Oi! Como posso ajudar no CapyOS?"
                         : "Posso ajudar com arquivos, pastas e aplicativos do CapyOS.",
                         CAPYAI_DECISION_REPLY);
        if (label == ASK_CONTENT && !args.quotes && (features.flags & (CUE_CREATE | CUE_APPEND)))
            return answer(plan, "Qual texto você quer escrever?", CAPYAI_DECISION_NEEDS_CLARIFICATION);
        if (label == ASK_PATH && !args.files && !last.size)
            return answer(plan, "Qual arquivo você quer usar?", CAPYAI_DECISION_NEEDS_CLARIFICATION);
        if (label == STATUS && args.task_request && (syntax.flags & CUE_STATUS))
            return last_file_reply(plan, last);
        if ((label == ASK_TASK || label == RESUME || label == STATUS) && args.task_request &&
            (features.flags & (CUE_STATUS | CUE_RESUME)))
            return answer(plan, "Qual tarefa você quer consultar ou retomar?", CAPYAI_DECISION_NEEDS_CLARIFICATION);
        if (label == COPY_APPEND && (features.flags & CUE_COPY))
            return answer(plan, "Qual arquivo devo copiar e qual texto vai na cópia?",
                          CAPYAI_DECISION_NEEDS_CLARIFICATION);
    }
    return answer(plan, "Pode me dizer o que fazer e indicar o arquivo ou aplicativo?",
                  CAPYAI_DECISION_NEEDS_CLARIFICATION);
}
