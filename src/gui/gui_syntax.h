#ifndef FLY_GUI_SYNTAX_H
#define FLY_GUI_SYNTAX_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum : uint8_t {
    FLY_TOK_PLAIN = 0,
    FLY_TOK_KEYWORD,
    FLY_TOK_STRING,
    FLY_TOK_COMMENT,
    FLY_TOK_NUMBER,
    FLY_TOK_PREPROC,
} fly_tok_kind_t;

typedef struct fly_tok_span {
    size_t         start;
    size_t         end;
    fly_tok_kind_t kind;
} fly_tok_span_t;

/* Tokenize one line of source code into non-overlapping spans (returns span count). */
size_t fly_syntax_tokenize_line(const char *line, size_t len, const char *lang,
                                fly_tok_span_t *out, size_t max_spans);

/* Side-by-side diff row representation. */
typedef enum : uint8_t {
    FLY_DIFF_CTX = 0,
    FLY_DIFF_HUNK,
    FLY_DIFF_ADD,
    FLY_DIFF_DEL,
} fly_diff_kind_t;

typedef struct fly_diff_pair {
    int             hunk_idx;
    bool            is_hunk;
    const char     *left_ptr;
    size_t          left_len;
    fly_diff_kind_t left_kind;
    const char     *right_ptr;
    size_t          right_len;
    fly_diff_kind_t right_kind;
} fly_diff_pair_t;

/* Pair unified diff lines into side-by-side rows (caller frees *out_pairs). */
void fly_diff_build_split(const char *text, size_t len, fly_diff_pair_t **out_pairs, size_t *out_count);

/* Extract target file path from unified diff headers (+++ b/... or --- a/...). */
bool fly_diff_extract_path(const char *diff_text, size_t len, char *out_path, size_t cap);

/* Format an exact oldText -> newText edit replacement as a unified diff hunk (caller frees). */
char *fly_diff_format_replace(const char *old_text, size_t old_len,
                              const char *new_text, size_t new_len);

/* Apply (reverse=false) or revert (reverse=true) a single hunk in diff_text atomically on disk. */
bool fly_diff_apply_hunk(const char *file_path, const char *diff_text, size_t len,
                         int hunk_idx, bool reverse, char *err, size_t err_cap);

/* High-contrast selectable syntax highlighting themes. */
typedef struct fly_syntax_rgb {
    uint8_t r, g, b;
} fly_syntax_rgb_t;

typedef struct fly_syntax_theme {
    const char      *name;
    bool             is_light;
    fly_syntax_rgb_t plain;
    fly_syntax_rgb_t keyword;
    fly_syntax_rgb_t string;
    fly_syntax_rgb_t comment;
    fly_syntax_rgb_t number;
    fly_syntax_rgb_t preproc;
} fly_syntax_theme_t;

int  fly_syntax_theme_count(void);
const char *fly_syntax_theme_name(int idx);
int  fly_syntax_theme_parse(const char *name); /* 0="auto" */
void fly_syntax_resolve_theme(int idx, bool is_light, bool is_warm, fly_syntax_theme_t *out);

bool fly_syntax_self_test(void);

#endif /* FLY_GUI_SYNTAX_H */
