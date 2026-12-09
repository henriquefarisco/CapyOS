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
    const struct capyai_perms ro = {0};
    const struct capyai_perms write = {.allow_write = 1};
    const struct capyai_perms del = {.allow_delete = 1};
    const struct capyai_perms wr_del = {.allow_write = 1, .allow_delete = 1};
    const struct capyai_perms sys = {.allow_system_change = 1};
    struct capy_ai_output steps[CAPYAI_MAX_PLAN_STEPS];
    uint32_t step_count = 0;

    /* Folders */
    first_rank = 10;
    assert(capyai_fg_plan("Crie a pasta Projetos-2026.", &write, NULL, &plan));
    assert(plan.decision == CAPYAI_DECISION_ALLOWED && !strcmp(plan.out.action, "dir_create"));
    assert(!strcmp(plan.out.path, "Projetos-2026"));

    first_rank = 14;
    assert(capyai_fg_plan("Crie a pasta Projetos", &write, NULL, &plan));
    assert(plan.decision == CAPYAI_DECISION_NEEDS_CLARIFICATION);
    assert(capyai_fg_plan("Exclua a pasta Projetos", &write, NULL, &plan));
    assert(plan.decision == CAPYAI_DECISION_BLOCKED_RISK);
    assert(capyai_fg_plan("Exclua a pasta Projetos", &del, NULL, &plan));
    assert(plan.decision == CAPYAI_DECISION_ALLOWED && !strcmp(plan.out.action, "dir_delete"));
    assert(capyai_fg_plan("Exclua a pasta ../Projetos", &del, NULL, &plan));
    assert(plan.decision == CAPYAI_DECISION_NEEDS_CLARIFICATION);
    assert(capyai_fg_plan("Nao exclua a pasta Projetos", &del, NULL, &plan));
    assert(plan.decision == CAPYAI_DECISION_REPLY && !plan.out.command[0]);

    /* Create / Create+Append / Append / Read */
    const char *create_append = "Crie nota.txt com \"primeira\" e depois acrescente \"segunda\".";
    first_rank = 9;
    assert(capyai_fg_plan(create_append, NULL, &session, &plan));
    assert(plan.decision == CAPYAI_DECISION_BLOCKED_RISK);
    assert(capyai_fg_plan(create_append, &write, &session, &plan));
    assert(plan.decision == CAPYAI_DECISION_ALLOWED && strcmp(plan.out.action, "file_create") == 0);
    assert(strcmp(plan.out.path, "nota.txt") == 0);
    assert(strcmp(plan.out.content, "primeira\nsegunda") == 0);

    first_rank = 2;
    assert(capyai_fg_plan("Acrescente \"nova linha\" no arquivo anterior.", &write, &session, &plan));
    assert(plan.decision == CAPYAI_DECISION_ALLOWED && strcmp(plan.out.action, "file_edit_text") == 0);
    assert(strcmp(plan.out.path, "nota.txt") == 0 && strcmp(plan.out.content, "nova linha") == 0);

    first_rank = 12;
    assert(capyai_fg_plan("Criar nota.txt", &write, &session, &plan));
    assert(plan.decision == CAPYAI_DECISION_ALLOWED && !strcmp(plan.out.action, "file_create") &&
           !strcmp(plan.out.path, "nota.txt") && plan.out.content[0] == '\0');
    assert(capyai_fg_plan("Criar nota.txt com texto ola mundo", &write, &session, &plan));
    assert(plan.decision == CAPYAI_DECISION_ALLOWED && !strcmp(plan.out.action, "file_create") &&
           !strcmp(plan.out.content, "ola mundo"));
    assert(capyai_fg_plan("Crie ../privado.txt com \"teste\".", &write, NULL, &plan));
    assert(plan.decision != CAPYAI_DECISION_ALLOWED);
    assert(capyai_fg_plan("Nao crie nota.txt com \"teste\".", &write, NULL, &plan));
    assert(plan.decision == CAPYAI_DECISION_REPLY && plan.out.command[0] == '\0');
    assert(capyai_fg_plan("Crie nota.txt com \"texto incompleto", &write, NULL, &plan));
    assert(plan.decision == CAPYAI_DECISION_NEEDS_CLARIFICATION);
    assert(capyai_fg_plan("Em nota.txt, o texto e \"Crie nova pasta\".", &write, NULL, &plan));
    assert(plan.decision != CAPYAI_DECISION_ALLOWED);

    first_rank = 0;
    assert(capyai_fg_plan("Editar nota.txt com texto segunda linha", &write, &session, &plan));
    assert(plan.decision == CAPYAI_DECISION_ALLOWED && !strcmp(plan.out.action, "file_edit_text") &&
           !strcmp(plan.out.content, "segunda linha"));

    first_rank = 27;
    assert(capyai_fg_plan("Leia nota.txt", &ro, NULL, &plan));
    assert(plan.decision == CAPYAI_DECISION_ALLOWED && !strcmp(plan.out.action, "file_read"));
    first_rank = 28;
    assert(capyai_fg_plan("Leia o ultimo arquivo.", &ro, &session, &plan));
    assert(plan.decision == CAPYAI_DECISION_ALLOWED && !strcmp(plan.out.path, "nota.txt"));

    /* Copy / Move / Delete / List */
    first_rank = 8;
    assert(capyai_fg_plan("Copie nota.txt para copia.txt.", &write, NULL, &plan));
    assert(plan.decision == CAPYAI_DECISION_ALLOWED && !strcmp(plan.out.action, "file_copy") &&
           !strcmp(plan.out.path, "nota.txt") && !strcmp(plan.out.content, "copia.txt"));
    first_rank = 17;
    assert(capyai_fg_plan("Mova nota.txt para outra.txt.", &write, &session, &plan));
    assert(plan.decision == CAPYAI_DECISION_ALLOWED && !strcmp(plan.out.action, "file_move"));
    first_rank = 15;
    assert(capyai_fg_plan("Exclua nota.txt.", &wr_del, &session, &plan));
    assert(plan.decision == CAPYAI_DECISION_ALLOWED && !strcmp(plan.out.action, "file_delete"));
    first_rank = 16;
    assert(capyai_fg_plan("Liste os arquivos da pasta projetos.", &ro, NULL, &plan));
    assert(plan.decision == CAPYAI_DECISION_ALLOWED && !strcmp(plan.out.action, "dir_list") &&
           !strcmp(plan.out.path, "projetos"));

    /* Apps (all 8 + editor with file) */
    first_rank = 20;
    assert(capyai_fg_plan("Abra o editor com nota.txt", &ro, NULL, &plan));
    assert(plan.decision == CAPYAI_DECISION_ALLOWED && !strcmp(plan.out.action, "app_open") &&
           !strcmp(plan.out.path, "editor") && !strcmp(plan.out.content, "nota.txt"));
    assert(capyai_fg_plan("Abra o navegador.", &ro, NULL, &plan));
    assert(plan.decision == CAPYAI_DECISION_ALLOWED && !strcmp(plan.out.path, "browser"));
    assert(capyai_fg_plan("Abra o terminal.", &ro, NULL, &plan));
    assert(plan.decision == CAPYAI_DECISION_ALLOWED && !strcmp(plan.out.path, "terminal"));
    first_rank = 6;
    assert(capyai_fg_plan("Feche a calculadora.", &sys, NULL, &plan));
    assert(plan.decision == CAPYAI_DECISION_ALLOWED && !strcmp(plan.out.action, "app_close") &&
           !strcmp(plan.out.path, "calculator"));

    /* Network, packages, system controls, power */
    first_rank = 18;
    assert(capyai_fg_plan("Mostre o estado da rede.", &ro, NULL, &plan));
    assert(plan.decision == CAPYAI_DECISION_ALLOWED && !strcmp(plan.out.action, "net_status"));
    first_rank = 22;
    assert(capyai_fg_plan("Liste os pacotes instalados.", &ro, NULL, &plan));
    assert(plan.decision == CAPYAI_DECISION_ALLOWED && !strcmp(plan.out.action, "pkg_list"));
    first_rank = 21;
    assert(capyai_fg_plan("Instale o pacote org.capyos.lang.runtime.", &sys, NULL, &plan));
    assert(plan.decision == CAPYAI_DECISION_ALLOWED && !strcmp(plan.out.action, "pkg_install") &&
           !strcmp(plan.out.path, "org.capyos.lang.runtime"));
    first_rank = 23;
    assert(capyai_fg_plan("Remova o pacote org.capyos.lang.runtime.", &sys, NULL, &plan));
    assert(plan.decision == CAPYAI_DECISION_ALLOWED && !strcmp(plan.out.action, "pkg_remove"));
    first_rank = 30;
    assert(capyai_fg_plan("Mostre a memoria RAM.", &ro, NULL, &plan));
    assert(plan.decision == CAPYAI_DECISION_ALLOWED && !strcmp(plan.out.action, "system_info") &&
           !strcmp(plan.out.command, "print-mem"));
    assert(capyai_fg_plan("Mude o tema para ocean.", &sys, NULL, &plan));
    assert(plan.decision == CAPYAI_DECISION_ALLOWED && !strcmp(plan.out.action, "system_customize") &&
           !strcmp(plan.out.command, "set-theme") && !strcmp(plan.out.path, "ocean"));
    first_rank = 24;
    assert(capyai_fg_plan("Reinicie o sistema agora.", &sys, NULL, &plan));
    assert(plan.decision == CAPYAI_DECISION_ALLOWED && !strcmp(plan.out.command, "power-reboot"));
    first_rank = 26;
    assert(capyai_fg_plan("Desligue o computador agora.", &sys, NULL, &plan));
    assert(plan.decision == CAPYAI_DECISION_ALLOWED && !strcmp(plan.out.command, "power-shutdown"));
    first_rank = 25;
    assert(capyai_fg_plan("Agende o reinicio em 10m.", &sys, NULL, &plan));
    assert(plan.decision == CAPYAI_DECISION_ALLOWED && !strcmp(plan.out.action, "power_schedule") &&
           !strcmp(plan.out.path, "10m"));

    /* Multi-step sequence planning */
    first_rank = 11;
    assert(capyai_fg_plan_sequence_v1(
               "Crie a pasta projetos, crie projetos/resumo.txt com \"entrega pronta\" e abra o editor.",
               NULL, steps, CAPYAI_MAX_PLAN_STEPS, &step_count) == 1);
    assert(step_count == 3);
    assert(!strcmp(steps[0].action, "dir_create") && !strcmp(steps[0].path, "projetos"));
    assert(!strcmp(steps[1].action, "file_create") && !strcmp(steps[1].path, "projetos/resumo.txt") &&
           !strcmp(steps[1].content, "entrega pronta"));
    assert(!strcmp(steps[2].action, "app_open") && !strcmp(steps[2].path, "editor") &&
           !strcmp(steps[2].content, "projetos/resumo.txt"));

    first_rank = 7;
    assert(capyai_fg_plan_sequence_v1(
               "Copie nota.txt para copia.txt e acrescente \"extras\" na copia.",
               NULL, steps, CAPYAI_MAX_PLAN_STEPS, &step_count) == 1);
    assert(step_count == 2);
    assert(!strcmp(steps[0].action, "file_copy") && !strcmp(steps[1].action, "file_edit_text"));

    /* Greetings + Fail closed */
    first_rank = 19;
    assert(capyai_fg_plan("Oi!", NULL, &session, &plan));
    assert(plan.decision == CAPYAI_DECISION_REPLY && plan.out.command[0] == '\0');
    available = 0;
    assert(capyai_fg_plan(create_append, &write, &session, &plan));
    assert(plan.decision == CAPYAI_DECISION_REPLY && plan.out.command[0] == '\0');

    puts("[ok] all 32 model routes and multi-step sequences grounded and verified");
    return 0;
}
