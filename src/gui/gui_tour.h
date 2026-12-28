#ifndef FLY_GUI_TOUR_H
#define FLY_GUI_TOUR_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    FLY_TOUR_ASK = 0,
    FLY_TOUR_APPROVE,
    FLY_TOUR_REVIEW,
    FLY_TOUR_REWIND,
    FLY_TOUR_COMMIT,
} fly_tour_idx_t;

typedef enum {
    FLY_TOUR_ACT_COMMAND = 0,  /* Run a slash command */
    FLY_TOUR_ACT_PASTE_PROMPT, /* Fill the composer, don't send */
} fly_tour_action_kind_t;

typedef struct fly_tour_step {
    const char *title;
    const char *summary;
    const char *hint;
    const char *btn_label;
    const char *before; /* slash command to run first, or null */
    const char *payload;
    fly_tour_action_kind_t action;
} fly_tour_step_t;

size_t fly_tour_step_count(void);
const fly_tour_step_t *fly_tour_step_at(size_t idx);

size_t fly_tour_done_count(uint32_t mask);
uint32_t fly_tour_mark_done(uint32_t mask, size_t idx);
bool fly_tour_is_done(uint32_t mask, size_t idx);

/* Persist/load progress bitmask in ~/.fly/tour_loop (hex uint32). */
uint32_t fly_tour_load_progress(void);
void fly_tour_save_progress(uint32_t mask);

/* Focused self-test for tour metadata & bitmask helpers. */
bool fly_tour_self_test(void);

#ifdef __cplusplus
}
#endif

#endif /* FLY_GUI_TOUR_H */
