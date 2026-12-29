#define _POSIX_C_SOURCE 200809L

#include "fly/docs.h"
#include "fly/registry.h"
#include "fly/runtime.h"
#include "fly/store.h"
#include "fly_build_info.h"
#include "rebuild.h"

#ifdef FLY_HAVE_GUI
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif
int fly_gui_export_session(fly_store_t *store, const char *session_id,
                           const char *fmt_str, const char *out_path);
#endif

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#ifdef FLY_HAVE_GUI
static int exec_self_reload(const char *argv0) {
    char exe[4096] = { 0 };
#ifdef __APPLE__
    uint32_t sz = (uint32_t)sizeof(exe);
    if (_NSGetExecutablePath(exe, &sz) == 0) {
        char resolved[4096];
        if (realpath(exe, resolved) != nullptr) snprintf(exe, sizeof(exe), "%s", resolved);
    }
#elif defined(__linux__)
    ssize_t rl = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
    if (rl > 0) exe[rl] = '\0';
#endif
    if (!exe[0] && argv0 && argv0[0]) {
        if (realpath(argv0, exe) == nullptr) snprintf(exe, sizeof(exe), "%s", argv0);
    }
    if (!exe[0]) {
        fprintf(stderr, "fly: hot reload failed to resolve executable path\n");
        return 1;
    }
    char *const new_argv[] = { exe, nullptr };
    execv(exe, new_argv);
    perror("fly: execv after hot reload failed");
    return 1;
}
#endif

static void print_json_escaped(const char *s) {
    putchar('"');
    for (size_t i = 0; s[i] != '\0'; ++i) {
        unsigned char ch = (unsigned char)s[i];
        switch (ch) {
            case '\\': fputs("\\\\", stdout); break;
            case '"':  fputs("\\\"", stdout); break;
            case '\n': fputs("\\n", stdout); break;
            case '\r': fputs("\\r", stdout); break;
            case '\t': fputs("\\t", stdout); break;
            default:
                if (ch < 0x20) printf("\\u%04x", ch);
                else putchar(ch);
                break;
        }
    }
    putchar('"');
}

static void print_usage(FILE *fp) {
    fputs(
        "fly " FLY_VERSION " — Pi core in C23 (SQLite + TOML + compile-time modules)\n\n"
        "Usage:\n"
        "  fly [options] [prompt...]\n"
        "  fly search <fts5-query> [--db <path>]\n"
        "  fly export <session-id> [--format jsonl|md|html|json|docx] [--out <path>] [--db <path>]\n"
        "  fly trace [summary|export] [--session <id>] [--limit <n>] [--out <path>] [--db <path>]\n"
        "  fly script <file.c> [args...]\n"
        "  fly --docs [search <query> | <name>]\n"
        "  fly rebuild [--source-dir <dir>] [--manifest <file>] [--cc <cc>] [--out <path>] [--dry-run]\n"
        "  fly --list-modules [--json]\n"
        "  fly --build-info [--json]\n"
        "  fly --version\n"
        "  fly --help\n\n"
        "Options:\n"
        "  -p, --print                Run prompt and print final response\n"
        "  --mode <print|json|rpc|gui> Output/control mode (default: gui when built with GUI, else print)\n"
        "  --gui                      Launch graphical workspace (single binary)\n"
        "  --gui-self-test            Run HarfBuzz/FreeType/Indic/Clay self-test\n"
        "  --provider <name>          Provider (anthropic, openai-completions, openai-responses)\n"
        "  --model <id>               Model ID\n"
        "  --base-url <url>           Override provider base URL\n"
        "  --api-key <key>            Non-persistent API key override\n"
        "  --thinking <level>         off|minimal|low|medium|high|xhigh|max\n"
        "  --tools <list>             Comma-separated tool allowlist\n"
        "  --no-tools                 Disable built-in tools\n"
        "  --db <path>                SQLite DB path (default: ~/.fly/fly.db)\n"
        "  --no-session               In-memory SQLite session (not persisted)\n"
        "  -c, --continue             Continue latest session for cwd\n"
        "  --session <id>             Open/create session by ID\n"
        "  --fork <id>                Set parent session ID on new session\n"
        "  -n, --name <name>          Set session display name\n",
        fp
    );
}

static void cmd_list_modules(const fly_registry_t *reg, bool as_json) {
    if (as_json) {
        printf("{\"abi_version\":%u,\"manifest_sha256\":", FLY_ABI_VERSION);
        print_json_escaped(FLY_BUILD_MANIFEST_SHA256);
        fputs(",\"modules\":[", stdout);
        for (size_t i = 0; i < reg->count; ++i) {
            const fly_module_t *mod = reg->entries[i].mod;
            char kinds[64];
            fly_registry_format_kinds(mod->kind_flags, kinds, sizeof(kinds));
            if (i > 0) putchar(',');
            fputs("{\"name\":", stdout);
            print_json_escaped(mod->name);
            fputs(",\"version\":", stdout);
            print_json_escaped(mod->version != nullptr ? mod->version : "0.0.0");
            fputs(",\"kind\":", stdout);
            print_json_escaped(kinds);
            printf(",\"priority\":%d,\"description\":", mod->priority);
            print_json_escaped(mod->description != nullptr ? mod->description : "");
            putchar('}');
        }
        fputs("]}\n", stdout);
        return;
    }

    printf("Compiled modules (%zu, ABI v%u, manifest %s):\n", reg->count, FLY_ABI_VERSION, FLY_BUILD_MANIFEST_SHA256);
    for (size_t i = 0; i < reg->count; ++i) {
        const fly_module_t *mod = reg->entries[i].mod;
        char kinds[64];
        fly_registry_format_kinds(mod->kind_flags, kinds, sizeof(kinds));
        printf(
            "  %-18s %-8s %-10s (prio %d)  %s\n",
            mod->name,
            mod->version != nullptr ? mod->version : "0.0.0",
            kinds,
            mod->priority,
            mod->description != nullptr ? mod->description : ""
        );
    }
}

static void cmd_build_info(bool as_json) {
    if (as_json) {
        fputs("{\"version\":", stdout);
        print_json_escaped(FLY_VERSION);
        printf(",\"abi_version\":%u,\"compiler\":", FLY_ABI_VERSION);
        print_json_escaped(FLY_BUILD_COMPILER);
        fputs(",\"flags\":", stdout);
        print_json_escaped(FLY_BUILD_FLAGS);
        fputs(",\"target\":", stdout);
        print_json_escaped(FLY_BUILD_TARGET);
        fputs(",\"source_root\":", stdout);
        print_json_escaped(FLY_BUILD_SOURCE_ROOT);
        fputs(",\"manifest_path\":", stdout);
        print_json_escaped(FLY_BUILD_MANIFEST_PATH);
        fputs(",\"manifest_sha256\":", stdout);
        print_json_escaped(FLY_BUILD_MANIFEST_SHA256);
        printf(",\"module_count\":%u,\"module_sources\":[", FLY_BUILD_MODULE_COUNT);
        for (size_t i = 0; i < FLY_BUILD_MODULE_COUNT; ++i) {
            if (i > 0) putchar(',');
            print_json_escaped(FLY_BUILD_MODULE_SOURCES[i]);
        }
        fputs("]}\n", stdout);
        return;
    }

    printf(
        "fly %s (ABI v%u)\n"
        "  compiler:        %s\n"
        "  flags:           %s\n"
        "  target:          %s\n"
        "  source_root:     %s\n"
        "  manifest_path:   %s\n"
        "  manifest_sha256: %s\n"
        "  module_count:    %u\n",
        FLY_VERSION, FLY_ABI_VERSION, FLY_BUILD_COMPILER, FLY_BUILD_FLAGS,
        FLY_BUILD_TARGET, FLY_BUILD_SOURCE_ROOT, FLY_BUILD_MANIFEST_PATH,
        FLY_BUILD_MANIFEST_SHA256, FLY_BUILD_MODULE_COUNT
    );
}

static const char *resolve_db_path(const char *override_path, char buf[1024]) {
    if (override_path != nullptr && override_path[0] != '\0') return override_path;
    const char *home = getenv("HOME");
    if (home != nullptr && home[0] != '\0') {
        snprintf(buf, 1024, "%s/.fly/fly.db", home);
        return buf;
    }
    return ".fly.db";
}

static char *read_stdin_piped(void) {
    if (isatty(STDIN_FILENO)) return nullptr;
    fly_buf_t b;
    fly_buf_init(&b);
    char tmp[4096];
    size_t n;
    while ((n = fread(tmp, 1, sizeof(tmp), stdin)) > 0) {
        (void)fly_buf_append(&b, tmp, n);
    }
    if (b.len == 0) {
        fly_buf_free(&b);
        return nullptr;
    }
    return fly_buf_detach(&b);
}

int fly_cli_run(const fly_registry_t *reg, int argc, char **argv) {
    if (argc <= 1) {
#ifdef FLY_HAVE_GUI
        fly_runtime_opts_t gopts = { .mode = FLY_MODE_GUI, .ext_state = reg->ext_state, .api = (fly_api_t *)&reg->api };
        fly_runtime_t rt;
        if (fly_runtime_init(&rt, &gopts) != FLY_OK) {
            fprintf(stderr, "fly: failed to initialize runtime\n");
            return 1;
        }
        int rc = fly_mode_gui_run(&rt);
        fly_runtime_destroy(&rt);
        if (rc == FLY_GUI_EXIT_RELOAD) return exec_self_reload(argv[0]);
        return rc;
#else
        print_usage(stdout);
        return 0;
#endif
    }

    if (strcmp(argv[1], "script") == 0) {
        const char *force_cc = nullptr;
        uint32_t timeout_sec = 30u;
        int argi = 2;
        while (argi + 1 < argc) {
            if (strcmp(argv[argi], "--cc") == 0) {
                force_cc = argv[argi + 1];
                argi += 2;
            } else if (strcmp(argv[argi], "--timeout") == 0) {
                long tv = strtol(argv[argi + 1], nullptr, 10);
                timeout_sec = (tv > 0) ? (uint32_t)tv : 0u;
                argi += 2;
            } else {
                break;
            }
        }
        if (argi >= argc) {
            fprintf(stderr, "Usage: fly script [--cc ftlc|cc] [--timeout <sec>] <file.c> [args...]\n");
            return 2;
        }
        const char *script_path = argv[argi];
        if (access(script_path, R_OK) != 0) {
            fprintf(stderr, "fly script: cannot read '%s'\n", script_path);
            return 1;
        }
        /* Detect whether script includes fly/script.h or any vendored scripting lib. */
        bool needs_script_lib = false;
        FILE *sfp = fopen(script_path, "rb");
        if (sfp != nullptr) {
            char scan[16384];
            size_t sn = fread(scan, 1u, sizeof(scan) - 1u, sfp);
            fclose(sfp);
            scan[sn] = '\0';
            static const char *const k_markers[] = {
                "fly/script.h", "fly/csv.h", "yyjson.h", "yxml.h",
                "utf8proc.h", "mpack.h", "monocypher.h", "zstd.h",
                "miniz.h", "yaml.h", "pcre2.h", "tree_sitter/",
                "lexbor/", "stb_image"
            };
            for (size_t m = 0; m < sizeof(k_markers) / sizeof(k_markers[0]); m++) {
                if (strstr(scan, k_markers[m]) != nullptr) {
                    needs_script_lib = true;
                    break;
                }
            }
        }

        /* Resolve SDK root: prefer relocatable fly.app/Contents/Resources/script_sdk, fall back to source root. */
        char sdk_root[1088];
        snprintf(sdk_root, sizeof(sdk_root), "%s", FLY_BUILD_SOURCE_ROOT);
        if (argv[0] != nullptr && argv[0][0] != '\0') {
            char exe_copy[1024];
            if (realpath(argv[0], exe_copy) != nullptr) {
                char *sl = strrchr(exe_copy, '/');
                if (sl != nullptr) {
                    *sl = '\0';
                    char bundle_sdk[1200];
                    snprintf(bundle_sdk, sizeof(bundle_sdk), "%s/../Resources/script_sdk", exe_copy);
                    char bundle_hdr[1280];
                    snprintf(bundle_hdr, sizeof(bundle_hdr), "%s/include/fly/script.h", bundle_sdk);
                    if (access(bundle_hdr, R_OK) == 0) {
                        snprintf(sdk_root, sizeof(sdk_root), "%s", bundle_sdk);
                    }
                }
            }
        }

        static const char *const k_inc_rels[] = {
            "include",
            "vendor/yyjson",
            "vendor/yxml",
            "vendor/utf8proc",
            "vendor/mpack",
            "vendor/monocypher",
            "vendor/zstd",
            "vendor/miniz",
            "vendor/stb",
            "vendor/libyaml/include",
            "vendor/pcre2/src",
            "vendor/tree-sitter/include",
            "vendor/lexbor/source"
        };
        enum { k_inc_n = sizeof(k_inc_rels) / sizeof(k_inc_rels[0]) };
        char inc_flags[k_inc_n][1280];
        for (int i = 0; i < k_inc_n; i++) {
            snprintf(inc_flags[i], sizeof(inc_flags[i]), "-I%s/%s", sdk_root, k_inc_rels[i]);
        }

        char script_lib[1280];
        snprintf(script_lib, sizeof(script_lib), "%s/build/libfly_script.a", sdk_root);
        bool have_script_lib = (access(script_lib, R_OK) == 0);

        int extra = argc - (argi + 1);
        bool use_cc = (force_cc != nullptr && strcmp(force_cc, "cc") == 0) ||
                      (force_cc == nullptr && needs_script_lib && have_script_lib);

        if (!use_cc) {
            /* Prefer ftlc run -O0 for fast pure-C scripting; fall back to cc -O0. */
            const char *home = getenv("HOME");
            char ftlc_home[1088] = { 0 };
            if (home != nullptr && home[0] != '\0') {
                snprintf(ftlc_home, sizeof(ftlc_home), "%s/.ftlc/bin/ftlc", home);
            }
            const char *ftlc_bin = (ftlc_home[0] && access(ftlc_home, X_OK) == 0) ? ftlc_home : "ftlc";
            char **fargv = calloc((size_t)extra + (size_t)k_inc_n + 6u, sizeof(char *));
            if (fargv == nullptr) return 1;
            size_t fi = 0;
            fargv[fi++] = (char *)ftlc_bin;
            fargv[fi++] = (char *)"run";
            fargv[fi++] = (char *)"-O0";
            for (int i = 0; i < k_inc_n; i++) fargv[fi++] = inc_flags[i];
            fargv[fi++] = (char *)script_path;
            for (int i = 0; i < extra; i++) fargv[fi++] = argv[argi + 1 + i];
            fargv[fi] = nullptr;
            pid_t pid = fork();
            if (pid == 0) {
                (void)setpgid(0, 0);
                execvp(ftlc_bin, fargv);
                _exit(127);
            }
            free(fargv);
            int status = 1;
            if (pid > 0) {
                uint64_t deadline = timeout_sec > 0 ? (fly_now_ms() + (uint64_t)timeout_sec * 1000u) : 0u;
                for (;;) {
                    pid_t wr = waitpid(pid, &status, deadline ? WNOHANG : 0);
                    if (wr == pid || wr < 0) break;
                    if (deadline && fly_now_ms() >= deadline) {
                        (void)kill(-pid, SIGTERM);
                        usleep(100000);
                        if (waitpid(pid, &status, WNOHANG) == 0) {
                            (void)kill(-pid, SIGKILL);
                            (void)waitpid(pid, &status, 0);
                        }
                        fprintf(stderr, "fly script: timed out after %us\n", timeout_sec);
                        return 124;
                    }
                    usleep(10000);
                }
            }
            if (!(WIFEXITED(status) && WEXITSTATUS(status) == 127)) {
                return WIFEXITED(status) ? WEXITSTATUS(status) : 1;
            }
            /* ftlc not installed: fall through to cc */
        }

        /* Compile with cc -std=c23 -O0 (linking libfly_script.a when present) into /tmp/fly_script_<pid> */
        char out_bin[128];
        snprintf(out_bin, sizeof(out_bin), "/tmp/fly_script_%ld", (long)getpid());
        char **cargv = calloc((size_t)k_inc_n + 16u, sizeof(char *));
        if (cargv == nullptr) return 1;
        size_t ci = 0;
        cargv[ci++] = (char *)"cc";
        cargv[ci++] = (char *)"-std=c23";
        cargv[ci++] = (char *)"-O0";
        cargv[ci++] = (char *)"-w";
        for (int i = 0; i < k_inc_n; i++) cargv[ci++] = inc_flags[i];
        cargv[ci++] = (char *)script_path;
        if (have_script_lib) {
            cargv[ci++] = script_lib;
            cargv[ci++] = (char *)"-lm";
            cargv[ci++] = (char *)"-pthread";
        }
        cargv[ci++] = (char *)"-o";
        cargv[ci++] = out_bin;
        cargv[ci] = nullptr;
        pid_t cpid = fork();
        if (cpid == 0) {
            execvp("cc", cargv);
            _exit(127);
        }
        free(cargv);
        int cstatus = 1;
        if (cpid > 0) (void)waitpid(cpid, &cstatus, 0);
        if (!WIFEXITED(cstatus) || WEXITSTATUS(cstatus) != 0) {
            (void)remove(out_bin);
            fprintf(stderr, "fly script: failed to compile '%s'\n", script_path);
            return 1;
        }
        char **rargv = calloc((size_t)extra + 2u, sizeof(char *));
        if (!rargv) { (void)remove(out_bin); return 1; }
        rargv[0] = out_bin;
        for (int i = 0; i < extra; i++) rargv[1 + i] = argv[argi + 1 + i];
        rargv[1 + extra] = nullptr;
        pid_t rpid = fork();
        if (rpid == 0) { (void)setpgid(0, 0); execv(out_bin, rargv); _exit(127); }
        free(rargv);
        int rstatus = 1;
        bool timed_out = false;
        if (rpid > 0) {
            uint64_t deadline = timeout_sec > 0 ? (fly_now_ms() + (uint64_t)timeout_sec * 1000u) : 0u;
            for (;;) {
                pid_t wr = waitpid(rpid, &rstatus, deadline ? WNOHANG : 0);
                if (wr == rpid || wr < 0) break;
                if (deadline && fly_now_ms() >= deadline) {
                    (void)kill(-rpid, SIGTERM);
                    usleep(100000);
                    if (waitpid(rpid, &rstatus, WNOHANG) == 0) {
                        (void)kill(-rpid, SIGKILL);
                        (void)waitpid(rpid, &rstatus, 0);
                    }
                    timed_out = true;
                    break;
                }
                usleep(10000);
            }
        }
        (void)remove(out_bin);
        if (timed_out) {
            fprintf(stderr, "fly script: timed out after %us\n", timeout_sec);
            return 124;
        }
        return WIFEXITED(rstatus) ? WEXITSTATUS(rstatus) : 1;
    }

    if (strcmp(argv[1], "rebuild") == 0) {
        fly_rebuild_opts_t opts = { .exe_path = argv[0] };
        for (int i = 2; i < argc; ++i) {
            if (strcmp(argv[i], "--source-dir") == 0 && i + 1 < argc) opts.source_dir = argv[++i];
            else if (strcmp(argv[i], "--manifest") == 0 && i + 1 < argc) opts.manifest_path = argv[++i];
            else if (strcmp(argv[i], "--cc") == 0 && i + 1 < argc) opts.compiler = argv[++i];
            else if (strcmp(argv[i], "--out") == 0 && i + 1 < argc) opts.out_path = argv[++i];
            else if (strcmp(argv[i], "--dry-run") == 0) opts.dry_run = true;
            else if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) { print_usage(stdout); return 0; }
            else { fprintf(stderr, "fly rebuild: unknown argument '%s'\n", argv[i]); return 2; }
        }
        return fly_rebuild_run(&opts) == FLY_OK ? 0 : 1;
    }

    if (strcmp(argv[1], "--docs") == 0) {
        fly_buf_t b;
        fly_buf_init(&b);
        if (argc == 2) {
            fly_docs_format_list(&b);
            if (b.data) fputs(b.data, stdout);
            fly_buf_free(&b);
            return 0;
        }
        if (strcmp(argv[2], "search") == 0) {
            if (argc < 4) {
                fprintf(stderr, "Usage: fly --docs search <query>\n");
                fly_buf_free(&b);
                return 2;
            }
            fly_buf_t q;
            fly_buf_init(&q);
            for (int i = 3; i < argc; i++) {
                if (i > 3) (void)fly_buf_append_ch(&q, ' ');
                (void)fly_buf_append_cstr(&q, argv[i]);
            }
            fly_docs_format_search(q.data ? q.data : "", 5, &b);
            if (b.data) fputs(b.data, stdout);
            fly_buf_free(&q);
            fly_buf_free(&b);
            return 0;
        }
        const fly_doc_entry_t *doc = fly_docs_find(argv[2]);
        if (!doc) {
            fprintf(stderr, "fly --docs: unknown doc '%s'\n", argv[2]);
            fly_buf_free(&b);
            return 1;
        }
        fwrite(doc->text, 1, doc->len, stdout);
        if (doc->len == 0 || doc->text[doc->len - 1] != '\n') putchar('\n');
        fly_buf_free(&b);
        return 0;
    }

    if (strcmp(argv[1], "search") == 0) {
        const char *query = nullptr;
        const char *db_override = nullptr;
        for (int i = 2; i < argc; ++i) {
            if (strcmp(argv[i], "--db") == 0 && i + 1 < argc) db_override = argv[++i];
            else if (query == nullptr) query = argv[i];
            else { fprintf(stderr, "fly search: unexpected argument '%s'\n", argv[i]); return 2; }
        }
        if (query == nullptr) { fprintf(stderr, "Usage: fly search <query> [--db <path>]\n"); return 2; }
        char db_buf[1024];
        fly_store_t *store = nullptr;
        if (fly_store_open(resolve_db_path(db_override, db_buf), &store) != FLY_OK) {
            fprintf(stderr, "fly search: cannot open database\n");
            return 1;
        }
        fly_fts_hit_t *hits = nullptr;
        size_t hit_n = 0;
        if (fly_store_search_fts(store, query, 25, &hits, &hit_n) != FLY_OK) {
            fly_store_close(store);
            fprintf(stderr, "fly search: query failed\n");
            return 1;
        }
        for (size_t i = 0; i < hit_n; ++i) {
            printf("%s\t%s\t%s\n", hits[i].session_id, hits[i].entry_id, hits[i].snippet);
        }
        free(hits);
        fly_store_close(store);
        return 0;
    }

    if (strcmp(argv[1], "export") == 0) {
        const char *sid = nullptr;
        const char *db_override = nullptr;
        const char *fmt_str = "jsonl";
        const char *out_path = nullptr;
        for (int i = 2; i < argc; ++i) {
            if (strcmp(argv[i], "--db") == 0 && i + 1 < argc) db_override = argv[++i];
            else if (strcmp(argv[i], "--format") == 0 && i + 1 < argc) fmt_str = argv[++i];
            else if (strcmp(argv[i], "--out") == 0 && i + 1 < argc) out_path = argv[++i];
            else if (sid == nullptr) sid = argv[i];
            else { fprintf(stderr, "fly export: unexpected argument '%s'\n", argv[i]); return 2; }
        }
        if (sid == nullptr) {
            fprintf(stderr, "Usage: fly export <session-id> [--format jsonl|markdown|html|json|docx] [--out <path>] [--db <path>]\n");
            return 2;
        }
        char db_buf[1024];
        fly_store_t *store = nullptr;
        if (fly_store_open(resolve_db_path(db_override, db_buf), &store) != FLY_OK) {
            fprintf(stderr, "fly export: cannot open database\n");
            return 1;
        }
        if (strcmp(fmt_str, "jsonl") != 0) {
#ifdef FLY_HAVE_GUI
            int rc = fly_gui_export_session(store, sid, fmt_str, out_path);
            fly_store_close(store);
            return rc;
#else
            (void)out_path;
            fly_store_close(store);
            fprintf(stderr, "fly export: format '%s' requires GUI build (build/fly-gui)\n", fmt_str);
            return 2;
#endif
        }
        fly_buf_t out;
        fly_buf_init(&out);
        fly_status_t st = fly_store_export_jsonl(store, sid, &out);
        if (st == FLY_OK && out.len > 0) fwrite(out.data, 1, out.len, stdout);
        fly_buf_free(&out);
        fly_store_close(store);
        return st == FLY_OK ? 0 : 1;
    }

    if (strcmp(argv[1], "trace") == 0) {
        const char *sub = (argc > 2 && argv[2][0] != '-') ? argv[2] : "summary";
        int start = (argc > 2 && argv[2][0] != '-') ? 3 : 2;
        const char *db_override = nullptr;
        const char *sid = nullptr;
        const char *out_path = nullptr;
        size_t limit = 100u;
        for (int i = start; i < argc; ++i) {
            if (strcmp(argv[i], "--db") == 0 && i + 1 < argc) db_override = argv[++i];
            else if (strcmp(argv[i], "--session") == 0 && i + 1 < argc) sid = argv[++i];
            else if (strcmp(argv[i], "--out") == 0 && i + 1 < argc) out_path = argv[++i];
            else if (strcmp(argv[i], "--limit") == 0 && i + 1 < argc) {
                long v = strtol(argv[++i], nullptr, 10);
                if (v > 0) limit = (size_t)v;
            } else {
                fprintf(stderr, "fly trace: unexpected argument '%s'\n", argv[i]);
                return 2;
            }
        }
        char db_path[1024];
        fly_store_t *store = nullptr;
        if (fly_store_open(resolve_db_path(db_override, db_path), &store) != FLY_OK) {
            fprintf(stderr, "fly trace: failed to open %s\n", db_path);
            return 1;
        }
        if (strcmp(sub, "export") == 0) {
            fly_buf_t out;
            fly_buf_init(&out);
            fly_status_t st = fly_store_trace_export_jsonl(store, sid, limit, &out);
            if (st == FLY_OK) {
                if (out_path && out_path[0]) {
                    FILE *fp = fopen(out_path, "wb");
                    if (!fp) { fprintf(stderr, "fly trace export: cannot write %s\n", out_path); st = FLY_ERR_IO; }
                    else {
                        if (out.len > 0) fwrite(out.data, 1, out.len, fp);
                        fclose(fp);
                        fprintf(stderr, "Exported traces to %s (%zu bytes)\n", out_path, out.len);
                    }
                } else if (out.len > 0) {
                    fwrite(out.data, 1, out.len, stdout);
                }
            }
            fly_buf_free(&out);
            fly_store_close(store);
            return st == FLY_OK ? 0 : 1;
        }
        fly_trace_turn_record_t *items = nullptr;
        size_t n = 0;
        if (fly_store_trace_list(store, sid, limit, &items, &n) != FLY_OK) {
            fly_store_close(store);
            fprintf(stderr, "fly trace: query failed\n");
            return 1;
        }
        uint64_t sum_ttft = 0, sum_in = 0, sum_cr = 0, sum_out = 0;
        uint32_t errs = 0, drops = 0, ph_changes = 0;
        char last_ph[65] = "";
        for (size_t i = n; i > 0; --i) {
            const fly_trace_turn_record_t *r = &items[i - 1u];
            sum_ttft += r->ttft_us;
            sum_in += r->in_tokens;
            sum_cr += r->cache_read;
            sum_out += r->out_tokens;
            errs += r->error_count;
            drops += r->dropped_spans;
            if (r->prompt_hash[0]) {
                if (last_ph[0] && strcmp(last_ph, r->prompt_hash) != 0) ph_changes++;
                snprintf(last_ph, sizeof(last_ph), "%s", r->prompt_hash);
            }
        }
        uint64_t denom = sum_in + sum_cr;
        double cache_pct = denom > 0 ? (100.0 * (double)sum_cr / (double)denom) : 0.0;
        double avg_ttft_ms = n > 0 ? ((double)sum_ttft / (double)n / 1000.0) : 0.0;
        printf("Traces: %zu turn(s)\nAvg TTFT: %.0f ms\nTokens: in=%llu cache_read=%llu (%.1f%%) out=%llu\nPrompt changes: %u\nErrors/blocked: %u  Dropped spans: %u\n",
               n, avg_ttft_ms, (unsigned long long)sum_in, (unsigned long long)sum_cr, cache_pct,
               (unsigned long long)sum_out, ph_changes, errs, drops);
        free(items);
        fly_store_close(store);
        return 0;
    }

    bool list_modules = false;
    bool build_info = false;
    bool show_version = false;
    bool as_json = false;
    bool run_agent_mode = false;
    fly_runtime_opts_t rt_opts = { .mode = FLY_MODE_PRINT };
    fly_buf_t prompt_buf;
    fly_buf_init(&prompt_buf);

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--list-modules") == 0) list_modules = true;
        else if (strcmp(argv[i], "--build-info") == 0) build_info = true;
        else if (strcmp(argv[i], "--version") == 0 || strcmp(argv[i], "-v") == 0) show_version = true;
        else if (strcmp(argv[i], "--json") == 0) as_json = true;
        else if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) { fly_buf_free(&prompt_buf); print_usage(stdout); return 0; }
        else if (strcmp(argv[i], "-p") == 0 || strcmp(argv[i], "--print") == 0) { rt_opts.mode = FLY_MODE_PRINT; run_agent_mode = true; }
        else if (strcmp(argv[i], "--mode") == 0 && i + 1 < argc) {
            const char *m = argv[++i];
            run_agent_mode = true;
            if (strcmp(m, "print") == 0 || strcmp(m, "text") == 0) rt_opts.mode = FLY_MODE_PRINT;
            else if (strcmp(m, "json") == 0) rt_opts.mode = FLY_MODE_JSON;
            else if (strcmp(m, "rpc") == 0) rt_opts.mode = FLY_MODE_RPC;
            else if (strcmp(m, "gui") == 0) rt_opts.mode = FLY_MODE_GUI;
            else { fly_buf_free(&prompt_buf); fprintf(stderr, "fly: unknown mode '%s'\n", m); return 2; }
        }
        else if (strcmp(argv[i], "--gui") == 0) { rt_opts.mode = FLY_MODE_GUI; run_agent_mode = true; }
        else if (strcmp(argv[i], "--gui-self-test") == 0) {
            fly_buf_free(&prompt_buf);
#ifdef FLY_HAVE_GUI
            return fly_gui_self_test();
#else
            fprintf(stderr, "fly: built without GUI support (run 'make gui')\n");
            return 1;
#endif
        }
        else if (strcmp(argv[i], "--gui-bench") == 0) {
            fly_buf_free(&prompt_buf);
#ifdef FLY_HAVE_GUI
            return fly_gui_bench();
#else
            fprintf(stderr, "fly: built without GUI support (run 'make gui')\n");
            return 1;
#endif
        }
        else if (strcmp(argv[i], "--write-icon-ppm") == 0 && i + 1 < argc) {
            const char *out_ppm = argv[++i];
            fly_buf_free(&prompt_buf);
#ifdef FLY_HAVE_GUI
            return fly_gui_write_icon_ppm(out_ppm);
#else
            (void)out_ppm;
            fprintf(stderr, "fly: built without GUI support (run 'make gui')\n");
            return 1;
#endif
        }
        else if (strcmp(argv[i], "--provider") == 0 && i + 1 < argc) rt_opts.provider = argv[++i];
        else if (strcmp(argv[i], "--model") == 0 && i + 1 < argc) rt_opts.model_id = argv[++i];
        else if (strcmp(argv[i], "--base-url") == 0 && i + 1 < argc) rt_opts.base_url = argv[++i];
        else if (strcmp(argv[i], "--api-key") == 0 && i + 1 < argc) rt_opts.api_key = argv[++i];
        else if (strcmp(argv[i], "--thinking") == 0 && i + 1 < argc) rt_opts.thinking = argv[++i];
        else if (strcmp(argv[i], "--tools") == 0 && i + 1 < argc) rt_opts.tools_csv = argv[++i];
        else if (strcmp(argv[i], "--no-tools") == 0) rt_opts.no_tools = true;
        else if (strcmp(argv[i], "--db") == 0 && i + 1 < argc) rt_opts.db_path = argv[++i];
        else if (strcmp(argv[i], "--no-session") == 0) rt_opts.no_session = true;
        else if (strcmp(argv[i], "-c") == 0 || strcmp(argv[i], "--continue") == 0) rt_opts.continue_last = true;
        else if ((strcmp(argv[i], "--session") == 0 || strcmp(argv[i], "--session-id") == 0) && i + 1 < argc) rt_opts.session_id = argv[++i];
        else if (strcmp(argv[i], "--fork") == 0 && i + 1 < argc) rt_opts.fork_from_id = argv[++i];
        else if ((strcmp(argv[i], "-n") == 0 || strcmp(argv[i], "--name") == 0) && i + 1 < argc) rt_opts.session_name = argv[++i];
        else if (argv[i][0] == '-') {
            fly_buf_free(&prompt_buf);
            fprintf(stderr, "fly: unknown argument '%s'\n", argv[i]);
            print_usage(stderr);
            return 2;
        } else {
            run_agent_mode = true;
            if (prompt_buf.len > 0) (void)fly_buf_append_ch(&prompt_buf, ' ');
            (void)fly_buf_append_cstr(&prompt_buf, argv[i]);
        }
    }

    if (show_version) { fly_buf_free(&prompt_buf); puts("fly " FLY_VERSION); return 0; }
    if (list_modules) { fly_buf_free(&prompt_buf); cmd_list_modules(reg, as_json); return 0; }
    if (build_info) { fly_buf_free(&prompt_buf); cmd_build_info(as_json); return 0; }

    if (!run_agent_mode) {
        fly_buf_free(&prompt_buf);
        print_usage(stderr);
        return 2;
    }

    if (rt_opts.mode != FLY_MODE_RPC) {
        char *piped = read_stdin_piped();
        if (piped != nullptr) {
            if (prompt_buf.len > 0) {
                fly_buf_t combined;
                fly_buf_init(&combined);
                (void)fly_buf_append_cstr(&combined, piped);
                (void)fly_buf_append(&combined, "\n\n", 2);
                (void)fly_buf_append(&combined, prompt_buf.data, prompt_buf.len);
                fly_buf_free(&prompt_buf);
                prompt_buf = combined;
            } else {
                (void)fly_buf_append_cstr(&prompt_buf, piped);
            }
            free(piped);
        }
    }

    fly_runtime_t rt;
    rt_opts.ext_state = reg->ext_state;
    rt_opts.api = (fly_api_t *)&reg->api;
    if (fly_runtime_init(&rt, &rt_opts) != FLY_OK) {
        fly_buf_free(&prompt_buf);
        fprintf(stderr, "fly: failed to initialize runtime\n");
        return 1;
    }

    int rc = 0;
    switch (rt_opts.mode) {
        case FLY_MODE_PRINT:
            rc = fly_mode_print_run(&rt, prompt_buf.data);
            break;
        case FLY_MODE_JSON:
            rc = fly_mode_json_run(&rt, prompt_buf.data);
            break;
        case FLY_MODE_RPC:
            rc = fly_mode_rpc_run(&rt);
            break;
        case FLY_MODE_GUI:
#ifdef FLY_HAVE_GUI
            rc = fly_mode_gui_run(&rt);
#else
            fprintf(stderr, "fly: built without GUI support (run 'make gui')\n");
            rc = 1;
#endif
            break;
    }

    fly_runtime_destroy(&rt);
    fly_buf_free(&prompt_buf);
#ifdef FLY_HAVE_GUI
    if (rc == FLY_GUI_EXIT_RELOAD) return exec_self_reload(argv[0]);
#endif
    return rc;
}
