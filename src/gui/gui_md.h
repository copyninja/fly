#ifndef FLY_GUI_MD_H
#define FLY_GUI_MD_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum : uint8_t {
    FLY_MD_SPAN_TEXT = 0,
    FLY_MD_SPAN_BOLD,
    FLY_MD_SPAN_ITALIC,
    FLY_MD_SPAN_CODE,
    FLY_MD_SPAN_LINK,
    FLY_MD_SPAN_STRIKE,
} fly_md_span_kind_t;

typedef struct fly_md_span {
    fly_md_span_kind_t kind;
    const char        *ptr;
    size_t             len;
    const char        *url;     /* target URL/path for FLY_MD_SPAN_LINK */
    size_t             url_len;
} fly_md_span_t;

typedef enum : uint8_t {
    FLY_MD_PARA = 0,
    FLY_MD_HEADING,
    FLY_MD_RULE,
    FLY_MD_QUOTE,
    FLY_MD_BULLET,
    FLY_MD_ORDERED,
    FLY_MD_TASK,
    FLY_MD_TABLE_HDR,
    FLY_MD_TABLE_ROW,
} fly_md_line_kind_t;

typedef struct fly_md_line {
    fly_md_line_kind_t kind;
    int                level;       /* heading 1..4 or list indent level */
    bool               checked;     /* task list */
    const char        *prefix;      /* ordered list number e.g. "1." */
    size_t             prefix_len;
    const char        *text;
    size_t             len;
} fly_md_line_t;

/* Classify one raw Markdown line. */
fly_md_line_t fly_md_classify_line(const char *line, size_t len);

/* Returns true if line is a Markdown table separator (| --- | :---: |). */
bool fly_md_is_table_sep(const char *line, size_t len);

/* Split a Markdown table row into cell slices (caller provides cells/lens arrays). */
size_t fly_md_split_table_row(const char *line, size_t len, const char **cells, size_t *lens, size_t max_cols);

/* Parse inline Markdown (**bold**, *italic*, `code`, [link](url), ~~strike~~) into spans. */
size_t fly_md_parse_inline(const char *text, size_t len, fly_md_span_t *out, size_t max_spans);

const char *fly_md_demo(void);
bool        fly_md_self_test(void);

#endif /* FLY_GUI_MD_H */
