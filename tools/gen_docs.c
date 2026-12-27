#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/*
 * Build-time documentation embedder (100% portable C23: works with clang, GCC, ftlc, MSVC).
 * Splits Markdown files on # / ## headings into searchable chunks and emits raw hex byte
 * arrays into a single header (build/fly_docs_gen.h).
 */

typedef struct gen_chunk {
    char  *doc_name;
    char  *heading;
    char  *data;
    size_t len;
} gen_chunk_t;

typedef struct gen_doc {
    char  *name;
    char  *data;
    size_t len;
} gen_doc_t;

static char *read_file_all(const char *path, size_t *out_len) {
    FILE *fp = fopen(path, "rb");
    if (!fp) return NULL;
    if (fseek(fp, 0, SEEK_END) != 0) { fclose(fp); return NULL; }
    long sz = ftell(fp);
    if (sz < 0) { fclose(fp); return NULL; }
    if (fseek(fp, 0, SEEK_SET) != 0) { fclose(fp); return NULL; }
    char *buf = (char *)malloc((size_t)sz + 1);
    if (!buf) { fclose(fp); return NULL; }
    size_t got = sz > 0 ? fread(buf, 1, (size_t)sz, fp) : 0;
    fclose(fp);
    buf[got] = '\0';
    *out_len = got;
    return buf;
}

static char *dup_str(const char *s, size_t n) {
    char *p = (char *)malloc(n + 1);
    if (!p) return NULL;
    if (n > 0) memcpy(p, s, n);
    p[n] = '\0';
    return p;
}

static void emit_hex_array(FILE *fp, const char *sym, const char *data, size_t len) {
    fprintf(fp, "static const unsigned char %s[%zu] = {\n", sym, len + 1);
    for (size_t i = 0; i < len; i++) {
        if (i % 16 == 0) fputs("    ", fp);
        fprintf(fp, "0x%02x,", (unsigned char)data[i]);
        if (i % 16 == 15) fputc('\n', fp);
    }
    if (len % 16 != 0) fputc('\n', fp);
    fputs("    0x00\n};\n", fp);
}

static void emit_c_str(FILE *fp, const char *s) {
    fputc('"', fp);
    for (const char *p = s; *p; p++) {
        unsigned char c = (unsigned char)*p;
        if (c == '\\') fputs("\\\\", fp);
        else if (c == '"') fputs("\\\"", fp);
        else if (c == '\n') fputs("\\n", fp);
        else if (c == '\r') fputs("\\r", fp);
        else if (c == '\t') fputs("\\t", fp);
        else fputc((char)c, fp);
    }
    fputc('"', fp);
}

static int is_markdown(const char *path) {
    size_t n = strlen(path);
    return (n > 3 && strcmp(path + n - 3, ".md") == 0);
}

static void push_chunk(gen_chunk_t **arr, size_t *cnt, size_t *cap,
                       const char *doc_name, const char *heading, const char *data, size_t len) {
    while (len > 0 && (*data == '\n' || *data == '\r')) { data++; len--; }
    while (len > 0 && (data[len - 1] == '\n' || data[len - 1] == '\r' || data[len - 1] == ' ')) len--;
    if (len == 0) return;
    if (*cnt == *cap) {
        size_t ncap = (*cap == 0) ? 32 : (*cap * 2);
        *arr = (gen_chunk_t *)realloc(*arr, ncap * sizeof(gen_chunk_t));
        *cap = ncap;
    }
    (*arr)[*cnt].doc_name = dup_str(doc_name, strlen(doc_name));
    (*arr)[*cnt].heading  = dup_str(heading, strlen(heading));
    (*arr)[*cnt].data     = dup_str(data, len);
    (*arr)[*cnt].len      = len;
    (*cnt)++;
}

int main(int argc, char **argv) {
    const char *out_path = NULL;
    const char *source_root = ".";
    const char *files[64];
    size_t nfiles = 0;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--out") == 0 && i + 1 < argc) {
            out_path = argv[++i];
        } else if (strcmp(argv[i], "--source-root") == 0 && i + 1 < argc) {
            source_root = argv[++i];
        } else if (nfiles < 64) {
            files[nfiles++] = argv[i];
        }
    }
    if (!out_path) {
        fprintf(stderr, "usage: gen_docs --out <path> [--source-root <dir>] <files...>\n");
        return 1;
    }

    gen_doc_t *docs = NULL;
    size_t ndocs = 0, dcap = 0;
    gen_chunk_t *chunks = NULL;
    size_t nchunks = 0, ccap = 0;

    for (size_t fi = 0; fi < nfiles; fi++) {
        char full[2048];
        snprintf(full, sizeof(full), "%s/%s", source_root, files[fi]);
        size_t len = 0;
        char *raw = read_file_all(full, &len);
        if (!raw) {
            fprintf(stderr, "gen_docs: warning: skipping missing %s\n", full);
            continue;
        }
        if (ndocs == dcap) {
            dcap = dcap == 0 ? 16 : dcap * 2;
            docs = (gen_doc_t *)realloc(docs, dcap * sizeof(gen_doc_t));
        }
        docs[ndocs].name = dup_str(files[fi], strlen(files[fi]));
        docs[ndocs].data = raw;
        docs[ndocs].len  = len;
        ndocs++;

        if (!is_markdown(files[fi])) {
            push_chunk(&chunks, &nchunks, &ccap, files[fi], files[fi], raw, len);
            continue;
        }

        /* Split Markdown on top-level # / ## headings (ignoring headings inside ``` fences). */
        char cur_heading[256];
        snprintf(cur_heading, sizeof(cur_heading), "%s", files[fi]);
        size_t sec_start = 0;
        size_t pos = 0;
        int in_fence = 0;
        while (pos < len) {
            size_t nl = pos;
            while (nl < len && raw[nl] != '\n') nl++;
            size_t ll = nl - pos;
            const char *ln = raw + pos;
            if (ll >= 3 && memcmp(ln, "```", 3) == 0) {
                in_fence = !in_fence;
            } else if (!in_fence && ll >= 2 && ln[0] == '#') {
                size_t h = 0;
                while (h < ll && ln[h] == '#') h++;
                if (h <= 2 && h < ll && ln[h] == ' ') {
                    if (pos > sec_start) {
                        push_chunk(&chunks, &nchunks, &ccap, files[fi], cur_heading, raw + sec_start, pos - sec_start);
                    }
                    size_t ts = h + 1;
                    size_t tl = ll - ts;
                    while (tl > 0 && (ln[ts + tl - 1] == '\r' || ln[ts + tl - 1] == ' ')) tl--;
                    if (tl >= sizeof(cur_heading)) tl = sizeof(cur_heading) - 1;
                    memcpy(cur_heading, ln + ts, tl);
                    cur_heading[tl] = '\0';
                    sec_start = pos;
                }
            }
            if (nl >= len) break;
            pos = nl + 1;
        }
        if (len > sec_start) {
            push_chunk(&chunks, &nchunks, &ccap, files[fi], cur_heading, raw + sec_start, len - sec_start);
        }
    }

    FILE *out = fopen(out_path, "wb");
    if (!out) {
        fprintf(stderr, "gen_docs: cannot write %s\n", out_path);
        return 1;
    }

    fputs("/* Generated by tools/gen_docs.c — do not edit manually. */\n", out);
    fputs("#ifndef FLY_DOCS_GEN_H\n#define FLY_DOCS_GEN_H\n\n", out);
    fputs("#include \"fly/docs.h\"\n\n", out);

    for (size_t i = 0; i < ndocs; i++) {
        char sym[64];
        snprintf(sym, sizeof(sym), "k_fly_doc_bytes_%zu", i);
        emit_hex_array(out, sym, docs[i].data, docs[i].len);
    }
    fprintf(out, "\nstatic const fly_doc_entry_t k_fly_docs[%zu] = {\n", ndocs > 0 ? ndocs : 1);
    if (ndocs == 0) {
        fputs("    { \"\", \"\", 0 }\n", out);
    } else {
        for (size_t i = 0; i < ndocs; i++) {
            fputs("    { ", out);
            emit_c_str(out, docs[i].name);
            fprintf(out, ", (const char *)k_fly_doc_bytes_%zu, %zu },\n", i, docs[i].len);
        }
    }
    fprintf(out, "};\nstatic const size_t k_fly_docs_count = %zu;\n\n", ndocs);

    for (size_t i = 0; i < nchunks; i++) {
        char sym[64];
        snprintf(sym, sizeof(sym), "k_fly_chunk_bytes_%zu", i);
        emit_hex_array(out, sym, chunks[i].data, chunks[i].len);
    }
    fprintf(out, "\nstatic const fly_doc_chunk_t k_fly_doc_chunks[%zu] = {\n", nchunks > 0 ? nchunks : 1);
    if (nchunks == 0) {
        fputs("    { \"\", \"\", \"\", 0 }\n", out);
    } else {
        for (size_t i = 0; i < nchunks; i++) {
            fputs("    { ", out);
            emit_c_str(out, chunks[i].doc_name);
            fputs(", ", out);
            emit_c_str(out, chunks[i].heading);
            fprintf(out, ", (const char *)k_fly_chunk_bytes_%zu, %zu },\n", i, chunks[i].len);
        }
    }
    fprintf(out, "};\nstatic const size_t k_fly_doc_chunks_count = %zu;\n\n", nchunks);
    fputs("#endif /* FLY_DOCS_GEN_H */\n", out);
    fclose(out);

    for (size_t i = 0; i < ndocs; i++) { free(docs[i].name); free(docs[i].data); }
    free(docs);
    for (size_t i = 0; i < nchunks; i++) { free(chunks[i].doc_name); free(chunks[i].heading); free(chunks[i].data); }
    free(chunks);
    return 0;
}
