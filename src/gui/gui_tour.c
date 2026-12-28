#include "gui_tour.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

/* Order matches the FLY_TOUR_* indexes. A step is ticked when the thing really happens. */
static const fly_tour_step_t k_tour_steps[] = {
    [FLY_TOUR_ASK] = {
        .title = "Ask about your code",
        .summary = "Start with a question. fly reads the files it needs and answers here.",
        .hint = "Tool calls show up as one-line cards. Click one to see its input and output.",
        .btn_label = "Fill in a question",
        .payload = "Explain what this project does and where the main code lives. Don't change anything.",
        .action = FLY_TOUR_ACT_PASTE_PROMPT,
    },
    [FLY_TOUR_APPROVE] = {
        .title = "Approve a change",
        .summary = "In ask mode, fly shows you each edit or command and waits for your answer.",
        .hint = "Cmd+Enter allows, Esc denies. The mode is in the footer, next to the model.",
        .btn_label = "Switch to ask mode and fill in a task",
        .before = "/mode ask",
        .payload = "Create a file called fly-tour.md with one line that says hello.",
        .action = FLY_TOUR_ACT_PASTE_PROMPT,
    },
    [FLY_TOUR_REVIEW] = {
        .title = "Review the diff",
        .summary = "Changes lists everything that differs from your last commit, one hunk at a time.",
        .hint = "Stage what you want to keep. Revert what you don't.",
        .btn_label = "Open Changes",
        .payload = "/changes",
        .action = FLY_TOUR_ACT_COMMAND,
    },
    [FLY_TOUR_REWIND] = {
        .title = "Rewind",
        .summary = "Take the files and the conversation back to just before one of your messages.",
        .hint = "Point at your message and click Rewind. To get the change back, click Undo in the message that follows.",
        .btn_label = "Preview a rewind",
        .payload = "/rewind",
        .action = FLY_TOUR_ACT_COMMAND,
    },
    [FLY_TOUR_COMMIT] = {
        .title = "Commit",
        .summary = "Happy with the result? Stage it, write a message and commit from Changes.",
        .hint = "Only staged changes are committed.",
        .btn_label = "Open Changes",
        .payload = "/changes",
        .action = FLY_TOUR_ACT_COMMAND,
    },
};

enum { K_TOUR_COUNT = (int)(sizeof(k_tour_steps) / sizeof(k_tour_steps[0])) };

size_t fly_tour_step_count(void) {
    return (size_t)K_TOUR_COUNT;
}

const fly_tour_step_t *fly_tour_step_at(size_t idx) {
    if (idx >= (size_t)K_TOUR_COUNT) return nullptr;
    return &k_tour_steps[idx];
}

size_t fly_tour_done_count(uint32_t mask) {
    size_t n = 0;
    for (size_t i = 0; i < (size_t)K_TOUR_COUNT; i++) {
        if ((mask & (1u << i)) != 0u) n++;
    }
    return n;
}

uint32_t fly_tour_mark_done(uint32_t mask, size_t idx) {
    if (idx >= (size_t)K_TOUR_COUNT || idx >= 31u) return mask;
    return mask | (1u << idx);
}

bool fly_tour_is_done(uint32_t mask, size_t idx) {
    if (idx >= (size_t)K_TOUR_COUNT || idx >= 31u) return false;
    return (mask & (1u << idx)) != 0u;
}

/* Not the old "tour_progress": its bits stood for different steps. */
static bool tour_progress_path(char *out, size_t cap) {
    const char *home = getenv("HOME");
    if (!home || !home[0] || !out || cap < 32) return false;
    int n = snprintf(out, cap, "%s/.fly/tour_loop", home);
    return n > 0 && (size_t)n < cap;
}

uint32_t fly_tour_load_progress(void) {
    char path[1024];
    if (!tour_progress_path(path, sizeof(path))) return 0u;
    FILE *fp = fopen(path, "r");
    if (!fp) return 0u;
    unsigned int val = 0u;
    if (fscanf(fp, "%x", &val) != 1) val = 0u;
    fclose(fp);
    uint32_t valid = (K_TOUR_COUNT >= 31) ? 0x7FFFFFFFu : ((1u << K_TOUR_COUNT) - 1u);
    return (uint32_t)val & valid;
}

void fly_tour_save_progress(uint32_t mask) {
    const char *home = getenv("HOME");
    if (!home || !home[0]) return;
    char dir[1024];
    snprintf(dir, sizeof(dir), "%s/.fly", home);
    (void)mkdir(dir, 0700);
    char path[1024];
    if (!tour_progress_path(path, sizeof(path))) return;
    FILE *fp = fopen(path, "w");
    if (!fp) return;
    fprintf(fp, "%08x\n", (unsigned int)mask);
    fclose(fp);
}

bool fly_tour_self_test(void) {
    if (fly_tour_step_count() != FLY_TOUR_COMMIT + 1u || fly_tour_step_at(FLY_TOUR_COMMIT + 1u)) return false;
    for (size_t i = 0; i < fly_tour_step_count(); i++) {
        const fly_tour_step_t *s = fly_tour_step_at(i);
        if (!s || !s->title || !s->summary || !s->hint || !s->btn_label || !s->payload) return false;
    }
    uint32_t m = fly_tour_mark_done(fly_tour_mark_done(0u, FLY_TOUR_REVIEW), FLY_TOUR_REVIEW);
    return fly_tour_is_done(m, FLY_TOUR_REVIEW) && !fly_tour_is_done(m, FLY_TOUR_ASK) &&
           fly_tour_done_count(m) == 1 && fly_tour_mark_done(m, 99) == m;
}
