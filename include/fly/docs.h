#ifndef FLY_DOCS_H
#define FLY_DOCS_H

#include "fly/base.h"

typedef struct fly_doc_entry {
    const char *name;
    const char *text;
    size_t      len;
} fly_doc_entry_t;

typedef struct fly_doc_chunk {
    const char *doc_name;
    const char *heading;
    const char *text;
    size_t      len;
} fly_doc_chunk_t;

typedef struct fly_doc_hit {
    const char *doc_name;
    const char *heading;
    const char *text;
    size_t      len;
    double      score;
} fly_doc_hit_t;

/* Embedded documentation access (zero runtime disk I/O). */
size_t                 fly_docs_count(void);
const fly_doc_entry_t *fly_docs_at(size_t idx);
const fly_doc_entry_t *fly_docs_find(const char *name);

size_t                 fly_docs_chunk_count(void);
const fly_doc_chunk_t *fly_docs_chunks(void);

/* SQLite FTS5 BM25 ranked search over embedded doc chunks (caller frees *out_hits). */
[[nodiscard]] fly_status_t fly_docs_search(const char *query, size_t limit,
                                           fly_doc_hit_t **out_hits, size_t *out_count);

/* Low-level FTS5 engine helper implemented inside src/session/store_sqlite.c. */
[[nodiscard]] fly_status_t fly_store_docs_fts_search(
    const fly_doc_chunk_t *chunks,
    size_t                 chunk_count,
    const char            *query,
    size_t                 limit,
    fly_doc_hit_t        **out_hits,
    size_t                *out_count
);

/* Format doc list / search hits cleanly as Markdown text into out_buf. */
void fly_docs_format_list(fly_buf_t *out_buf);
void fly_docs_format_search(const char *query, size_t limit, fly_buf_t *out_buf);

#endif /* FLY_DOCS_H */
