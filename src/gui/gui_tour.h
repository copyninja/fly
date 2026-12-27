#ifndef FLY_GUI_TOUR_H
#define FLY_GUI_TOUR_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    FLY_TOUR_ACT_COMMAND = 0,      /* Run an instant offline slash command via submit_prompt() */
    FLY_TOUR_ACT_COMPOSER = 1,     /* Pre-fill composer & focus so live popup opens (no send) */
    FLY_TOUR_ACT_PASTE_PROMPT = 2, /* Fill composer with a ready-to-send LLM prompt (no send) */
} fly_tour_action_kind_t;

typedef struct fly_tour_step {
    const char *id;
    const char *category;
    const char *title;
    const char *summary;
    const char *hint;
    const char *btn_label;
    const char *payload;
    fly_tour_action_kind_t action;
} fly_tour_step_t;

size_t fly_tour_step_count(void);
const fly_tour_step_t *fly_tour_step_at(size_t idx);

size_t fly_tour_done_count(uint32_t mask);
uint32_t fly_tour_mark_done(uint32_t mask, size_t idx);
bool fly_tour_is_done(uint32_t mask, size_t idx);

/* Automatically mark a step done when the user runs a matching slash command organically. */
uint32_t fly_tour_mark_for_cmd(uint32_t mask, const char *cmd);

/* Persist/load progress bitmask in ~/.fly/tour_progress (hex uint32). */
uint32_t fly_tour_load_progress(void);
void fly_tour_save_progress(uint32_t mask);

/* Focused self-test for tour metadata & bitmask helpers. */
bool fly_tour_self_test(void);

#ifdef __cplusplus
}
#endif

#endif /* FLY_GUI_TOUR_H */
