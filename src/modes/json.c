#include "fly/runtime.h"

#include <stdio.h>

int fly_mode_json_run(fly_runtime_t *rt, const char *prompt_text) {
    if (prompt_text == nullptr || prompt_text[0] == '\0') {
        fprintf(stderr, "fly: --mode json requires a prompt message or piped stdin\n");
        return 2;
    }
    fly_json_write_session_header(stdout, &rt->session);
    fly_status_t st = fly_runtime_run_prompt(rt, prompt_text);
    return (st == FLY_OK && rt->agent.error_message == nullptr) ? 0 : 1;
}
