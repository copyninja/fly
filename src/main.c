#include "fly/registry.h"

#include <stdio.h>

int fly_cli_run(const fly_registry_t *reg, int argc, char **argv);

int main(int argc, char **argv) {
    fly_registry_t reg = {};
    fly_status_t st = fly_registry_init(&reg);
    if (st != FLY_OK) {
        fprintf(stderr, "fly: failed to initialize module registry: %s\n", fly_status_str(st));
        return 1;
    }

    int rc = fly_cli_run(&reg, argc, argv);
    fly_registry_shutdown(&reg);
    return rc;
}
