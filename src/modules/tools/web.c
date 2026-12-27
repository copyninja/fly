#define _POSIX_C_SOURCE 200809L

#include "fly/http.h"
#include "fly/json.h"
#include "fly/module.h"
#include "fly/store.h"
#include "fly/toml.h"
#include "fly/tools.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#ifdef FLY_HAVE_SCRIPT_LIBS
#ifndef LEXBOR_STATIC
#define LEXBOR_STATIC
#endif
#include "lexbor/html/parser.h"
#include "lexbor/dom/interfaces/element.h"
#include "lexbor/dom/interfaces/node.h"
#include "lexbor/dom/interfaces/character_data.h"
#endif

/*
 * Generic pure-C23 web_search & web_fetch tools supporting both self-hosted/free
 * endpoints and paid/cloud APIs via ~/.fly/config.toml, env vars, or SQLite auth.
 *
 * Example ~/.fly/config.toml:
 *
 *   [web.search]
 *   provider = "brave"          # brave | tavily | exa | searxng | duckduckgo | custom
 *   url      = ""               # required for searxng/custom
 *   method   = "GET"            # GET | POST (for custom)
 *   auth_header = "Authorization"
 *   auth_prefix = "Bearer "
 *   api_key_env = "MY_SEARCH_KEY"
 *   body_template = "{\"q\":\"{{query}}\",\"limit\":{{max_results}}}"
 *
 *   [web.fetch]
 *   provider = "direct"         # direct | jina | firecrawl | custom
 *   url      = ""               # required for custom (supports {{url}})
 *   auth_header = "Authorization"
 *   auth_prefix = "Bearer "
 *   api_key_env = "MY_FETCH_KEY"
 */

constexpr size_t FLY_WEB_MAX_RESPONSE_BYTES = 2u * 1024u * 1024u;

typedef struct web_resp_ctx {
    fly_http_response_t resp;
    fly_buf_t           body;
    bool                overflow;
} web_resp_ctx_t;

static int web_on_response(const fly_http_response_t *resp, void *ctx) {
    web_resp_ctx_t *wc = (web_resp_ctx_t *)ctx;
    wc->resp = *resp;
    return 0;
}

static int web_on_chunk(const char *data, size_t len, void *ctx) {
    web_resp_ctx_t *wc = (web_resp_ctx_t *)ctx;
    if (wc->body.len + len > FLY_WEB_MAX_RESPONSE_BYTES) {
        size_t take = (wc->body.len < FLY_WEB_MAX_RESPONSE_BYTES)
            ? (FLY_WEB_MAX_RESPONSE_BYTES - wc->body.len) : 0;
        if (take > 0) (void)fly_buf_append(&wc->body, data, take);
        wc->overflow = true;
        return 1;
    }
    return fly_buf_append(&wc->body, data, len) == FLY_OK ? 0 : 1;
}

static fly_tls_ctx_t *web_get_tls(const fly_tool_env_t *env, const char *url) {
    if (!url || strncmp(url, "https://", 8) != 0) return nullptr;
    if (!env || !env->ensure_tls) return nullptr;
    return env->ensure_tls(env->tls_ctx_owner);
}

static bool eq_ci_s(const char *a, const char *b) {
    if (!a || !b) return false;
    while (*a && *b) {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return false;
        a++; b++;
    }
    return *a == '\0' && *b == '\0';
}

static bool eq_ci_n(const char *a, const char *b, size_t n) {
    for (size_t i = 0; i < n; i++) {
        if (tolower((unsigned char)a[i]) != tolower((unsigned char)b[i])) return false;
    }
    return true;
}

static void url_encode_append(fly_buf_t *out, const char *s, size_t n) {
    static const char HEX[] = "0123456789ABCDEF";
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
            (void)fly_buf_append_ch(out, (char)c);
        } else {
            (void)fly_buf_append_ch(out, '%');
            (void)fly_buf_append_ch(out, HEX[c >> 4]);
            (void)fly_buf_append_ch(out, HEX[c & 0x0fu]);
        }
    }
}

static void json_escape_raw_append(fly_buf_t *out, const char *s, size_t n) {
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        switch (c) {
            case '"':  (void)fly_buf_append_cstr(out, "\\\""); break;
            case '\\': (void)fly_buf_append_cstr(out, "\\\\"); break;
            case '\n': (void)fly_buf_append_cstr(out, "\\n");  break;
            case '\r': (void)fly_buf_append_cstr(out, "\\r");  break;
            case '\t': (void)fly_buf_append_cstr(out, "\\t");  break;
            default:
                if (c < 0x20) {
                    char esc[8];
                    snprintf(esc, sizeof(esc), "\\u%04x", c);
                    (void)fly_buf_append_cstr(out, esc);
                } else {
                    (void)fly_buf_append_ch(out, (char)c);
                }
                break;
        }
    }
}

static void render_template(fly_buf_t *out, const char *tmpl,
                            const char *query, const char *url_val, int max_results,
                            bool url_encode_vals, bool json_escape_vals) {
    char nbuf[32];
    snprintf(nbuf, sizeof(nbuf), "%d", max_results);
    const char *p = tmpl;
    while (*p) {
        if (strncmp(p, "{{query}}", 9) == 0 && query) {
            if (url_encode_vals) url_encode_append(out, query, strlen(query));
            else if (json_escape_vals) json_escape_raw_append(out, query, strlen(query));
            else (void)fly_buf_append_cstr(out, query);
            p += 9;
        } else if (strncmp(p, "{{url}}", 7) == 0 && url_val) {
            if (url_encode_vals) url_encode_append(out, url_val, strlen(url_val));
            else if (json_escape_vals) json_escape_raw_append(out, url_val, strlen(url_val));
            else (void)fly_buf_append_cstr(out, url_val);
            p += 7;
        } else if (strncmp(p, "{{max_results}}", 15) == 0) {
            (void)fly_buf_append_cstr(out, nbuf);
            p += 15;
        } else {
            (void)fly_buf_append_ch(out, *p++);
        }
    }
}

static char *resolve_web_key(const fly_tool_env_t *env, const char *cfg_inline_key,
                             const char *cfg_env_name, const char *default_env,
                             const char *store_name) {
    const char *inline_k = (env && env->config) ? fly_toml_get_str(env->config, cfg_inline_key, nullptr) : nullptr;
    if (inline_k && inline_k[0]) return fly_heap_strdup(inline_k);

    const char *env_name = (env && env->config) ? fly_toml_get_str(env->config, cfg_env_name, nullptr) : nullptr;
    if (env_name && env_name[0]) {
        const char *v = getenv(env_name);
        if (v && v[0]) return fly_heap_strdup(v);
    }
    if (default_env && default_env[0]) {
        const char *v = getenv(default_env);
        if (v && v[0]) return fly_heap_strdup(v);
    }
    if (env && env->store && store_name && store_name[0]) {
        char *secret = nullptr;
        if (fly_store_auth_get(env->store, store_name, &secret) == FLY_OK && secret && secret[0]) {
            return secret;
        }
        free(secret);
    }
    return nullptr;
}

static fly_status_t web_http_exec(const fly_tool_env_t *env, const char *method, const char *url,
                                  const fly_http_header_t *headers, size_t hlen,
                                  const char *body, size_t blen,
                                  fly_cancel_t *cancel, web_resp_ctx_t *wc,
                                  char *err_buf, size_t err_size) {
    memset(wc, 0, sizeof(*wc));
    fly_buf_init(&wc->body);
    fly_http_request_t req = {
        .method = method,
        .url = url,
        .headers = headers,
        .headers_len = hlen,
        .body = body,
        .body_len = blen,
        .connect_timeout_ms = 12000u,
        .read_timeout_ms = 30000u,
    };
    fly_status_t st = fly_http_request_stream(web_get_tls(env, url), &req, cancel,
                                              web_on_response, web_on_chunk, wc,
                                              err_buf, err_size);
    /* Treat controlled size-cap stop as success with truncated body. */
    if (wc->overflow && wc->resp.status >= 200 && wc->resp.status < 300) {
        return FLY_OK;
    }
    return st;
}

/* HTML -> readable text extractor (uses WHATWG lexbor DOM when available, pure-C fallback for ftlc). */
#ifdef FLY_HAVE_SCRIPT_LIBS
static bool lxb_tag_is_skip(const lxb_char_t *name, size_t nlen) {
    return (nlen == 6 && strncasecmp((const char *)name, "script", 6) == 0) ||
           (nlen == 5 && strncasecmp((const char *)name, "style", 5) == 0) ||
           (nlen == 8 && strncasecmp((const char *)name, "noscript", 8) == 0) ||
           (nlen == 3 && strncasecmp((const char *)name, "svg", 3) == 0);
}

static bool lxb_tag_is_block(const lxb_char_t *name, size_t nlen) {
    static const char *const k_blocks[] = {
        "p", "div", "section", "article", "header", "footer", "main", "aside",
        "h1", "h2", "h3", "h4", "h5", "h6", "li", "tr", "br", "hr", "pre", "blockquote"
    };
    for (size_t i = 0; i < sizeof(k_blocks) / sizeof(k_blocks[0]); i++) {
        size_t kl = strlen(k_blocks[i]);
        if (nlen == kl && strncasecmp((const char *)name, k_blocks[i], kl) == 0) return true;
    }
    return false;
}

static void lxb_collect_text(lxb_dom_node_t *node, fly_buf_t *out, bool *last_ws) {
    if (!node || out->len >= 131072u) return;
    if (node->type == LXB_DOM_NODE_TYPE_ELEMENT) {
        size_t nlen = 0;
        const lxb_char_t *nm = lxb_dom_element_local_name(lxb_dom_interface_element(node), &nlen);
        if (nm && lxb_tag_is_skip(nm, nlen)) return;
        bool blk = (nm && lxb_tag_is_block(nm, nlen));
        if (blk && out->len > 0 && out->data[out->len - 1] != '\n') {
            (void)fly_buf_append_ch(out, '\n');
            *last_ws = true;
        }
        for (lxb_dom_node_t *ch = node->first_child; ch != nullptr; ch = ch->next) {
            lxb_collect_text(ch, out, last_ws);
        }
        if (blk && out->len > 0 && out->data[out->len - 1] != '\n') {
            (void)fly_buf_append_ch(out, '\n');
            *last_ws = true;
        }
    } else if (node->type == LXB_DOM_NODE_TYPE_TEXT) {
        size_t tlen = 0;
        const lxb_char_t *t = lxb_dom_node_text_content(node, &tlen);
        for (size_t i = 0; i < tlen && out->len < 131072u; i++) {
            unsigned char c = (unsigned char)t[i];
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
                if (!*last_ws && out->len > 0) {
                    (void)fly_buf_append_ch(out, ' ');
                    *last_ws = true;
                }
            } else {
                (void)fly_buf_append_ch(out, (char)c);
                *last_ws = false;
            }
        }
    }
}
#endif

static void html_to_text(const char *html, size_t len, fly_buf_t *out) {
#ifdef FLY_HAVE_SCRIPT_LIBS
    lxb_html_document_t *doc = lxb_html_document_create();
    if (doc != nullptr) {
        if (lxb_html_document_parse(doc, (const lxb_char_t *)html, len) == LXB_STATUS_OK && doc->body != nullptr) {
            bool last_ws = true;
            lxb_collect_text(lxb_dom_interface_node(doc->body), out, &last_ws);
            lxb_html_document_destroy(doc);
            if (out->len > 0) return;
        } else {
            lxb_html_document_destroy(doc);
        }
    }
#endif
    bool in_tag = false;
    bool skip_block = false;
    bool last_ws = true;
    int pending_nl = 0;
    size_t i = 0;

    while (i < len) {
        if (!in_tag && html[i] == '<') {
            /* Skip HTML comments */
            if (i + 3 < len && memcmp(html + i, "<!--", 4) == 0) {
                i += 4;
                while (i + 2 < len && memcmp(html + i, "-->", 3) != 0) i++;
                if (i + 2 < len) i += 3;
                continue;
            }
            /* Extract tag name */
            size_t ts = i + 1;
            bool closing = false;
            if (ts < len && html[ts] == '/') { closing = true; ts++; }
            size_t te = ts;
            while (te < len && (isalnum((unsigned char)html[te]) || html[te] == '-')) te++;
            size_t tn = te - ts;
            const char *tname = html + ts;

            if (tn == 6 && eq_ci_n(tname, "script", 6)) skip_block = !closing;
            else if (tn == 5 && eq_ci_n(tname, "style", 5)) skip_block = !closing;
            else if (tn == 8 && eq_ci_n(tname, "noscript", 8)) skip_block = !closing;
            else if (tn == 3 && eq_ci_n(tname, "svg", 3)) skip_block = !closing;
            else if (!skip_block) {
                if ((tn == 2 && eq_ci_n(tname, "br", 2)) ||
                    (tn == 1 && eq_ci_n(tname, "p", 1)) ||
                    (tn == 3 && eq_ci_n(tname, "div", 3)) ||
                    (tn == 2 && eq_ci_n(tname, "li", 2)) ||
                    (tn == 2 && eq_ci_n(tname, "tr", 2)) ||
                    (tn == 2 && tname[0] == 'h' && tname[1] >= '1' && tname[1] <= '6')) {
                    if (out->len > 0 && pending_nl < (tn == 2 && eq_ci_n(tname, "br", 2) ? 1 : 2)) {
                        pending_nl = (tn == 2 && eq_ci_n(tname, "br", 2)) ? 1 : 2;
                    }
                    last_ws = true;
                }
            }
            in_tag = true;
            i = te;
            continue;
        }
        if (in_tag) {
            if (html[i] == '>') in_tag = false;
            i++;
            continue;
        }
        if (skip_block) { i++; continue; }

        char ch = html[i];
        if (ch == '&') {
            if (i + 5 <= len && memcmp(html + i, "&amp;", 5) == 0) { ch = '&'; i += 5; }
            else if (i + 4 <= len && memcmp(html + i, "&lt;", 4) == 0) { ch = '<'; i += 4; }
            else if (i + 4 <= len && memcmp(html + i, "&gt;", 4) == 0) { ch = '>'; i += 4; }
            else if (i + 6 <= len && memcmp(html + i, "&quot;", 6) == 0) { ch = '"'; i += 6; }
            else if (i + 5 <= len && memcmp(html + i, "&#39;", 5) == 0) { ch = '\''; i += 5; }
            else if (i + 6 <= len && memcmp(html + i, "&nbsp;", 6) == 0) { ch = ' '; i += 6; }
            else { i++; }
        } else {
            i++;
        }

        if (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n') {
            last_ws = true;
            continue;
        }
        if (pending_nl > 0) {
            for (int k = 0; k < pending_nl; k++) (void)fly_buf_append_ch(out, '\n');
            pending_nl = 0;
            last_ws = false;
        } else if (last_ws && out->len > 0) {
            (void)fly_buf_append_ch(out, ' ');
        }
        (void)fly_buf_append_ch(out, ch);
        last_ws = false;
    }
}

static const char *json_str_field(const fly_json_t *obj, const char *k1, const char *k2, size_t *out_len) {
    if (!obj || obj->kind != FLY_JSON_OBJECT) return nullptr;
    const fly_json_t *v = fly_json_obj_get(obj, k1);
    if ((!v || v->kind != FLY_JSON_STRING) && k2) v = fly_json_obj_get(obj, k2);
    if (v && v->kind == FLY_JSON_STRING && v->as.string.len > 0) {
        if (out_len) *out_len = v->as.string.len;
        return v->as.string.ptr;
    }
    return nullptr;
}

static void append_search_item(fly_buf_t *out, int idx,
                               const char *title, size_t tlen,
                               const char *url, size_t ulen,
                               const char *snip, size_t slen) {
    char hdr[32];
    snprintf(hdr, sizeof(hdr), "%d. ", idx);
    (void)fly_buf_append_cstr(out, hdr);
    if (title && tlen > 0) {
        (void)fly_buf_append_cstr(out, "**");
        (void)fly_buf_append(out, title, tlen);
        (void)fly_buf_append_cstr(out, "**");
    } else if (url && ulen > 0) {
        (void)fly_buf_append(out, url, ulen);
    }
    (void)fly_buf_append_ch(out, '\n');
    if (url && ulen > 0) {
        (void)fly_buf_append_cstr(out, "   ");
        (void)fly_buf_append(out, url, ulen);
        (void)fly_buf_append_ch(out, '\n');
    }
    if (snip && slen > 0) {
        size_t lim = slen > 320 ? 320 : slen;
        (void)fly_buf_append_cstr(out, "   ");
        for (size_t i = 0; i < lim; i++) {
            char c = (snip[i] == '\n' || snip[i] == '\r') ? ' ' : snip[i];
            (void)fly_buf_append_ch(out, c);
        }
        if (slen > lim) (void)fly_buf_append_cstr(out, "...");
        (void)fly_buf_append_ch(out, '\n');
    }
    (void)fly_buf_append_ch(out, '\n');
}

static int format_search_json(const char *json_text, size_t json_len, int max_results,
                              const char *provider, fly_buf_t *out) {
    fly_arena_t arena;
    fly_arena_init(&arena, json_len * 2 + 4096);
    fly_json_t *root = nullptr;
    if (fly_json_parse(&arena, json_text, json_len, &root, nullptr, 0) != FLY_OK || !root || root->kind != FLY_JSON_OBJECT) {
        fly_arena_destroy(&arena);
        return -1;
    }

    int count = 0;
    /* DuckDuckGo instant answer format */
    if (eq_ci_s(provider, "duckduckgo")) {
        size_t al = 0, ul = 0, hl = 0;
        const char *ab = json_str_field(root, "AbstractText", "Abstract", &al);
        const char *au = json_str_field(root, "AbstractURL", nullptr, &ul);
        const char *hd = json_str_field(root, "Heading", nullptr, &hl);
        if (ab && al > 0) {
            append_search_item(out, ++count, hd, hl, au, ul, ab, al);
        }
        const fly_json_t *rt = fly_json_obj_get(root, "RelatedTopics");
        if (rt && rt->kind == FLY_JSON_ARRAY) {
            for (size_t i = 0; i < rt->as.array.len && count < max_results; i++) {
                const fly_json_t *item = rt->as.array.items[i];
                if (!item || item->kind != FLY_JSON_OBJECT) continue;
                size_t tl = 0, fll = 0;
                const char *tx = json_str_field(item, "Text", nullptr, &tl);
                const char *fu = json_str_field(item, "FirstURL", nullptr, &fll);
                if (tx && fu) {
                    append_search_item(out, ++count, tx, tl > 80 ? 80 : tl, fu, fll, tx, tl);
                }
            }
        }
        fly_arena_destroy(&arena);
        return count;
    }

    /* Generic array lookup: Brave web.results, Tavily/SearXNG/Exa results, Serper organic, items, data */
    const fly_json_t *arr = nullptr;
    const fly_json_t *web_obj = fly_json_obj_get(root, "web");
    if (web_obj && web_obj->kind == FLY_JSON_OBJECT) arr = fly_json_obj_get(web_obj, "results");
    if (!arr) arr = fly_json_obj_get(root, "results");
    if (!arr) arr = fly_json_obj_get(root, "organic");
    if (!arr) arr = fly_json_obj_get(root, "items");
    if (!arr) arr = fly_json_obj_get(root, "data");

    if (arr && arr->kind == FLY_JSON_ARRAY) {
        for (size_t i = 0; i < arr->as.array.len && count < max_results; i++) {
            const fly_json_t *it = arr->as.array.items[i];
            if (!it || it->kind != FLY_JSON_OBJECT) continue;
            size_t tl = 0, ul = 0, sl = 0;
            const char *t = json_str_field(it, "title", "name", &tl);
            const char *u = json_str_field(it, "url", "link", &ul);
            const char *s = json_str_field(it, "description", "content", &sl);
            if (!s) s = json_str_field(it, "snippet", "text", &sl);
            if (u || t) append_search_item(out, ++count, t, tl, u, ul, s, sl);
        }
    }

    fly_arena_destroy(&arena);
    return count;
}

static fly_status_t finalize_truncated_text(fly_tool_result_t *out, const char *data, size_t len) {
    fly_trunc_result_t tr;
    if (fly_truncate_head(data, len, FLY_DEFAULT_MAX_LINES, FLY_DEFAULT_MAX_BYTES, &tr) != FLY_OK) {
        return fly_tool_result_set_text(out, data, false);
    }
    fly_status_t st = fly_tool_result_set_text(out, tr.content, false);
    fly_trunc_result_free(&tr);
    return st;
}

static const char *auto_search_provider(const fly_tool_env_t *env) {
    if (env && env->config) {
        const char *p = fly_toml_get_str(env->config, "web.search.provider", nullptr);
        if (p && p[0]) return p;
    }
    char *k = nullptr;
    if ((k = resolve_web_key(env, "web.search.api_key", "web.search.api_key_env", "BRAVE_API_KEY", "brave"))) { free(k); return "brave"; }
    if ((k = resolve_web_key(env, "web.search.api_key", "web.search.api_key_env", "TAVILY_API_KEY", "tavily"))) { free(k); return "tavily"; }
    if ((k = resolve_web_key(env, "web.search.api_key", "web.search.api_key_env", "EXA_API_KEY", "exa"))) { free(k); return "exa"; }
    if (env && env->config) {
        const char *u = fly_toml_get_str(env->config, "web.search.url", nullptr);
        if (u && u[0]) return "searxng";
    }
    return "duckduckgo";
}

static fly_status_t tool_web_search_exec(const fly_tool_exec_ctx_t *ctx, fly_tool_result_t *out) {
    const fly_tool_env_t *env = (const fly_tool_env_t *)ctx->tool_ctx;
    const fly_json_t *jq = fly_json_obj_get(ctx->args, "query");
    if (!jq || jq->kind != FLY_JSON_STRING || jq->as.string.len == 0) {
        return fly_tool_result_set_text(out, "Missing required argument: query", true);
    }
    char *query = fly_heap_strndup(jq->as.string.ptr, jq->as.string.len);
    if (!query) return FLY_ERR_NO_MEMORY;

    int max_results = 5;
    const fly_json_t *jm = fly_json_obj_get(ctx->args, "max_results");
    if (jm && jm->kind == FLY_JSON_NUMBER) {
        max_results = (int)jm->as.number;
        if (max_results < 1) max_results = 1;
        if (max_results > 20) max_results = 20;
    }

    const fly_json_t *jp = fly_json_obj_get(ctx->args, "provider");
    char prov_buf[64] = { 0 };
    if (jp && jp->kind == FLY_JSON_STRING && jp->as.string.len > 0) {
        size_t n = jp->as.string.len < sizeof(prov_buf) - 1 ? jp->as.string.len : sizeof(prov_buf) - 1;
        memcpy(prov_buf, jp->as.string.ptr, n);
    } else {
        snprintf(prov_buf, sizeof(prov_buf), "%s", auto_search_provider(env));
    }

    fly_buf_t url, body;
    fly_buf_init(&url);
    fly_buf_init(&body);
    const char *method = "GET";
    char *api_key = nullptr;
    char auth_val[512] = { 0 };
    fly_http_header_t hdrs[4];
    size_t hlen = 0;
    hdrs[hlen++] = (fly_http_header_t){ "Accept", "application/json" };
    hdrs[hlen++] = (fly_http_header_t){ "User-Agent", "fly/0.1" };

    if (eq_ci_s(prov_buf, "brave")) {
        api_key = resolve_web_key(env, "web.search.api_key", "web.search.api_key_env", "BRAVE_API_KEY", "brave");
        if (!api_key) { free(query); fly_buf_free(&url); fly_buf_free(&body); return fly_tool_result_set_text(out, "Brave search requires BRAVE_API_KEY or SQLite auth entry 'brave'", true); }
        char cbuf[16]; snprintf(cbuf, sizeof(cbuf), "%d", max_results);
        (void)fly_buf_append_cstr(&url, "https://api.search.brave.com/res/v1/web/search?q=");
        url_encode_append(&url, query, strlen(query));
        (void)fly_buf_append_cstr(&url, "&count=");
        (void)fly_buf_append_cstr(&url, cbuf);
        hdrs[hlen++] = (fly_http_header_t){ "X-Subscription-Token", api_key };
    } else if (eq_ci_s(prov_buf, "tavily")) {
        api_key = resolve_web_key(env, "web.search.api_key", "web.search.api_key_env", "TAVILY_API_KEY", "tavily");
        if (!api_key) { free(query); fly_buf_free(&url); fly_buf_free(&body); return fly_tool_result_set_text(out, "Tavily search requires TAVILY_API_KEY or SQLite auth entry 'tavily'", true); }
        method = "POST";
        (void)fly_buf_append_cstr(&url, "https://api.tavily.com/search");
        (void)fly_buf_append_cstr(&body, "{\"api_key\":\"");
        json_escape_raw_append(&body, api_key, strlen(api_key));
        (void)fly_buf_append_cstr(&body, "\",\"query\":\"");
        json_escape_raw_append(&body, query, strlen(query));
        char tail[48]; snprintf(tail, sizeof(tail), "\",\"max_results\":%d}", max_results);
        (void)fly_buf_append_cstr(&body, tail);
        hdrs[hlen++] = (fly_http_header_t){ "Content-Type", "application/json" };
    } else if (eq_ci_s(prov_buf, "exa")) {
        api_key = resolve_web_key(env, "web.search.api_key", "web.search.api_key_env", "EXA_API_KEY", "exa");
        if (!api_key) { free(query); fly_buf_free(&url); fly_buf_free(&body); return fly_tool_result_set_text(out, "Exa search requires EXA_API_KEY or SQLite auth entry 'exa'", true); }
        method = "POST";
        (void)fly_buf_append_cstr(&url, "https://api.exa.ai/search");
        (void)fly_buf_append_cstr(&body, "{\"query\":\"");
        json_escape_raw_append(&body, query, strlen(query));
        char tail[64]; snprintf(tail, sizeof(tail), "\",\"numResults\":%d,\"contents\":{\"text\":true}}", max_results);
        (void)fly_buf_append_cstr(&body, tail);
        hdrs[hlen++] = (fly_http_header_t){ "Content-Type", "application/json" };
        hdrs[hlen++] = (fly_http_header_t){ "x-api-key", api_key };
    } else if (eq_ci_s(prov_buf, "searxng")) {
        const char *base = (env && env->config) ? fly_toml_get_str(env->config, "web.search.url", nullptr) : nullptr;
        if (!base || !base[0]) { free(query); fly_buf_free(&url); fly_buf_free(&body); return fly_tool_result_set_text(out, "SearXNG requires [web.search].url in ~/.fly/config.toml", true); }
        (void)fly_buf_append_cstr(&url, base);
        size_t bl = strlen(base);
        if (bl > 0 && base[bl - 1] == '/') url.data[--url.len] = '\0';
        (void)fly_buf_append_cstr(&url, "/search?q=");
        url_encode_append(&url, query, strlen(query));
        (void)fly_buf_append_cstr(&url, "&format=json");
    } else if (eq_ci_s(prov_buf, "custom")) {
        const char *tmpl = (env && env->config) ? fly_toml_get_str(env->config, "web.search.url", nullptr) : nullptr;
        if (!tmpl || !tmpl[0]) { free(query); fly_buf_free(&url); fly_buf_free(&body); return fly_tool_result_set_text(out, "Custom search requires [web.search].url in ~/.fly/config.toml", true); }
        const char *cm = (env && env->config) ? fly_toml_get_str(env->config, "web.search.method", "GET") : "GET";
        method = eq_ci_s(cm, "POST") ? "POST" : "GET";
        if (strstr(tmpl, "{{query}}")) {
            render_template(&url, tmpl, query, nullptr, max_results, true, false);
        } else {
            (void)fly_buf_append_cstr(&url, tmpl);
            if (strcmp(method, "GET") == 0) {
                (void)fly_buf_append_cstr(&url, strchr(tmpl, '?') ? "&q=" : "?q=");
                url_encode_append(&url, query, strlen(query));
            }
        }
        if (strcmp(method, "POST") == 0) {
            const char *bt = (env && env->config) ? fly_toml_get_str(env->config, "web.search.body_template", nullptr) : nullptr;
            if (bt && bt[0]) render_template(&body, bt, query, nullptr, max_results, false, true);
            else {
                (void)fly_buf_append_cstr(&body, "{\"query\":\"");
                json_escape_raw_append(&body, query, strlen(query));
                char tail[48]; snprintf(tail, sizeof(tail), "\",\"max_results\":%d}", max_results);
                (void)fly_buf_append_cstr(&body, tail);
            }
            hdrs[hlen++] = (fly_http_header_t){ "Content-Type", "application/json" };
        }
        api_key = resolve_web_key(env, "web.search.api_key", "web.search.api_key_env", nullptr, "web_search");
        if (api_key) {
            const char *ah = (env && env->config) ? fly_toml_get_str(env->config, "web.search.auth_header", "Authorization") : "Authorization";
            const char *ap = (env && env->config) ? fly_toml_get_str(env->config, "web.search.auth_prefix", "Bearer ") : "Bearer ";
            snprintf(auth_val, sizeof(auth_val), "%s%s", ap ? ap : "", api_key);
            hdrs[hlen++] = (fly_http_header_t){ ah ? ah : "Authorization", auth_val };
        }
    } else {
        /* Default zero-key fallback: DuckDuckGo Instant Answer JSON API */
        snprintf(prov_buf, sizeof(prov_buf), "duckduckgo");
        (void)fly_buf_append_cstr(&url, "https://api.duckduckgo.com/?q=");
        url_encode_append(&url, query, strlen(query));
        (void)fly_buf_append_cstr(&url, "&format=json&no_html=1&skip_disambig=1");
    }

    web_resp_ctx_t wc;
    char err[256] = { 0 };
    fly_status_t st = web_http_exec(env, method, url.data, hdrs, hlen,
                                    body.len > 0 ? body.data : nullptr, body.len,
                                    ctx->cancel, &wc, err, sizeof(err));
    free(query);
    free(api_key);
    fly_buf_free(&url);
    fly_buf_free(&body);

    if (st != FLY_OK) {
        fly_buf_free(&wc.body);
        char msg[320];
        snprintf(msg, sizeof(msg), "web_search (%s) failed: %s", prov_buf, err[0] ? err : fly_status_str(st));
        return fly_tool_result_set_text(out, msg, true);
    }
    if (wc.resp.status < 200 || wc.resp.status >= 300) {
        char msg[512];
        snprintf(msg, sizeof(msg), "web_search (%s) HTTP %d", prov_buf, wc.resp.status);
        fly_buf_free(&wc.body);
        return fly_tool_result_set_text(out, msg, true);
    }

    fly_buf_t formatted;
    fly_buf_init(&formatted);
    char hdr_line[128];
    snprintf(hdr_line, sizeof(hdr_line), "[web_search provider=%s]\n\n", prov_buf);
    (void)fly_buf_append_cstr(&formatted, hdr_line);
    int nres = format_search_json(wc.body.data ? wc.body.data : "", wc.body.len, max_results, prov_buf, &formatted);
    fly_status_t r;
    if (nres > 0) {
        r = finalize_truncated_text(out, formatted.data, formatted.len);
    } else if (nres == 0 && eq_ci_s(prov_buf, "duckduckgo")) {
        (void)fly_buf_append_cstr(&formatted, "No instant-answer results. Configure a search backend (brave, tavily, exa, searxng, or custom) in ~/.fly/config.toml under [web.search] for full web search.");
        r = fly_tool_result_set_text(out, formatted.data, false);
    } else {
        /* Unknown custom JSON schema: return raw JSON cleanly truncated. */
        r = finalize_truncated_text(out, wc.body.data ? wc.body.data : "", wc.body.len);
    }
    fly_buf_free(&formatted);
    fly_buf_free(&wc.body);
    return r;
}

static fly_status_t tool_web_fetch_exec(const fly_tool_exec_ctx_t *ctx, fly_tool_result_t *out) {
    const fly_tool_env_t *env = (const fly_tool_env_t *)ctx->tool_ctx;
    const fly_json_t *ju = fly_json_obj_get(ctx->args, "url");
    if (!ju || ju->kind != FLY_JSON_STRING || ju->as.string.len == 0) {
        return fly_tool_result_set_text(out, "Missing required argument: url", true);
    }
    char *target_url = fly_heap_strndup(ju->as.string.ptr, ju->as.string.len);
    if (!target_url) return FLY_ERR_NO_MEMORY;
    if (strncmp(target_url, "http://", 7) != 0 && strncmp(target_url, "https://", 8) != 0) {
        free(target_url);
        return fly_tool_result_set_text(out, "url must start with http:// or https://", true);
    }

    bool raw = false;
    const fly_json_t *jr = fly_json_obj_get(ctx->args, "raw");
    if (jr && jr->kind == FLY_JSON_BOOL) raw = jr->as.boolean;

    size_t max_bytes = FLY_DEFAULT_MAX_BYTES;
    const fly_json_t *jb = fly_json_obj_get(ctx->args, "max_bytes");
    if (jb && jb->kind == FLY_JSON_NUMBER && jb->as.number >= 256) {
        size_t req_b = (size_t)jb->as.number;
        if (req_b < max_bytes * 4) max_bytes = req_b;
    }

    const fly_json_t *jp = fly_json_obj_get(ctx->args, "provider");
    char prov_buf[64] = { 0 };
    if (jp && jp->kind == FLY_JSON_STRING && jp->as.string.len > 0) {
        size_t n = jp->as.string.len < sizeof(prov_buf) - 1 ? jp->as.string.len : sizeof(prov_buf) - 1;
        memcpy(prov_buf, jp->as.string.ptr, n);
    } else if (env && env->config) {
        snprintf(prov_buf, sizeof(prov_buf), "%s", fly_toml_get_str(env->config, "web.fetch.provider", "direct"));
    } else {
        snprintf(prov_buf, sizeof(prov_buf), "direct");
    }

    fly_buf_t req_url, body;
    fly_buf_init(&req_url);
    fly_buf_init(&body);
    const char *method = "GET";
    char *api_key = nullptr;
    char auth_val[512] = { 0 };
    fly_http_header_t hdrs[4];
    size_t hlen = 0;
    hdrs[hlen++] = (fly_http_header_t){ "User-Agent", "fly/0.1" };
    hdrs[hlen++] = (fly_http_header_t){ "Accept", "text/markdown, text/plain, text/html, application/json;q=0.9, */*;q=0.8" };

    if (eq_ci_s(prov_buf, "jina")) {
        (void)fly_buf_append_cstr(&req_url, "https://r.jina.ai/");
        (void)fly_buf_append_cstr(&req_url, target_url);
        api_key = resolve_web_key(env, "web.fetch.api_key", "web.fetch.api_key_env", "JINA_API_KEY", "jina");
        if (api_key) {
            snprintf(auth_val, sizeof(auth_val), "Bearer %s", api_key);
            hdrs[hlen++] = (fly_http_header_t){ "Authorization", auth_val };
        }
    } else if (eq_ci_s(prov_buf, "firecrawl")) {
        api_key = resolve_web_key(env, "web.fetch.api_key", "web.fetch.api_key_env", "FIRECRAWL_API_KEY", "firecrawl");
        if (!api_key) { free(target_url); fly_buf_free(&req_url); fly_buf_free(&body); return fly_tool_result_set_text(out, "Firecrawl requires FIRECRAWL_API_KEY or SQLite auth entry 'firecrawl'", true); }
        method = "POST";
        (void)fly_buf_append_cstr(&req_url, "https://api.firecrawl.dev/v1/scrape");
        (void)fly_buf_append_cstr(&body, "{\"url\":\"");
        json_escape_raw_append(&body, target_url, strlen(target_url));
        (void)fly_buf_append_cstr(&body, "\",\"formats\":[\"markdown\"]}");
        snprintf(auth_val, sizeof(auth_val), "Bearer %s", api_key);
        hdrs[hlen++] = (fly_http_header_t){ "Authorization", auth_val };
        hdrs[hlen++] = (fly_http_header_t){ "Content-Type", "application/json" };
    } else if (eq_ci_s(prov_buf, "custom")) {
        const char *tmpl = (env && env->config) ? fly_toml_get_str(env->config, "web.fetch.url", nullptr) : nullptr;
        if (!tmpl || !tmpl[0]) { free(target_url); fly_buf_free(&req_url); fly_buf_free(&body); return fly_tool_result_set_text(out, "Custom fetch requires [web.fetch].url in ~/.fly/config.toml", true); }
        render_template(&req_url, tmpl, nullptr, target_url, 1, true, false);
        api_key = resolve_web_key(env, "web.fetch.api_key", "web.fetch.api_key_env", nullptr, "web_fetch");
        if (api_key) {
            const char *ah = (env && env->config) ? fly_toml_get_str(env->config, "web.fetch.auth_header", "Authorization") : "Authorization";
            const char *ap = (env && env->config) ? fly_toml_get_str(env->config, "web.fetch.auth_prefix", "Bearer ") : "Bearer ";
            snprintf(auth_val, sizeof(auth_val), "%s%s", ap ? ap : "", api_key);
            hdrs[hlen++] = (fly_http_header_t){ ah ? ah : "Authorization", auth_val };
        }
    } else {
        snprintf(prov_buf, sizeof(prov_buf), "direct");
        (void)fly_buf_append_cstr(&req_url, target_url);
    }

    web_resp_ctx_t wc;
    char err[256] = { 0 };
    fly_status_t st = web_http_exec(env, method, req_url.data, hdrs, hlen,
                                    body.len > 0 ? body.data : nullptr, body.len,
                                    ctx->cancel, &wc, err, sizeof(err));
    free(target_url);
    free(api_key);
    fly_buf_free(&req_url);
    fly_buf_free(&body);

    if (st != FLY_OK) {
        fly_buf_free(&wc.body);
        char msg[320];
        snprintf(msg, sizeof(msg), "web_fetch (%s) failed: %s", prov_buf, err[0] ? err : fly_status_str(st));
        return fly_tool_result_set_text(out, msg, true);
    }
    if (wc.resp.status < 200 || wc.resp.status >= 300) {
        char msg[256];
        snprintf(msg, sizeof(msg), "web_fetch (%s) HTTP %d", prov_buf, wc.resp.status);
        fly_buf_free(&wc.body);
        return fly_tool_result_set_text(out, msg, true);
    }

    const char *src = wc.body.data ? wc.body.data : "";
    size_t slen = wc.body.len;

    /* Extract Firecrawl data.markdown cleanly when applicable. */
    fly_buf_t extracted;
    fly_buf_init(&extracted);
    if (eq_ci_s(prov_buf, "firecrawl")) {
        fly_arena_t arena;
        fly_arena_init(&arena, slen * 2 + 4096);
        fly_json_t *root = nullptr;
        if (fly_json_parse(&arena, src, slen, &root, nullptr, 0) == FLY_OK && root) {
            const fly_json_t *data = fly_json_obj_get(root, "data");
            size_t ml = 0;
            const char *md = json_str_field(data, "markdown", "content", &ml);
            if (md && ml > 0) (void)fly_buf_append(&extracted, md, ml);
        }
        fly_arena_destroy(&arena);
    } else if (!raw && eq_ci_s(prov_buf, "direct") && slen > 0 &&
               (strstr(src, "<html") || strstr(src, "<HTML") || strstr(src, "<!DOCTYPE") ||
                strstr(src, "<!doctype") || strstr(src, "<body") || strstr(src, "<p>"))) {
        html_to_text(src, slen, &extracted);
    }

    fly_trunc_result_t tr;
    const char *use_buf = (extracted.len > 0) ? extracted.data : src;
    size_t use_len = (extracted.len > 0) ? extracted.len : slen;
    fly_status_t r;
    if (fly_truncate_head(use_buf, use_len, FLY_DEFAULT_MAX_LINES, max_bytes, &tr) == FLY_OK) {
        r = fly_tool_result_set_text(out, tr.content, false);
        fly_trunc_result_free(&tr);
    } else {
        r = fly_tool_result_set_text(out, use_buf, false);
    }
    fly_buf_free(&extracted);
    fly_buf_free(&wc.body);
    return r;
}

fly_agent_tool_t fly_tool_web_search_make(fly_tool_env_t *env) {
    return (fly_agent_tool_t){
        .name = "web_search",
        .label = "Web Search",
        .description = "Search the web using a configured backend (brave, tavily, exa, searxng, custom) or free duckduckgo fallback.",
        .parameters_json =
            "{\"type\":\"object\",\"required\":[\"query\"],\"properties\":{"
            "\"query\":{\"type\":\"string\",\"description\":\"Search query\"},"
            "\"max_results\":{\"type\":\"number\",\"description\":\"Max results (1-20, default 5)\"},"
            "\"provider\":{\"type\":\"string\",\"description\":\"Optional override: brave|tavily|exa|searxng|duckduckgo|custom\"}}}",
        .execute = tool_web_search_exec,
        .tool_ctx = env,
    };
}

fly_agent_tool_t fly_tool_web_fetch_make(fly_tool_env_t *env) {
    return (fly_agent_tool_t){
        .name = "web_fetch",
        .label = "Web Fetch",
        .description = "Fetch a URL directly (stripping HTML to readable text) or via cloud/custom reader backend (jina, firecrawl, custom).",
        .parameters_json =
            "{\"type\":\"object\",\"required\":[\"url\"],\"properties\":{"
            "\"url\":{\"type\":\"string\",\"description\":\"http:// or https:// URL to fetch\"},"
            "\"raw\":{\"type\":\"boolean\",\"description\":\"Return raw response body without HTML stripping\"},"
            "\"max_bytes\":{\"type\":\"number\",\"description\":\"Max bytes to return (default 51200)\"},"
            "\"provider\":{\"type\":\"string\",\"description\":\"Optional override: direct|jina|firecrawl|custom\"}}}",
        .execute = tool_web_fetch_exec,
        .tool_ctx = env,
    };
}

FLY_EXPORT_MODULE(tool_web) = {
    .abi_version = FLY_ABI_VERSION,
    .name        = "web",
    .version     = FLY_VERSION,
    .kind_flags  = FLY_MOD_TOOL,
    .priority    = 14,
    .description = "Generic pluggable web_search and web_fetch tools (self-hosted, free, and cloud APIs)",
    .init        = nullptr,
    .shutdown    = nullptr,
};
