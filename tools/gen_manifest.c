#define _POSIX_C_SOURCE 200809L

#include <ctype.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

/* ------------------------------------------------------------------------- */
/* Minimal portable SHA-256 (FIPS 180-4) for manifest content hashing.       */
/* ------------------------------------------------------------------------- */

typedef struct {
    uint32_t state[8];
    uint64_t bitlen;
    uint8_t  data[64];
    size_t   datalen;
} sha256_ctx_t;

static constexpr uint32_t SHA256_K[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
    0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
    0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
    0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
    0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
    0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
    0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
    0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u,
};

static inline uint32_t rotr32(uint32_t x, unsigned n) {
    return (x >> n) | (x << (32u - n));
}

static void sha256_transform(sha256_ctx_t *ctx, const uint8_t block[64]) {
    uint32_t m[64];
    for (size_t i = 0, j = 0; i < 16; ++i, j += 4) {
        m[i] = ((uint32_t)block[j] << 24) |
               ((uint32_t)block[j + 1] << 16) |
               ((uint32_t)block[j + 2] << 8) |
               ((uint32_t)block[j + 3]);
    }
    for (size_t i = 16; i < 64; ++i) {
        uint32_t s0 = rotr32(m[i - 15], 7) ^ rotr32(m[i - 15], 18) ^ (m[i - 15] >> 3);
        uint32_t s1 = rotr32(m[i - 2], 17) ^ rotr32(m[i - 2], 19) ^ (m[i - 2] >> 10);
        m[i] = m[i - 16] + s0 + m[i - 7] + s1;
    }

    uint32_t a = ctx->state[0];
    uint32_t b = ctx->state[1];
    uint32_t c = ctx->state[2];
    uint32_t d = ctx->state[3];
    uint32_t e = ctx->state[4];
    uint32_t f = ctx->state[5];
    uint32_t g = ctx->state[6];
    uint32_t h = ctx->state[7];

    for (size_t i = 0; i < 64; ++i) {
        uint32_t s1 = rotr32(e, 6) ^ rotr32(e, 11) ^ rotr32(e, 25);
        uint32_t ch = (e & f) ^ ((~e) & g);
        uint32_t t1 = h + s1 + ch + SHA256_K[i] + m[i];
        uint32_t s0 = rotr32(a, 2) ^ rotr32(a, 13) ^ rotr32(a, 22);
        uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        uint32_t t2 = s0 + maj;

        h = g;
        g = f;
        f = e;
        e = d + t1;
        d = c;
        c = b;
        b = a;
        a = t1 + t2;
    }

    ctx->state[0] += a;
    ctx->state[1] += b;
    ctx->state[2] += c;
    ctx->state[3] += d;
    ctx->state[4] += e;
    ctx->state[5] += f;
    ctx->state[6] += g;
    ctx->state[7] += h;
}

static void sha256_init(sha256_ctx_t *ctx) {
    ctx->datalen = 0;
    ctx->bitlen = 0;
    ctx->state[0] = 0x6a09e667u;
    ctx->state[1] = 0xbb67ae85u;
    ctx->state[2] = 0x3c6ef372u;
    ctx->state[3] = 0xa54ff53au;
    ctx->state[4] = 0x510e527fu;
    ctx->state[5] = 0x9b05688cu;
    ctx->state[6] = 0x1f83d9abu;
    ctx->state[7] = 0x5be0cd19u;
}

static void sha256_update(sha256_ctx_t *ctx, const uint8_t *data, size_t len) {
    for (size_t i = 0; i < len; ++i) {
        ctx->data[ctx->datalen++] = data[i];
        if (ctx->datalen == 64) {
            sha256_transform(ctx, ctx->data);
            ctx->bitlen += 512;
            ctx->datalen = 0;
        }
    }
}

static void sha256_final(sha256_ctx_t *ctx, uint8_t hash[32]) {
    size_t i = ctx->datalen;
    if (ctx->datalen < 56) {
        ctx->data[i++] = 0x80;
        while (i < 56) {
            ctx->data[i++] = 0x00;
        }
    } else {
        ctx->data[i++] = 0x80;
        while (i < 64) {
            ctx->data[i++] = 0x00;
        }
        sha256_transform(ctx, ctx->data);
        memset(ctx->data, 0, 56);
    }

    ctx->bitlen += (uint64_t)ctx->datalen * 8u;
    ctx->data[63] = (uint8_t)(ctx->bitlen);
    ctx->data[62] = (uint8_t)(ctx->bitlen >> 8);
    ctx->data[61] = (uint8_t)(ctx->bitlen >> 16);
    ctx->data[60] = (uint8_t)(ctx->bitlen >> 24);
    ctx->data[59] = (uint8_t)(ctx->bitlen >> 32);
    ctx->data[58] = (uint8_t)(ctx->bitlen >> 40);
    ctx->data[57] = (uint8_t)(ctx->bitlen >> 48);
    ctx->data[56] = (uint8_t)(ctx->bitlen >> 56);
    sha256_transform(ctx, ctx->data);

    for (i = 0; i < 4; ++i) {
        hash[i]      = (uint8_t)((ctx->state[0] >> (24u - i * 8u)) & 0xffu);
        hash[i + 4]  = (uint8_t)((ctx->state[1] >> (24u - i * 8u)) & 0xffu);
        hash[i + 8]  = (uint8_t)((ctx->state[2] >> (24u - i * 8u)) & 0xffu);
        hash[i + 12] = (uint8_t)((ctx->state[3] >> (24u - i * 8u)) & 0xffu);
        hash[i + 16] = (uint8_t)((ctx->state[4] >> (24u - i * 8u)) & 0xffu);
        hash[i + 20] = (uint8_t)((ctx->state[5] >> (24u - i * 8u)) & 0xffu);
        hash[i + 24] = (uint8_t)((ctx->state[6] >> (24u - i * 8u)) & 0xffu);
        hash[i + 28] = (uint8_t)((ctx->state[7] >> (24u - i * 8u)) & 0xffu);
    }
}

static void sha256_hex(const uint8_t *data, size_t len, char out_hex[65]) {
    sha256_ctx_t ctx;
    uint8_t digest[32];
    static constexpr char HEX[] = "0123456789abcdef";

    sha256_init(&ctx);
    sha256_update(&ctx, data, len);
    sha256_final(&ctx, digest);
    for (size_t i = 0; i < 32; ++i) {
        out_hex[i * 2]     = HEX[digest[i] >> 4];
        out_hex[i * 2 + 1] = HEX[digest[i] & 0x0fu];
    }
    out_hex[64] = '\0';
}

/* ------------------------------------------------------------------------- */
/* Manifest parsing & codegen.                                               */
/* ------------------------------------------------------------------------- */

typedef struct {
    char *symbol;
    char *path;
} module_entry_t;

typedef struct {
    module_entry_t *items;
    size_t          count;
    size_t          cap;
} module_list_t;

static void list_free(module_list_t *list) {
    for (size_t i = 0; i < list->count; ++i) {
        free(list->items[i].symbol);
        free(list->items[i].path);
    }
    free(list->items);
    list->items = nullptr;
    list->count = 0;
    list->cap = 0;
}

static bool is_valid_ident(const char *s) {
    if (s == nullptr || s[0] == '\0') {
        return false;
    }
    if (!isalpha((unsigned char)s[0]) && s[0] != '_') {
        return false;
    }
    for (size_t i = 1; s[i] != '\0'; ++i) {
        if (!isalnum((unsigned char)s[i]) && s[i] != '_') {
            return false;
        }
    }
    return true;
}

static char *dup_str(const char *s) {
    size_t n = strlen(s);
    char *out = malloc(n + 1);
    if (out != nullptr) {
        memcpy(out, s, n + 1);
    }
    return out;
}

static void write_c_escaped(FILE *fp, const char *s) {
    fputc('"', fp);
    for (size_t i = 0; s[i] != '\0'; ++i) {
        unsigned char ch = (unsigned char)s[i];
        switch (ch) {
            case '\\': fputs("\\\\", fp); break;
            case '"':  fputs("\\\"", fp); break;
            case '\n': fputs("\\n", fp); break;
            case '\r': fputs("\\r", fp); break;
            case '\t': fputs("\\t", fp); break;
            default:   fputc(ch, fp); break;
        }
    }
    fputc('"', fp);
}

static bool read_entire_file(const char *path, char **out_buf, size_t *out_len) {
    FILE *fp = fopen(path, "rb");
    if (fp == nullptr) {
        return false;
    }
    if (fseek(fp, 0, SEEK_END) != 0) {
        fclose(fp);
        return false;
    }
    long sz = ftell(fp);
    if (sz < 0) {
        fclose(fp);
        return false;
    }
    if (fseek(fp, 0, SEEK_SET) != 0) {
        fclose(fp);
        return false;
    }
    char *buf = malloc((size_t)sz + 1);
    if (buf == nullptr) {
        fclose(fp);
        return false;
    }
    size_t got = fread(buf, 1, (size_t)sz, fp);
    fclose(fp);
    if (got != (size_t)sz) {
        free(buf);
        return false;
    }
    buf[sz] = '\0';
    *out_buf = buf;
    *out_len = (size_t)sz;
    return true;
}

static bool file_exists_under(const char *root, const char *rel_path) {
    struct stat st;
    if (rel_path[0] == '/') {
        return stat(rel_path, &st) == 0 && S_ISREG(st.st_mode);
    }
    size_t root_len = strlen(root);
    size_t rel_len = strlen(rel_path);
    char *full = malloc(root_len + 1 + rel_len + 1);
    if (full == nullptr) {
        return false;
    }
    memcpy(full, root, root_len);
    full[root_len] = '/';
    memcpy(full + root_len + 1, rel_path, rel_len + 1);
    bool ok = (stat(full, &st) == 0 && S_ISREG(st.st_mode));
    free(full);
    return ok;
}

static bool parse_manifest(const char *content, const char *source_root, const char *manifest_path, module_list_t *list) {
    size_t line_no = 0;
    const char *p = content;

    while (*p != '\0') {
        ++line_no;
        const char *line_start = p;
        while (*p != '\0' && *p != '\n') {
            ++p;
        }
        size_t line_len = (size_t)(p - line_start);
        if (*p == '\n') {
            ++p;
        }

        while (line_len > 0 && isspace((unsigned char)line_start[0])) {
            ++line_start;
            --line_len;
        }
        while (line_len > 0 && isspace((unsigned char)line_start[line_len - 1])) {
            --line_len;
        }
        if (line_len == 0 || line_start[0] == '#') {
            continue;
        }

        char *line = malloc(line_len + 1);
        if (line == nullptr) {
            fprintf(stderr, "gen_manifest: out of memory\n");
            return false;
        }
        memcpy(line, line_start, line_len);
        line[line_len] = '\0';

        char *tok_sym = strtok(line, " \t");
        char *tok_path = strtok(nullptr, " \t");
        char *extra = strtok(nullptr, " \t");

        if (tok_sym == nullptr || tok_path == nullptr || extra != nullptr) {
            fprintf(stderr, "%s:%zu: expected '<symbol> <source_path>'\n", manifest_path, line_no);
            free(line);
            return false;
        }
        if (!is_valid_ident(tok_sym)) {
            fprintf(stderr, "%s:%zu: invalid module symbol '%s'\n", manifest_path, line_no, tok_sym);
            free(line);
            return false;
        }
        for (size_t i = 0; i < list->count; ++i) {
            if (strcmp(list->items[i].symbol, tok_sym) == 0) {
                fprintf(stderr, "%s:%zu: duplicate module symbol '%s'\n", manifest_path, line_no, tok_sym);
                free(line);
                return false;
            }
        }
        if (!file_exists_under(source_root, tok_path)) {
            fprintf(stderr, "%s:%zu: module source file not found: %s\n", manifest_path, line_no, tok_path);
            free(line);
            return false;
        }

        if (list->count == list->cap) {
            size_t new_cap = list->cap == 0 ? 16 : list->cap * 2;
            module_entry_t *grown = realloc(list->items, new_cap * sizeof(module_entry_t));
            if (grown == nullptr) {
                fprintf(stderr, "gen_manifest: out of memory\n");
                free(line);
                return false;
            }
            list->items = grown;
            list->cap = new_cap;
        }
        list->items[list->count].symbol = dup_str(tok_sym);
        list->items[list->count].path = dup_str(tok_path);
        if (list->items[list->count].symbol == nullptr || list->items[list->count].path == nullptr) {
            fprintf(stderr, "gen_manifest: out of memory\n");
            free(line);
            return false;
        }
        ++list->count;
        free(line);
    }

    return true;
}

static bool write_modules_inc(const char *path, const module_list_t *list) {
    FILE *fp = fopen(path, "wb");
    if (fp == nullptr) {
        fprintf(stderr, "gen_manifest: cannot write %s: %s\n", path, strerror(errno));
        return false;
    }
    fputs("/* Generated by tools/gen_manifest.c — do not edit manually. */\n", fp);
    for (size_t i = 0; i < list->count; ++i) {
        fprintf(fp, "FLY_DECL(%s)\n", list->items[i].symbol);
    }
    if (fclose(fp) != 0) {
        fprintf(stderr, "gen_manifest: close failed for %s: %s\n", path, strerror(errno));
        return false;
    }
    return true;
}

static bool write_sources_list(const char *path, const module_list_t *list) {
    FILE *fp = fopen(path, "wb");
    if (fp == nullptr) {
        fprintf(stderr, "gen_manifest: cannot write %s: %s\n", path, strerror(errno));
        return false;
    }
    for (size_t i = 0; i < list->count; ++i) {
        fprintf(fp, "%s\n", list->items[i].path);
    }
    if (fclose(fp) != 0) {
        fprintf(stderr, "gen_manifest: close failed for %s: %s\n", path, strerror(errno));
        return false;
    }
    return true;
}

static bool write_build_info_h(
    const char          *path,
    const char          *source_root,
    const char          *manifest_path,
    const char          *compiler,
    const char          *flags,
    const char          *target,
    const char           manifest_sha256[65],
    const module_list_t *list
) {
    FILE *fp = fopen(path, "wb");
    if (fp == nullptr) {
        fprintf(stderr, "gen_manifest: cannot write %s: %s\n", path, strerror(errno));
        return false;
    }

    fputs("/* Generated by tools/gen_manifest.c — do not edit manually. */\n", fp);
    fputs("#ifndef FLY_BUILD_INFO_H\n#define FLY_BUILD_INFO_H\n\n", fp);
    fputs("#define FLY_BUILD_SOURCE_ROOT ", fp);
    write_c_escaped(fp, source_root);
    fputc('\n', fp);
    fputs("#define FLY_BUILD_MANIFEST_PATH ", fp);
    write_c_escaped(fp, manifest_path);
    fputc('\n', fp);
    fputs("#define FLY_BUILD_COMPILER ", fp);
    write_c_escaped(fp, compiler);
    fputc('\n', fp);
    fputs("#define FLY_BUILD_FLAGS ", fp);
    write_c_escaped(fp, flags);
    fputc('\n', fp);
    fputs("#define FLY_BUILD_TARGET ", fp);
    write_c_escaped(fp, target);
    fputc('\n', fp);
    fputs("#define FLY_BUILD_MANIFEST_SHA256 ", fp);
    write_c_escaped(fp, manifest_sha256);
    fputc('\n', fp);
    fprintf(fp, "#define FLY_BUILD_MODULE_COUNT %zuu\n\n", list->count);

    fputs("static const char *const FLY_BUILD_MODULE_SOURCES[] = {\n", fp);
    for (size_t i = 0; i < list->count; ++i) {
        fputs("    ", fp);
        write_c_escaped(fp, list->items[i].path);
        fputs(",\n", fp);
    }
    fputs("};\n\n#endif /* FLY_BUILD_INFO_H */\n", fp);

    if (fclose(fp) != 0) {
        fprintf(stderr, "gen_manifest: close failed for %s: %s\n", path, strerror(errno));
        return false;
    }
    return true;
}

static void usage(FILE *fp) {
    fputs(
        "Usage: gen_manifest --source-root <dir> --manifest <file> --out-dir <dir>\n"
        "                    --compiler <cc> --flags <flags> --target <triple>\n",
        fp
    );
}

int main(int argc, char **argv) {
    const char *source_root = nullptr;
    const char *manifest_path = nullptr;
    const char *out_dir = nullptr;
    const char *compiler = "clang";
    const char *flags = "-std=c23 -O2";
    const char *target = "unknown";

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--source-root") == 0 && i + 1 < argc) {
            source_root = argv[++i];
        } else if (strcmp(argv[i], "--manifest") == 0 && i + 1 < argc) {
            manifest_path = argv[++i];
        } else if (strcmp(argv[i], "--out-dir") == 0 && i + 1 < argc) {
            out_dir = argv[++i];
        } else if (strcmp(argv[i], "--compiler") == 0 && i + 1 < argc) {
            compiler = argv[++i];
        } else if (strcmp(argv[i], "--flags") == 0 && i + 1 < argc) {
            flags = argv[++i];
        } else if (strcmp(argv[i], "--target") == 0 && i + 1 < argc) {
            target = argv[++i];
        } else if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            usage(stdout);
            return 0;
        } else {
            fprintf(stderr, "gen_manifest: unknown argument '%s'\n", argv[i]);
            usage(stderr);
            return 2;
        }
    }

    if (source_root == nullptr || manifest_path == nullptr || out_dir == nullptr) {
        usage(stderr);
        return 2;
    }

    char *content = nullptr;
    size_t content_len = 0;
    if (!read_entire_file(manifest_path, &content, &content_len)) {
        fprintf(stderr, "gen_manifest: cannot read %s: %s\n", manifest_path, strerror(errno));
        return 1;
    }

    char manifest_sha256[65];
    sha256_hex((const uint8_t *)content, content_len, manifest_sha256);

    module_list_t list = {};
    if (!parse_manifest(content, source_root, manifest_path, &list)) {
        free(content);
        list_free(&list);
        return 1;
    }
    free(content);

    size_t out_len = strlen(out_dir);
    char *inc_path = malloc(out_len + 32);
    char *hdr_path = malloc(out_len + 32);
    char *src_path = malloc(out_len + 32);
    if (inc_path == nullptr || hdr_path == nullptr || src_path == nullptr) {
        fprintf(stderr, "gen_manifest: out of memory\n");
        free(inc_path);
        free(hdr_path);
        free(src_path);
        list_free(&list);
        return 1;
    }
    snprintf(inc_path, out_len + 32, "%s/fly_modules.inc", out_dir);
    snprintf(hdr_path, out_len + 32, "%s/fly_build_info.h", out_dir);
    snprintf(src_path, out_len + 32, "%s/fly_module_sources.list", out_dir);

    bool ok = write_modules_inc(inc_path, &list) &&
              write_build_info_h(hdr_path, source_root, manifest_path, compiler, flags, target, manifest_sha256, &list) &&
              write_sources_list(src_path, &list);

    free(inc_path);
    free(hdr_path);
    free(src_path);
    list_free(&list);
    return ok ? 0 : 1;
}
