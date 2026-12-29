#define _DARWIN_C_SOURCE 1
#define _DEFAULT_SOURCE 1
#define _XOPEN_SOURCE 700

#include "fly/allow.h"

#include <ctype.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

enum { MAX_WORDS = 256, MAX_PARTS = 32 };

typedef struct part {
    size_t      first, n; /* words */
    const char *raw;      /* the same text as typed */
    size_t      raw_len;
    char        sep;      /* what follows: '&' = &&, 'o' = ||, '|', ';' or 0 */
} part_t;

typedef struct parsed {
    char       *buf; /* words after quote removal, each NUL-terminated */
    const char *w[MAX_WORDS];
    size_t      nw;
    part_t      p[MAX_PARTS];
    size_t      np;
} parsed_t;

static bool end_part(parsed_t *ps, size_t *first, const char *raw, const char *end, char sep) {
    if (ps->nw == *first) { /* blank lines and a final ';' are fine, "a && " is not */
        return raw == end || strspn(raw, " \t") >= (size_t)(end - raw)
            ? (sep == ';' || sep == 0) && (ps->np == 0 || ps->p[ps->np - 1].sep == ';') : false;
    }
    if (ps->np == MAX_PARTS) return false;
    while (raw < end && (*raw == ' ' || *raw == '\t')) raw++;
    while (end > raw && (end[-1] == ' ' || end[-1] == '\t')) end--;
    ps->p[ps->np++] = (part_t){ .first = *first, .n = ps->nw - *first, .raw = raw, .raw_len = (size_t)(end - raw), .sep = sep };
    *first = ps->nw;
    return true;
}

/* Only output redirects that cannot create a file: >/dev/null, >&1, >&2. Returns the length, or 0. */
static size_t harmless_redirect(const char *s) {
    size_t n = 1;
    if (s[n] == '&' && (s[n + 1] == '1' || s[n + 1] == '2')) {
        n += 2;
    } else {
        n += strspn(s + n, " ");
        if (strncmp(s + n, "/dev/null", 9) != 0) return 0;
        n += 9;
    }
    return s[n] == '\0' || strchr(" \t\n;|&", s[n]) != nullptr ? n : 0;
}

/* False = something this does not understand, so the user must be asked. Caller frees ps->buf either way. */
static bool parse(const char *cmd, parsed_t *ps) {
    memset(ps, 0, sizeof(*ps));
    size_t len = strlen(cmd);
    ps->buf = malloc(len + MAX_WORDS + 1);
    if (ps->buf == nullptr || len == 0) return false;
    char *o = ps->buf, *word = nullptr; /* word = start of the open one */
    const char *raw = cmd;
    size_t first = 0;
    bool quoted = false;
    for (const char *s = cmd;; s++) {
        char c = *s;
        bool sep = c == '\0' || c == '\n' || c == ';' || c == '&' || c == '|';
        if (c == '>' && word != nullptr) {
            bool fd = !quoted && o - word == 1 && (*word == '1' || *word == '2');
            if (!fd) return false;
            o = word; /* the 2 in 2> is not an argument */
            word = nullptr;
        }
        if ((sep || c == ' ' || c == '\t') && word != nullptr) {
            *o++ = '\0';
            if (ps->nw == MAX_WORDS) return false;
            ps->w[ps->nw++] = word;
            word = nullptr;
        }
        if (sep) {
            char kind = c == '\n' ? ';' : c;
            const char *at = s;
            if (c == '&') {
                if (s[1] != '&') return false; /* background job */
                s++;
            } else if (c == '|') {
                if (s[1] == '&') return false;
                if (s[1] == '|') { kind = 'o'; s++; }
            }
            if (!end_part(ps, &first, raw, at, kind)) return false;
            if (c == '\0') return ps->np > 0;
            raw = s + 1;
            continue;
        }
        if (c == ' ' || c == '\t') continue;
        if (c == '>') {
            size_t n = harmless_redirect(s);
            if (n == 0) return false;
            s += n - 1;
            continue;
        }
        if ((unsigned char)c < 0x20 || c == 0x7f || strchr("<(){}$`", c) != nullptr || (c == '#' && word == nullptr)) return false;
        /* A wildcard at the start of a word, or in an option, could turn a file name into an option. */
        if (strchr("*?[", c) != nullptr && (word == nullptr || o == word || *word == '-')) return false;
        if (word == nullptr) { word = o; quoted = false; }
        if (c == '\'') {
            const char *end = strchr(s + 1, '\'');
            if (end == nullptr) return false;
            memcpy(o, s + 1, (size_t)(end - s - 1));
            o += end - s - 1;
            s = end;
            quoted = true;
        } else if (c == '"') {
            for (s++; *s != '"'; s++) {
                if (*s == '\0' || *s == '$' || *s == '`') return false;
                if (*s == '\\') {
                    if (s[1] == '\0' || s[1] == '\n') return false;
                    if (strchr("$`\"\\", s[1]) != nullptr) s++;
                }
                *o++ = *s;
            }
            quoted = true;
        } else if (c == '\\') {
            s++;
            if (*s == '\0' || *s == '\n') return false;
            *o++ = *s;
            quoted = true;
        } else {
            *o++ = c;
        }
    }
}

static bool in_list(const char *word, const char *list) { /* list = " a b c " */
    size_t n = strlen(word);
    for (const char *p = list; n > 0 && (p = strstr(p, word)) != nullptr; p++) {
        if (p > list && p[-1] == ' ' && p[n] == ' ' && strchr(word, ' ') == nullptr) return true;
    }
    return false;
}

static bool starts(const char *s, const char *pre) { return strncmp(s, pre, strlen(pre)) == 0; }

/* The nearest folder at or above `dir` with a .git. False = git would take its settings, which can name programs to
 * run, from a folder that only looks like a repository; a cloned project can contain one. */
static bool repo_top(const char *dir, char out[PATH_MAX]) {
    char at[PATH_MAX], probe[PATH_MAX + 16];
    snprintf(at, sizeof(at), "%s", dir);
    out[0] = '\0';
    for (;;) {
        snprintf(probe, sizeof(probe), "%s/.git", at);
        if (access(probe, F_OK) == 0) {
            snprintf(out, PATH_MAX, "%s", at);
            return true;
        }
        snprintf(probe, sizeof(probe), "%s/HEAD", at);
        bool head = access(probe, F_OK) == 0;
        snprintf(probe, sizeof(probe), "%s/objects", at);
        if (head && access(probe, F_OK) == 0) return false;
        char *sl = strrchr(at, '/');
        if (sl == nullptr || at[1] == '\0') return true;
        sl[sl == at ? 1 : 0] = '\0';
    }
}

static bool git_read_only(const char *const *w, size_t n) {
    if (n < 2) return false;
    if (strcmp(w[1], "branch") == 0) { /* anything else can create or delete one */
        for (size_t i = 2; i < n; i++) if (!in_list(w[i], " -a -r -v -vv --all --list --show-current ")) return false;
        return true;
    }
    if (!in_list(w[1], " status diff log show blame rev-parse ls-files describe shortlog ")) return false;
    for (size_t i = 2; i < n; i++) {
        /* --output writes a file and --ext-diff runs a program; git also accepts shortened names. */
        if ((starts(w[i], "--o") && strcmp(w[i], "--oneline") != 0) || starts(w[i], "--ext")) return false;
    }
    return true;
}

static bool read_only(const char *const *w, size_t n, bool git_ok) {
    static const char any_args[] = " ls pwd cat head tail wc echo printf true false which stat du df basename dirname realpath "
                                   "readlink diff cmp comm cut tr nl id whoami uname grep egrep fgrep ";
    /* Options that write a file or start a program: words starting with `words`, or letters in a group like -no. */
    static const struct { const char *name, *words[5], *letters; } some_args[] = {
        { "rg",   { "--pre", "--hostname-bin" }, "" },
        { "find", { "-exec", "-ok", "-delete", "-fprint", "-fls" }, "" },
        { "sort", { "--o", "--co" }, "o" },
        { "file", { "--c" }, "C" },
    };
    if (in_list(w[0], any_args)) return true;
    if (strcmp(w[0], "git") == 0) return git_ok && git_read_only(w, n);
    if (strcmp(w[0], "uniq") == 0) { /* its second file is written */
        for (size_t i = 1; i < n; i++) if (w[i][0] != '-' || strcmp(w[i], "--") == 0) return false;
        return true;
    }
    if (strcmp(w[0], "sed") == 0) { /* only sed -n 10,20p: its scripts can write files and run commands */
        if (n < 3 || strcmp(w[1], "-n") != 0) return false;
        size_t k = strspn(w[2], "0123456789,$");
        if (k == 0 || strcmp(w[2] + k, "p") != 0) return false;
        for (size_t i = 3; i < n; i++) if (w[i][0] == '-') return false;
        return true;
    }
    for (size_t k = 0; k < sizeof(some_args) / sizeof(some_args[0]); k++) {
        if (strcmp(w[0], some_args[k].name) != 0) continue;
        for (size_t i = 1; i < n; i++) {
            for (size_t b = 0; b < 5 && some_args[k].words[b] != nullptr; b++) if (starts(w[i], some_args[k].words[b])) return false;
            if (w[i][0] == '-' && w[i][1] != '-' && some_args[k].letters[0] != '\0' && strpbrk(w[i], some_args[k].letters) != nullptr) return false;
        }
        return true;
    }
    return false;
}

/* A leading "cd <folder> &&" is followed, so `dir` ends as the folder the rest runs in. False = ask. */
static bool follow_cd(const parsed_t *ps, char dir[PATH_MAX], size_t *start) {
    *start = 0;
    const part_t *p = &ps->p[0];
    if (strcmp(ps->w[p->first], "cd") != 0) return true;
    const char *to = p->n == 2 ? ps->w[p->first + 1] : "-";
    if (to[0] == '\0' || to[0] == '-' || strstr(to, "..") != nullptr || (p->sep != '&' && p->sep != ';' && p->sep != 0)) return false;
    if (to[0] != '/' && getenv("CDPATH") != nullptr) return false;
    char joined[PATH_MAX * 2], real[PATH_MAX];
    snprintf(joined, sizeof(joined), "%s%s%s", to[0] == '/' ? "" : dir, to[0] == '/' ? "" : "/", to);
    struct stat st;
    if (realpath(joined, real) == nullptr || stat(real, &st) != 0 || !S_ISDIR(st.st_mode) || access(real, X_OK) != 0) return false;
    snprintf(dir, PATH_MAX, "%s", real);
    *start = 1;
    return true;
}

bool fly_allow_dir(const char *cwd, char out[1024]) {
    char real[PATH_MAX];
    if (cwd == nullptr || realpath(cwd, real) == nullptr) return false;
    char *wt = strstr(real, "/.fly-worktrees/");
    if (wt != nullptr) {
        const char *rest = strchr(wt + strlen("/.fly-worktrees/"), '/');
        memmove(wt, rest != nullptr ? rest : "", rest != nullptr ? strlen(rest) + 1 : 1);
    }
    return snprintf(out, 1024, "%s", real) < 1024;
}

static bool rule_here(const fly_allow_rule_t *r, const char *dir) {
    return r->dir == nullptr || (dir[0] != '\0' && strcmp(r->dir, dir) == 0);
}

static bool prefix_match(const char *rule, const char *const *w, size_t n) {
    size_t i = 0;
    for (rule += strspn(rule, " "); *rule != '\0'; rule += strspn(rule, " "), i++) {
        size_t len = strcspn(rule, " ");
        if (i == n || strlen(w[i]) != len || memcmp(w[i], rule, len) != 0) return false;
        rule += len;
    }
    return i > 0;
}

static bool git_ok_in(const char *cwd, const char *dir) {
    char top[PATH_MAX], own[PATH_MAX];
    return repo_top(dir, top) && repo_top(cwd, own) && strcmp(top, own) == 0;
}

fly_allow_t fly_allow_check(const char *cmd, const char *cwd, const fly_allow_rule_t *rules, size_t n_rules, char *why, size_t why_cap) {
    char real[PATH_MAX], dir[PATH_MAX], key[1024];
    if (cmd == nullptr || cwd == nullptr || realpath(cwd, real) == nullptr) return FLY_ALLOW_ASK;
    if (!fly_allow_dir(real, key)) key[0] = '\0';
    for (size_t i = 0; i < n_rules; i++) {
        if (strcmp(rules[i].kind, "exact") != 0 || !rule_here(&rules[i], key) || strcmp(rules[i].text, cmd) != 0) continue;
        snprintf(why, why_cap, "this exact command");
        return FLY_ALLOW_RULE;
    }
    parsed_t *ps = malloc(sizeof(*ps));
    if (ps == nullptr) return FLY_ALLOW_ASK;
    fly_allow_t res = FLY_ALLOW_ASK;
    size_t at = 0;
    snprintf(dir, sizeof(dir), "%s", real);
    if (parse(cmd, ps) && follow_cd(ps, dir, &at)) {
        if (!fly_allow_dir(dir, key)) key[0] = '\0';
        bool git_ok = git_ok_in(real, dir);
        res = FLY_ALLOW_READ_ONLY;
        snprintf(why, why_cap, "read-only");
        for (; at < ps->np && res != FLY_ALLOW_ASK; at++) {
            const part_t *p = &ps->p[at];
            if (read_only(&ps->w[p->first], p->n, git_ok)) continue;
            const fly_allow_rule_t *hit = nullptr;
            /* A rule says nothing about input piped in: "python3 -" is only as safe as what it is fed. */
            bool piped = at > 0 && ps->p[at - 1].sep == '|';
            for (size_t i = 0; i < n_rules && hit == nullptr && !piped; i++) {
                if (!rule_here(&rules[i], key)) continue;
                bool exact = strcmp(rules[i].kind, "exact") == 0 && strlen(rules[i].text) == p->raw_len && memcmp(rules[i].text, p->raw, p->raw_len) == 0;
                if (exact || (strcmp(rules[i].kind, "prefix") == 0 && prefix_match(rules[i].text, &ps->w[p->first], p->n))) hit = &rules[i];
            }
            if (hit != nullptr && res != FLY_ALLOW_RULE) snprintf(why, why_cap, "%s", hit->text);
            res = hit != nullptr ? FLY_ALLOW_RULE : FLY_ALLOW_ASK;
            if (hit == nullptr) break;
        }
    }
    free(ps->buf);
    free(ps);
    return res;
}

/* A "starts with" rule for these would allow nearly anything, or something that is hard to undo. */
static bool too_broad(const char *const *w) {
    static const char progs[] =
        " sudo doas su rm rmdir mv cp ln dd tee touch mkdir truncate install chmod chown chgrp kill killall pkill launchctl crontab at "
        "defaults osascript open curl wget ssh scp sftp rsync nc ftp telnet sh bash zsh dash ksh csh tcsh fish perl ruby php lua node nodejs "
        "deno tclsh awk gawk sed find env xargs nohup nice time timeout exec eval command builtin source . test npx bunx uvx pipx docker "
        "podman kubectl helm terraform aws gcloud az gh brew apt apt-get yum dnf pacman port gem tar unzip zip patch if for while until case then do else ! ";
    const char *base = strrchr(w[0], '/');
    base = base != nullptr ? base + 1 : w[0];
    if (in_list(base, progs) || starts(base, "python") || starts(base, "pip")) return true;
    if (strcmp(base, "git") == 0) {
        return in_list(w[1], " push config clone remote submodule filter-branch reset clean checkout switch restore rebase worktree bisect ");
    }
    return in_list(w[1], " install i add ci publish login exec x dlx update upgrade uninstall remove deploy release ");
}

bool fly_allow_offer(const char *cmd, const char *cwd, char *out_prefix, size_t prefix_cap, char out_dir[1024]) {
    static const char plain[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_./:@+-";
    char real[PATH_MAX], dir[PATH_MAX];
    out_prefix[0] = '\0';
    if (cmd == nullptr || cwd == nullptr || realpath(cwd, real) == nullptr) return false;
    parsed_t *ps = malloc(sizeof(*ps));
    if (ps == nullptr) return false;
    snprintf(dir, sizeof(dir), "%s", real);
    size_t at = 0;
    const part_t *need = nullptr;
    bool ok = parse(cmd, ps) && follow_cd(ps, dir, &at);
    bool git_ok = ok && git_ok_in(real, dir);
    for (; ok && at < ps->np; at++) {
        const part_t *p = &ps->p[at];
        if (read_only(&ps->w[p->first], p->n, git_ok)) continue;
        ok = need == nullptr && !(at > 0 && ps->p[at - 1].sep == '|'); /* one rule must be enough */
        need = p;
    }
    if (ok && need != nullptr && need->n >= 2) {
        const char *const *w = &ps->w[need->first];
        size_t k = in_list(w[1], " run compose ") ? 3 : 2; /* "npm run" alone would cover every script */
        ok = need->n >= k && !too_broad(w);
        size_t len = 0;
        for (size_t i = 0; ok && i < k; i++) {
            ok = w[i][0] != '\0' && w[i][0] != '-' && w[i][strspn(w[i], plain)] == '\0' && len + strlen(w[i]) + 2 < prefix_cap;
            if (ok) len += (size_t)snprintf(out_prefix + len, prefix_cap - len, "%s%s", i > 0 ? " " : "", w[i]);
        }
        ok = ok && fly_allow_dir(dir, out_dir);
    } else {
        ok = false;
    }
    if (!ok) out_prefix[0] = '\0';
    free(ps->buf);
    free(ps);
    return ok;
}

bool fly_allow_only_command(const char *cmd, char *out, size_t cap) {
    parsed_t ps;
    bool ok = parse(cmd, &ps);
    size_t start = ok && ps.np > 1 && strcmp(ps.w[ps.p[0].first], "cd") == 0 && ps.p[0].sep != '|' && ps.p[0].sep != 'o' ? 1 : 0;
    ok = ok && ps.np == start + 1;
    size_t n = 0;
    out[0] = '\0';
    for (size_t i = 0; ok && i < ps.p[start].n && n < cap; i++) {
        n += (size_t)snprintf(out + n, cap - n, "%s%s", i > 0 ? " " : "", ps.w[ps.p[start].first + i]);
    }
    free(ps.buf);
    return ok && n < cap;
}
