#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "services/capyai.h"
#include "services/capyai_model_worker.h"

static uint8_t first_rank;
static int available = 1;

void *kalloc(size_t size) { return malloc(size); }
void kfree(void *pointer) { free(pointer); }

int capyai_fg_infer(const char *text, size_t bytes, const int16_t *bins,
                    uint32_t flags, uint8_t rank[CAPYAI_FG_RANK_SIZE])
{
    assert(text && bytes && bins && flags);
    if (!available) return -1;
    rank[0] = first_rank;
    size_t next = 1;
    for (uint8_t candidate = 0; candidate < CAPYAI_FG_RANK_SIZE; ++candidate)
        if (candidate != first_rank) rank[next++] = candidate;
    return 0;
}

int main(void)
{
    struct capyai_plan plan;
    struct capyai_session session = {.last_file = "nota.txt"};
    const struct capyai_perms write = {.allow_write = 1};
    const char *create_append = "Crie nota.txt com «primeira» e depois acrescente «segunda».";
    first_rank = 7;
    assert(capyai_fg_plan(create_append, NULL, &session, &plan));
    assert(plan.decision == CAPYAI_DECISION_BLOCKED_RISK);
    assert(capyai_fg_plan(create_append, &write, &session, &plan));
    assert(plan.decision == CAPYAI_DECISION_ALLOWED && strcmp(plan.out.action, "file_create") == 0);
    assert(strcmp(plan.out.path, "nota.txt") == 0);
    assert(strcmp(plan.out.content, "primeira\nsegunda") == 0);

    first_rank = 2;
    assert(capyai_fg_plan("Acrescente «nova linha» no arquivo anterior.", &write, &session, &plan));
    assert(plan.decision == CAPYAI_DECISION_ALLOWED && strcmp(plan.out.action, "file_edit_text") == 0);
    assert(strcmp(plan.out.path, "nota.txt") == 0 && strcmp(plan.out.content, "nova linha") == 0);

    first_rank = 8;
    assert(capyai_fg_plan("Crie ../privado.txt com «teste».", &write, NULL, &plan));
    assert(plan.decision != CAPYAI_DECISION_ALLOWED);
    assert(capyai_fg_plan("Não crie nota.txt com «teste».", &write, NULL, &plan));
    assert(plan.decision == CAPYAI_DECISION_REPLY && plan.out.command[0] == '\0');
    assert(capyai_fg_plan("Crie nota.txt com «texto incompleto", &write, NULL, &plan));
    assert(plan.decision == CAPYAI_DECISION_NEEDS_CLARIFICATION);
    assert(capyai_fg_plan("Em nota.txt, o texto é «Crie nova pasta».", &write, NULL, &plan));
    assert(plan.decision != CAPYAI_DECISION_ALLOWED);

    first_rank = 10;
    assert(capyai_fg_plan("Oi!", NULL, &session, &plan));
    assert(plan.decision == CAPYAI_DECISION_REPLY && plan.out.command[0] == '\0');
    assert(!capyai_fg_plan("Mostre o estado da rede.", NULL, NULL, &plan));
    assert(!capyai_fg_plan("Mova nota.txt para outra.txt.", &write, &session, &plan));
    assert(capyai_fg_plan("Não mova nota.txt para outra.txt.", &write, &session, &plan));
    assert(plan.decision == CAPYAI_DECISION_REPLY && plan.out.command[0] == '\0');
    available = 0;
    assert(capyai_fg_plan(create_append, &write, &session, &plan));
    assert(plan.decision == CAPYAI_DECISION_REPLY && plan.out.command[0] == '\0');
    puts("[ok] model routes bind user arguments and preserve write permissions and named references");
    return 0;
}
