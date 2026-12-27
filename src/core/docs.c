#include "fly/docs.h"
#include "fly_docs_gen.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static bool eq_ci_doc(const char *a, const char *b) {
    if (!a || !b) return false;
    while (*a && *b) {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return false;
        a++; b++;
    }
    return *a == '\0' && *b == '\0';
}

size_t fly_docs_count(void) {
    return k_fly_docs_count;
}

const fly_doc_entry_t *fly_docs_at(size_t idx) {
    if (idx >= k_fly_docs_count) return nullptr;
    return &k_fly_docs[idx];
}

const fly_doc_entry_t *fly_docs_find(const char *name) {
    if (!name || !name[0]) return nullptr;
    /* Exact match first */
    for (size_t i = 0; i < k_fly_docs_count; i++) {
        if (eq_ci_doc(k_fly_docs[i].name, name)) return &k_fly_docs[i];
    }
    /* Basename or suffix match (e.g. "commands.md" or "commands") */
    for (size_t i = 0; i < k_fly_docs_count; i++) {
        const char *slash = strrchr(k_fly_docs[i].name, '/');
        const char *base = slash ? slash + 1 : k_fly_docs[i].name;
        if (eq_ci_doc(base, name)) return &k_fly_docs[i];
        size_t nl = strlen(name);
        size_t bl = strlen(base);
        if (bl > nl + 3 && strncmp(base + bl - 3, ".md", 3) == 0 && strncasecmp(base, name, nl) == 0 && nl == bl - 3) {
            return &k_fly_docs[i];
        }
    }
    return nullptr;
}

size_t fly_docs_chunk_count(void) {
    return k_fly_doc_chunks_count;
}

const fly_doc_chunk_t *fly_docs_chunks(void) {
    return k_fly_doc_chunks;
}

fly_status_t fly_docs_search(const char *query, size_t limit,
                             fly_doc_hit_t **out_hits, size_t *out_count) {
    return fly_store_docs_fts_search(k_fly_doc_chunks, k_fly_doc_chunks_count, query, limit, out_hits, out_count);
}

void fly_docs_format_list(fly_buf_t *out_buf) {
    if (!out_buf) return;
    char hdr[128];
    snprintf(hdr, sizeof(hdr), "# Embedded Documentation (%zu docs, %zu searchable sections)\n\n",
             k_fly_docs_count, k_fly_doc_chunks_count);
    (void)fly_buf_append_cstr(out_buf, hdr);
    for (size_t i = 0; i < k_fly_docs_count; i++) {
        size_t secs = 0;
        for (size_t c = 0; c < k_fly_doc_chunks_count; c++) {
            if (strcmp(k_fly_doc_chunks[c].doc_name, k_fly_docs[i].name) == 0) secs++;
        }
        char line[256];
        snprintf(line, sizeof(line), "- `%s` (%zu bytes, %zu sections)\n",
                 k_fly_docs[i].name, k_fly_docs[i].len, secs);
        (void)fly_buf_append_cstr(out_buf, line);
    }
    (void)fly_buf_append_cstr(out_buf, "\nUse `/docs <name>` to read a doc or `/docs search <query>` to search.\n");
}

void fly_docs_format_search(const char *query, size_t limit, fly_buf_t *out_buf) {
    if (!out_buf) return;
    fly_doc_hit_t *hits = nullptr;
    size_t count = 0;
    if (fly_docs_search(query, limit, &hits, &count) != FLY_OK || count == 0) {
        free(hits);
        char msg[256];
        snprintf(msg, sizeof(msg), "No embedded documentation matches for `%s`.", query ? query : "");
        (void)fly_buf_append_cstr(out_buf, msg);
        return;
    }
    char hdr[256];
    snprintf(hdr, sizeof(hdr), "# Docs Search: `%s` (%zu hits)\n\n", query, count);
    (void)fly_buf_append_cstr(out_buf, hdr);
    for (size_t i = 0; i < count; i++) {
        char sh[384];
        snprintf(sh, sizeof(sh), "## %zu. %s — `%s`\n\n", i + 1, hits[i].heading, hits[i].doc_name);
        (void)fly_buf_append_cstr(out_buf, sh);
        size_t take = hits[i].len > 1400 ? 1400 : hits[i].len;
        (void)fly_buf_append(out_buf, hits[i].text, take);
        if (hits[i].len > take) (void)fly_buf_append_cstr(out_buf, "\n\n... (truncated; use `read` on this doc for full text)");
        (void)fly_buf_append_cstr(out_buf, "\n\n---\n\n");
    }
    free(hits);
}
