#ifndef FLY_ALLOW_H
#define FLY_ALLOW_H

#include "fly/store.h"

/*
 * Decides which shell commands may run without asking. It only says yes to commands it fully understands:
 * variables, $(...), backticks, subshells, background jobs and redirects to files always end in "ask".
 */
typedef enum {
    FLY_ALLOW_ASK = 0,
    FLY_ALLOW_READ_ONLY, /* every part is on the built-in read-only list */
    FLY_ALLOW_RULE,      /* at least one part needed a rule */
} fly_allow_t;

/* `why` gets the rule that matched, or "read-only". A rule with dir = nullptr applies in any folder. */
fly_allow_t fly_allow_check(const char *cmd, const char *cwd, const fly_allow_rule_t *rules, size_t n_rules, char *why, size_t why_cap);

/* The "starts with" rule to offer for a command, and the folder it is for. False = only this exact command can be allowed. */
bool fly_allow_offer(const char *cmd, const char *cwd, char *out_prefix, size_t prefix_cap, char out_dir[1024]);

/* The words of a command that is only one command, after an optional "cd <folder> &&". False = more than that, or not understood. */
bool fly_allow_only_command(const char *cmd, char *out, size_t cap);

/* The folder a rule is saved under: symlinks resolved, and an isolated pane copy counts as the repo it came from. */
bool fly_allow_dir(const char *cwd, char out[1024]);

#endif /* FLY_ALLOW_H */
