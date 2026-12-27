#include "fly/runtime.h"

#include <stdio.h>
#include <string.h>

int fly_mode_print_run(fly_runtime_t *rt, const char *prompt_text) {
    if (prompt_text == nullptr || prompt_text[0] == '\0') {
        fprintf(stderr, "fly: --print requires a prompt message or piped stdin\n");
        return 2;
    }
    fly_status_t st = fly_runtime_run_prompt(rt, prompt_text);
    if (st != FLY_OK) {
        fprintf(stderr, "fly: %s\n", fly_status_str(st));
        return 1;
    }
    if (rt->agent.error_message != nullptr && rt->agent.error_message[0] != '\0') {
        fprintf(stderr, "fly: %s\n", rt->agent.error_message);
        return 1;
    }
    if (rt->last_assistant_text != nullptr && rt->last_assistant_text[0] != '\0') {
        fputs(rt->last_assistant_text, stdout);
        if (rt->last_assistant_text[strlen(rt->last_assistant_text) - 1] != '\n') {
            putchar('\n');
        }
    }
    fflush(stdout);
    return 0;
}
