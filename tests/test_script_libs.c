/* Comprehensive smoke test for #include "fly/script.h" across all bundled pure-C libs. */
#include "fly/script.h"

#include <assert.h>

static void test_csv(void) {
    const char *src = "name,note\r\n\"Ada, L.\",\"said \"\"hi\"\"\"\r\nBob,42\n";
    fly_csv_table_t t;
    assert(fly_csv_parse(src, strlen(src), ',', 0, &t));
    assert(t.row_count == 3);
    assert(strcmp(t.rows[1].fields[0], "Ada, L.") == 0);
    assert(strcmp(t.rows[1].fields[1], "said \"hi\"") == 0);
    assert(strcmp(t.rows[2].fields[1], "42") == 0);
    char *out = NULL;
    size_t len = 0, cap = 0;
    assert(fly_csv_append_field(&out, &len, &cap, "a,b", 3, ',', false));
    assert(fly_csv_append_field(&out, &len, &cap, "c\"d", 3, ',', true));
    assert(strcmp(out, "\"a,b\",\"c\"\"d\"") == 0);
    free(out);
    fly_csv_free(&t);
    puts("  csv         RFC-4180 parse + quote ok");
}

static void test_yyjson(void) {
    const char *j = "{\"lang\":\"c23\",\"n\":42}";
    yyjson_doc *doc = yyjson_read(j, strlen(j), 0);
    assert(doc != NULL);
    yyjson_val *root = yyjson_doc_get_root(doc);
    assert(strcmp(yyjson_get_str(yyjson_obj_get(root, "lang")), "c23") == 0);
    assert(yyjson_get_int(yyjson_obj_get(root, "n")) == 42);
    yyjson_doc_free(doc);
    puts("  yyjson      parse + typed lookup ok");
}

static void test_yxml(void) {
    const char *xml = "<root id=\"7\"><item>ok</item></root>";
    char stack[256];
    yxml_t x;
    yxml_init(&x, stack, sizeof(stack));
    int saw_item = 0;
    char text[32] = { 0 };
    size_t tl = 0;
    for (const char *p = xml; *p; p++) {
        yxml_ret_t r = yxml_parse(&x, *p);
        assert(r >= 0);
        if (r == YXML_ELEMSTART && strcmp(x.elem, "item") == 0) saw_item = 1;
        if (saw_item && r == YXML_CONTENT && tl + strlen(x.data) < sizeof(text)) {
            strcat(text, x.data);
            tl = strlen(text);
        }
        if (r == YXML_ELEMEND && saw_item == 1 && tl > 0) saw_item = 2;
    }
    assert(yxml_eof(&x) == YXML_OK);
    assert(strcmp(text, "ok") == 0);
    puts("  yxml        streaming XML parse ok");
}

static void test_utf8proc(void) {
    utf8proc_uint8_t *nfc = utf8proc_NFC((const utf8proc_uint8_t *)"e\xCC\x81"); /* e + combining acute */
    assert(nfc != NULL);
    assert(strcmp((const char *)nfc, "\xC3\xA9") == 0); /* é */
    free(nfc);
    assert(utf8proc_charwidth(0x4E2D) == 2); /* 中 */
    puts("  utf8proc    NFC + charwidth ok");
}

static void test_mpack(void) {
    char *data = NULL;
    size_t size = 0;
    mpack_writer_t w;
    mpack_writer_init_growable(&w, &data, &size);
    mpack_build_map(&w);
    mpack_write_cstr(&w, "k");
    mpack_write_i32(&w, 123);
    mpack_complete_map(&w);
    assert(mpack_writer_destroy(&w) == mpack_ok);
    mpack_tree_t tree;
    mpack_tree_init_data(&tree, data, size);
    mpack_tree_parse(&tree);
    assert(mpack_tree_error(&tree) == mpack_ok);
    assert(mpack_node_i32(mpack_node_map_cstr(mpack_tree_root(&tree), "k")) == 123);
    assert(mpack_tree_destroy(&tree) == mpack_ok);
    free(data);
    puts("  mpack       round-trip map ok");
}

static void test_monocypher(void) {
    uint8_t hash[32];
    crypto_blake2b(hash, sizeof(hash), (const uint8_t *)"fly", 3);
    uint8_t nz = 0;
    for (size_t i = 0; i < sizeof(hash); i++) nz |= hash[i];
    assert(nz != 0);
    puts("  monocypher  BLAKE2b-256 hash ok");
}

static void test_zstd(void) {
    const char *msg = "fly zstd test payload fly zstd test payload fly zstd test payload!";
    size_t src_len = strlen(msg);
    size_t cap = ZSTD_compressBound(src_len);
    void *comp = malloc(cap);
    size_t csz = ZSTD_compress(comp, cap, msg, src_len, 1);
    assert(!ZSTD_isError(csz));
    char *dec = (char *)malloc(src_len + 1);
    size_t dsz = ZSTD_decompress(dec, src_len, comp, csz);
    assert(!ZSTD_isError(dsz) && dsz == src_len);
    dec[dsz] = '\0';
    assert(strcmp(dec, msg) == 0);
    free(comp);
    free(dec);
    puts("  zstd        compress + decompress ok");
}

static void test_yaml(void) {
    const char *y = "name: fly\nitems:\n  - a\n  - b\n";
    yaml_parser_t p;
    assert(yaml_parser_initialize(&p));
    yaml_parser_set_input_string(&p, (const unsigned char *)y, strlen(y));
    yaml_event_t ev;
    int saw_fly = 0;
    while (yaml_parser_parse(&p, &ev)) {
        if (ev.type == YAML_SCALAR_EVENT && strcmp((const char *)ev.data.scalar.value, "fly") == 0) {
            saw_fly = 1;
        }
        bool done = (ev.type == YAML_STREAM_END_EVENT);
        yaml_event_delete(&ev);
        if (done) break;
    }
    yaml_parser_delete(&p);
    assert(saw_fly == 1);
    puts("  libyaml     event stream parse ok");
}

static void test_pcre2(void) {
    int errcode = 0;
    PCRE2_SIZE erroff = 0;
    pcre2_code *re = fly_script_pcre2_compile_safe("([a-z]+)-(\\d+)", PCRE2_UTF, &errcode, &erroff);
    assert(re != NULL);
    pcre2_match_context *mc = fly_script_pcre2_match_ctx_safe();
    pcre2_match_data *md = pcre2_match_data_create_from_pattern(re, NULL);
    const char *subj = "id=fly-42!";
    int rc = pcre2_match(re, (PCRE2_SPTR)subj, strlen(subj), 0, 0, md, mc);
    assert(rc == 3);
    PCRE2_SIZE *ov = pcre2_get_ovector_pointer(md);
    assert(ov[2] == 3 && ov[3] == 6); /* "fly" */
    assert(ov[4] == 7 && ov[5] == 9); /* "42" */
    pcre2_match_data_free(md);
    pcre2_match_context_free(mc);
    pcre2_code_free(re);
    puts("  pcre2       safe regex capture ok");
}

struct mem_png { unsigned char *buf; size_t len; size_t cap; };
static void png_mem_cb(void *ctx, void *data, int size) {
    struct mem_png *m = (struct mem_png *)ctx;
    if (size <= 0) return;
    if (m->len + (size_t)size > m->cap) {
        size_t ncap = m->cap ? m->cap * 2 : 256;
        while (ncap < m->len + (size_t)size) ncap *= 2;
        unsigned char *nb = (unsigned char *)realloc(m->buf, ncap);
        assert(nb != NULL);
        m->buf = nb;
        m->cap = ncap;
    }
    memcpy(m->buf + m->len, data, (size_t)size);
    m->len += (size_t)size;
}

static void test_stb(void) {
    unsigned char src[4 * 4 * 4];
    for (int i = 0; i < (int)sizeof(src); i++) src[i] = (unsigned char)(i * 3);
    unsigned char dst[2 * 2 * 4];
    assert(stbir_resize_uint8(src, 4, 4, 0, dst, 2, 2, 0, 4) == 1);
    struct mem_png mp = { 0 };
    assert(stbi_write_png_to_func(png_mem_cb, &mp, 2, 2, 4, dst, 2 * 4) == 1);
    assert(mp.buf != NULL && mp.len > 8);
    int w = 0, h = 0, ch = 0;
    unsigned char *dec = stbi_load_from_memory(mp.buf, (int)mp.len, &w, &h, &ch, 4);
    assert(dec != NULL && w == 2 && h == 2);
    stbi_image_free(dec);
    free(mp.buf);
    puts("  stb         resize + write PNG + decode ok");
}

static void test_treesitter(void) {
    TSParser *p = ts_parser_new();
    assert(p != NULL);
    const struct { const char *name; const TSLanguage *lang; const char *src; } cases[] = {
        { "c", tree_sitter_c(), "int add(int a, int b) { return a + b; }" },
        { "py", tree_sitter_python(), "def add(a, b):\n    return a + b\n" },
        { "js", tree_sitter_javascript(), "export function add(a, b) { return a + b; }" },
        { "json", tree_sitter_json(), "{\"k\": [1, 2, 3]}" },
        { "toml", tree_sitter_toml(), "[pkg]\nname = \"fly\"\n" },
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        assert(ts_parser_set_language(p, cases[i].lang));
        TSTree *t = ts_parser_parse_string(p, NULL, cases[i].src, (uint32_t)strlen(cases[i].src));
        assert(t != NULL);
        TSNode root = ts_tree_root_node(t);
        assert(!ts_node_has_error(root));
        ts_tree_delete(t);
    }
    ts_parser_delete(p);
    puts("  tree-sitter C/Py/JS/JSON/TOML AST ok");
}

static lxb_status_t on_sel_match(lxb_dom_node_t *node, lxb_css_selector_specificity_t spec, void *ctx) {
    (void)node;
    (void)spec;
    (*(int *)ctx)++;
    return LXB_STATUS_OK;
}

static void test_lexbor(void) {
    const char *html = "<html><body><article><p>one</p><p class=\"hi\">two</p></article></body></html>";
    lxb_html_document_t *doc = lxb_html_document_create();
    assert(doc != NULL);
    assert(lxb_html_document_parse(doc, (const lxb_char_t *)html, strlen(html)) == LXB_STATUS_OK);
    lxb_css_parser_t *parser = lxb_css_parser_create();
    assert(lxb_css_parser_init(parser, NULL) == LXB_STATUS_OK);
    const char *sel = "article p.hi";
    lxb_css_selector_list_t *list = lxb_css_selectors_parse(parser, (const lxb_char_t *)sel, strlen(sel));
    assert(list != NULL && parser->status == LXB_STATUS_OK);
    lxb_selectors_t *selectors = lxb_selectors_create();
    assert(lxb_selectors_init(selectors) == LXB_STATUS_OK);
    int matches = 0;
    assert(lxb_selectors_find(selectors, lxb_dom_interface_node(doc->body), list, on_sel_match, &matches) == LXB_STATUS_OK);
    assert(matches == 1);
    lxb_selectors_destroy(selectors, true);
    lxb_css_selector_list_destroy_memory(list);
    lxb_css_parser_destroy(parser, true);
    lxb_html_document_destroy(doc);
    puts("  lexbor      HTML5 + CSS selector ok");
}

int main(void) {
    puts("[SCRIPT LIBS] testing fly/script.h:");
    test_csv();
    test_yyjson();
    test_yxml();
    test_utf8proc();
    test_mpack();
    test_monocypher();
    test_zstd();
    test_yaml();
    test_pcre2();
    test_stb();
    test_treesitter();
    test_lexbor();
    puts("[SCRIPT LIBS] ALL 12 LIBRARIES PASSED");
    return 0;
}
