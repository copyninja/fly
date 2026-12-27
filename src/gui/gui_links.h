#ifndef FLY_GUI_LINKS_H
#define FLY_GUI_LINKS_H

#include <stdbool.h>
#include <stddef.h>

typedef struct fly_link_span {
    size_t start;
    size_t end;
    bool   is_url;
    char   target[1024]; /* URL or resolved absolute local filesystem path */
} fly_link_span_t;

/* Scan UTF-8 text for clickable URLs (http/https/file) and existing file paths (handles ~/ and :line[:col]). */
size_t fly_links_find(const char *text, size_t len, const char *base_cwd,
                      fly_link_span_t *out, size_t max_links);

/* Resolve a candidate link target (URL or local path) to a launchable URI (returns false if invalid/missing). */
bool fly_link_resolve_single(const char *raw, size_t len, const char *base_cwd,
                             bool *out_is_url, char *out_target, size_t cap);

/* Open a URL or local path via SDL_OpenURL (percent-encoding local paths as file:// URIs). */
bool fly_link_open(const char *target, bool is_url);

/* Headless unit self-test. */
bool fly_links_self_test(void);

#endif /* FLY_GUI_LINKS_H */
