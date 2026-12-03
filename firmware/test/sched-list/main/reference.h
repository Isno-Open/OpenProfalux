/* Reference figee des textes des horaires, fabriques par arbres cJSON comme avant json_out : voir reference.c. */
#pragma once
#include "sched_task.h"
#include "sched_text.h"

/* Chacun rend le texte (a liberer), NULL si l'arbre n'a pas pu se faire. */
char *ref_status_json(const sched_status_t *s);
char *ref_state_json(const sched_prog_t *progs, int n, const sched_opts_t *o);
char *ref_ha_switch_json(const sched_ha_switch_t *s);
