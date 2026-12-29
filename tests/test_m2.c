#define _POSIX_C_SOURCE 200809L

#include "fly/agent.h"
#include "fly/ai.h"
#include "fly/auth.h"
#include "fly/http.h"
#include "fly/providers.h"
#include "fly/sse.h"
#include "fly/tls.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static int g_failures = 0;

#define CHECK(cond)                                                                         \
    do {                                                                                    \
        if (!(cond)) {                                                                      \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                 \
            ++g_failures;                                                                   \
            return;                                                                         \
        }                                                                                   \
    } while (0)

/* ------------------------------------------------------------------------- */
/* SSE, URL, retry, auth, and Mbed TLS smoke tests                           */
/* ------------------------------------------------------------------------- */

typedef struct {
    size_t count;
    char   events[4][32];
    char   data[4][256];
    char   ids[4][32];
} sse_log_t;

static int record_sse(const fly_sse_event_t *ev, void *ctx) {
    sse_log_t *log = (sse_log_t *)ctx;
    if (log->count < 4) {
        snprintf(log->events[log->count], 32, "%.*s", (int)ev->event.len, ev->event.ptr);
        snprintf(log->data[log->count], 256, "%.*s", (int)ev->data.len, ev->data.ptr);
        snprintf(log->ids[log->count], 32, "%.*s", (int)ev->id.len, ev->id.ptr);
    }
    ++log->count;
    return 0;
}

static void test_sse_url_retry_auth(void) {
    /* 1-byte incremental SSE feed with CRLF, comments, multi-line data, event & id. */
    const char *stream =
        ": keep-alive\r\n"
        "id: 7\r\n"
        "event: delta\r\n"
        "data: line1\r\n"
        "data: line2\r\n"
        "\r\n"
        "data: [DONE]\n\n";
    sse_log_t log = {};
    fly_sse_parser_t p;
    fly_sse_init(&p, record_sse, &log);
    for (size_t i = 0; stream[i] != '\0'; ++i) {
        CHECK(fly_sse_feed(&p, &stream[i], 1) == FLY_OK);
    }
    CHECK(fly_sse_finish(&p) == FLY_OK);
    fly_sse_destroy(&p);

    CHECK(log.count == 2);
    CHECK(strcmp(log.events[0], "delta") == 0);
    CHECK(strcmp(log.data[0], "line1\nline2") == 0);
    CHECK(strcmp(log.ids[0], "7") == 0);
    CHECK(strcmp(log.data[1], "[DONE]") == 0);

    /* URL parser */
    fly_url_t u;
    CHECK(fly_url_parse("https://api.anthropic.com", &u) == FLY_OK);
    CHECK(u.is_tls && u.port == 443 && strcmp(u.host, "api.anthropic.com") == 0 && strcmp(u.path, "/") == 0);
    CHECK(fly_url_parse("http://127.0.0.1:8080/v1/chat/completions?foo=1", &u) == FLY_OK);
    CHECK(!u.is_tls && u.port == 8080 && strcmp(u.host, "127.0.0.1") == 0 && strcmp(u.path, "/v1/chat/completions?foo=1") == 0);
    CHECK(fly_url_parse("ftp://nope", &u) == FLY_ERR_PARSE);

    /* Retry policy */
    CHECK(fly_http_is_retryable_status(429));
    CHECK(fly_http_is_retryable_status(529));
    CHECK(!fly_http_is_retryable_status(400));
    CHECK(fly_http_retry_delay_ms(0, 1000, 10000, 0) == 1000);
    CHECK(fly_http_retry_delay_ms(2, 1000, 10000, 0) == 4000);
    CHECK(fly_http_retry_delay_ms(5, 1000, 10000, 0) == 10000);
    CHECK(fly_http_retry_delay_ms(0, 1000, 10000, 5000) == 5000);

    /* Auth lookup */
    char *key = nullptr;
    CHECK(fly_auth_resolve_key("anthropic", "cli-key", "/nonexistent", &key) == FLY_OK);
    CHECK(strcmp(key, "cli-key") == 0);
    free(key);

    char auth_path[] = "/tmp/fly_auth_test_XXXXXX";
    int fd = mkstemp(auth_path);
    CHECK(fd >= 0);
    const char *auth_json = "{\"anthropic\":{\"type\":\"api_key\",\"key\":\"sk-ant-file\"},\"custom\":\"sk-custom\"}";
    CHECK(write(fd, auth_json, strlen(auth_json)) == (ssize_t)strlen(auth_json));
    close(fd);

    unsetenv("ANTHROPIC_API_KEY");
    CHECK(fly_auth_resolve_key("anthropic", nullptr, auth_path, &key) == FLY_OK);
    CHECK(strcmp(key, "sk-ant-file") == 0);
    free(key);

    CHECK(fly_auth_resolve_key("custom", nullptr, auth_path, &key) == FLY_OK);
    CHECK(strcmp(key, "sk-custom") == 0);
    free(key);

    setenv("ANTHROPIC_API_KEY", "sk-ant-env", 1);
    CHECK(fly_auth_resolve_key("anthropic", nullptr, auth_path, &key) == FLY_OK);
    CHECK(strcmp(key, "sk-ant-env") == 0);
    free(key);
    unsetenv("ANTHROPIC_API_KEY");
    unlink(auth_path);
}

static void test_mbedtls_system_ca(void) {
    fly_tls_ctx_t *ctx = nullptr;
    CHECK(fly_tls_ctx_create(&ctx) == FLY_OK);
    size_t certs = 0;
    CHECK(fly_tls_load_system_ca(ctx, &certs) == FLY_OK);
    CHECK(certs > 0);
    fly_tls_ctx_destroy(ctx);
}

/* ------------------------------------------------------------------------- */
/* Local loopback HTTP/1.1 + chunked + SSE mock server                       */
/* ------------------------------------------------------------------------- */

typedef struct {
    int         status;
    const char *body;
    bool        chunked;
} mock_resp_t;

typedef struct {
    int                listen_fd;
    uint16_t           port;
    const mock_resp_t *resps;
    size_t             resp_count;
    size_t             served;
    bool               saw_auth;
    char               last_req[8192];
    pthread_mutex_t    mu;
} mock_server_t;

static void send_all(int fd, const char *s, size_t len) {
    size_t off = 0;
    while (off < len) {
        ssize_t n = send(fd, s + off, len - off, 0);
        if (n <= 0) break;
        off += (size_t)n;
    }
}

static void *mock_server_thread(void *arg) {
    mock_server_t *srv = (mock_server_t *)arg;
    for (size_t i = 0; i < srv->resp_count; ++i) {
        int cfd = accept(srv->listen_fd, nullptr, nullptr);
        if (cfd < 0) break;

        char req[8192];
        size_t got = 0;
        while (got < sizeof(req) - 1) {
            ssize_t n = recv(cfd, req + got, sizeof(req) - 1 - got, 0);
            if (n <= 0) break;
            got += (size_t)n;
            req[got] = '\0';
            char *sep = strstr(req, "\r\n\r\n");
            if (sep != nullptr) {
                char *cl = strstr(req, "Content-Length:");
                size_t want = cl != nullptr ? (size_t)strtoul(cl + 15, nullptr, 10) : 0;
                size_t body_got = got - (size_t)((sep + 4) - req);
                if (body_got >= want) break;
            }
        }
        pthread_mutex_lock(&srv->mu);
        snprintf(srv->last_req, sizeof(srv->last_req), "%s", req);
        if (strstr(req, "x-api-key: test-key") != nullptr || strstr(req, "Authorization: Bearer test-key") != nullptr) {
            srv->saw_auth = true;
        }
        ++srv->served;
        pthread_mutex_unlock(&srv->mu);

        mock_resp_t r = srv->resps[i];
        char hdr[256];
        if (r.chunked) {
            snprintf(hdr, sizeof(hdr), "HTTP/1.1 %d OK\r\nContent-Type: text/event-stream\r\nTransfer-Encoding: chunked\r\nConnection: close\r\n\r\n", r.status);
            send_all(cfd, hdr, strlen(hdr));
            size_t blen = strlen(r.body);
            /* Split into two chunks to exercise incremental chunk decoding. */
            size_t mid = blen / 2;
            char chdr[32];
            snprintf(chdr, sizeof(chdr), "%zx\r\n", mid);
            send_all(cfd, chdr, strlen(chdr));
            send_all(cfd, r.body, mid);
            send_all(cfd, "\r\n", 2);
            snprintf(chdr, sizeof(chdr), "%zx\r\n", blen - mid);
            send_all(cfd, chdr, strlen(chdr));
            send_all(cfd, r.body + mid, blen - mid);
            send_all(cfd, "\r\n0\r\n\r\n", 7);
        } else {
            size_t blen = strlen(r.body);
            snprintf(hdr, sizeof(hdr), "HTTP/1.1 %d Err\r\nContent-Type: application/json\r\nContent-Length: %zu\r\nConnection: close\r\n\r\n", r.status, blen);
            send_all(cfd, hdr, strlen(hdr));
            send_all(cfd, r.body, blen);
        }
        close(cfd);
    }
    return nullptr;
}

static bool mock_server_start(mock_server_t *srv, const mock_resp_t *resps, size_t count, pthread_t *th) {
    memset(srv, 0, sizeof(*srv));
    pthread_mutex_init(&srv->mu, nullptr);
    srv->resps = resps;
    srv->resp_count = count;
    srv->listen_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (srv->listen_fd < 0) return false;
    int yes = 1;
    setsockopt(srv->listen_fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));

    struct sockaddr_in addr = {};
    addr.sin_family = AF_INET;
    if (inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr) != 1) return false;
    addr.sin_port = 0;
    if (bind(srv->listen_fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) return false;
    if (listen(srv->listen_fd, 4) != 0) return false;

    socklen_t alen = sizeof(addr);
    if (getsockname(srv->listen_fd, (struct sockaddr *)&addr, &alen) != 0) return false;
    srv->port = ntohs(addr.sin_port);
    return pthread_create(th, nullptr, mock_server_thread, srv) == 0;
}

static void mock_server_stop(mock_server_t *srv, pthread_t th) {
    pthread_join(th, nullptr);
    close(srv->listen_fd);
    pthread_mutex_destroy(&srv->mu);
}

static const char *mock_api_key(const char *provider, void *ctx) {
    (void)provider;
    (void)ctx;
    return "test-key";
}

static fly_status_t echo_tool_exec(const fly_tool_exec_ctx_t *ctx, fly_tool_result_t *out) {
    const fly_json_t *v = fly_json_obj_get(ctx->args, "msg");
    return fly_tool_result_set_text(out, v != nullptr && v->kind == FLY_JSON_STRING ? v->as.string.ptr : "empty", false);
}

static void test_anthropic_provider_retry_and_tool_roundtrip(void) {
    static const char *ANT_TURN1 =
        "event: message_start\n"
        "data: {\"type\":\"message_start\",\"message\":{\"usage\":{\"input_tokens\":12}}}\n\n"
        "event: content_block_start\n"
        "data: {\"type\":\"content_block_start\",\"index\":0,\"content_block\":{\"type\":\"thinking\"}}\n\n"
        "event: content_block_delta\n"
        "data: {\"type\":\"content_block_delta\",\"index\":0,\"delta\":{\"type\":\"thinking_delta\",\"thinking\":\"hmm\"}}\n\n"
        "event: content_block_start\n"
        "data: {\"type\":\"content_block_start\",\"index\":1,\"content_block\":{\"type\":\"tool_use\",\"id\":\"tu_1\",\"name\":\"echo\"}}\n\n"
        "event: content_block_delta\n"
        "data: {\"type\":\"content_block_delta\",\"index\":1,\"delta\":{\"type\":\"input_json_delta\",\"partial_json\":\"{\\\"msg\\\":\"}}\n\n"
        "event: content_block_delta\n"
        "data: {\"type\":\"content_block_delta\",\"index\":1,\"delta\":{\"type\":\"input_json_delta\",\"partial_json\":\"\\\"pong\\\"}\"}}\n\n"
        "event: content_block_stop\n"
        "data: {\"type\":\"content_block_stop\",\"index\":1}\n\n"
        "event: message_delta\n"
        "data: {\"type\":\"message_delta\",\"delta\":{\"stop_reason\":\"tool_use\"},\"usage\":{\"output_tokens\":8}}\n\n"
        "event: message_stop\n"
        "data: {\"type\":\"message_stop\"}\n\n";
    static const char *ANT_TURN2 =
        "event: message_start\n"
        "data: {\"type\":\"message_start\",\"message\":{\"usage\":{\"input_tokens\":20}}}\n\n"
        "event: content_block_start\n"
        "data: {\"type\":\"content_block_start\",\"index\":0,\"content_block\":{\"type\":\"text\"}}\n\n"
        "event: content_block_delta\n"
        "data: {\"type\":\"content_block_delta\",\"index\":0,\"delta\":{\"type\":\"text_delta\",\"text\":\"done!\"}}\n\n"
        "event: message_delta\n"
        "data: {\"type\":\"message_delta\",\"delta\":{\"stop_reason\":\"end_turn\"},\"usage\":{\"output_tokens\":4}}\n\n"
        "event: message_stop\n"
        "data: {\"type\":\"message_stop\"}\n\n";

    mock_resp_t resps[] = {
        { .status = 529, .body = "{\"error\":\"overloaded\"}", .chunked = false },
        { .status = 200, .body = ANT_TURN1, .chunked = true },
        { .status = 200, .body = ANT_TURN2, .chunked = true },
    };
    mock_server_t srv;
    pthread_t th;
    CHECK(mock_server_start(&srv, resps, 3, &th));

    char base_url[128];
    snprintf(base_url, sizeof(base_url), "http://127.0.0.1:%u", srv.port);
    fly_provider_runtime_t rt = { .max_retries = 2, .base_delay_ms = 5, .max_delay_ms = 20 };
    fly_agent_tool_t tools[] = {
        {
            .name = "echo",
            .label = "Echo",
            .description = "Echo msg",
            .parameters_json = "{\"type\":\"object\",\"required\":[\"msg\"],\"properties\":{\"msg\":{\"type\":\"string\"}}}",
            .execute = echo_tool_exec,
        },
    };
    fly_agent_config_t cfg = {
        .model = { .id = "claude-test", .name = "Claude Test", .api = "anthropic-messages", .provider = "anthropic", .base_url = base_url, .max_tokens = 1024 },
        .stream_fn = fly_provider_anthropic_stream,
        .stream_ctx = &rt,
        .hooks = { .get_api_key = mock_api_key },
    };
    fly_agent_t agent;
    CHECK(fly_agent_init(&agent, &cfg) == FLY_OK);
    CHECK(fly_agent_set_tools(&agent, tools, 1) == FLY_OK);
    CHECK(fly_agent_prompt_text(&agent, "ping") == FLY_OK);
    mock_server_stop(&srv, th);

    CHECK(srv.served == 3);
    CHECK(srv.saw_auth);
    /* The prompt and the tool result are marked for caching, besides the tool list. */
    size_t marks = 0;
    for (const char *c = srv.last_req; (c = strstr(c, "\"cache_control\"")) != nullptr; c++) marks++;
    CHECK(marks == 3);
    const char *result = strstr(srv.last_req, "\"tool_result\"");
    CHECK(result != nullptr && strstr(result, "\"cache_control\"") != nullptr);
    const fly_message_t *last = &agent.messages[agent.messages_len - 1];
    CHECK(last->role == FLY_ROLE_ASSISTANT && last->stop_reason == FLY_STOP_STOP);
    CHECK(last->content_len == 1 && strcmp(last->content[0].as.text.text, "done!") == 0);
    CHECK(last->usage.total_tokens == 24);
    fly_agent_destroy(&agent);

    /* prompt_cache = false: no marks at all. */
    CHECK(mock_server_start(&srv, &resps[2], 1, &th));
    snprintf(base_url, sizeof(base_url), "http://127.0.0.1:%u", srv.port);
    rt.no_prompt_cache = true;
    CHECK(fly_agent_init(&agent, &cfg) == FLY_OK);
    CHECK(fly_agent_set_tools(&agent, tools, 1) == FLY_OK);
    CHECK(fly_agent_prompt_text(&agent, "ping") == FLY_OK);
    mock_server_stop(&srv, th);
    CHECK(strstr(srv.last_req, "\"tools\"") != nullptr && strstr(srv.last_req, "\"cache_control\"") == nullptr);
    fly_agent_destroy(&agent);
}

static void test_openai_completions_provider(void) {
    static const char *OAI_STREAM =
        "data: {\"choices\":[{\"delta\":{\"reasoning_content\":\"think\",\"content\":\"hi \"}}]}\n\n"
        "data: {\"choices\":[{\"delta\":{\"content\":\"there\"}}]}\n\n"
        "data: {\"choices\":[{\"delta\":{\"tool_calls\":[{\"index\":0,\"id\":\"call_oai\",\"function\":{\"name\":\"echo\",\"arguments\":\"{\\\"msg\\\":\"}}]}}]}\n\n"
        "data: {\"choices\":[{\"delta\":{\"tool_calls\":[{\"index\":0,\"function\":{\"arguments\":\"\\\"ok\\\"}\"}}]},\"finish_reason\":\"tool_calls\"}]}\n\n"
        "data: {\"usage\":{\"prompt_tokens\":10,\"completion_tokens\":5,\"total_tokens\":15}}\n\n"
        "data: [DONE]\n\n";
    static const char *OAI_FINAL =
        "data: {\"choices\":[{\"delta\":{\"content\":\"completed\"},\"finish_reason\":\"stop\"}]}\n\n"
        "data: [DONE]\n\n";

    mock_resp_t resps[] = {
        { .status = 200, .body = OAI_STREAM, .chunked = true },
        { .status = 200, .body = OAI_FINAL, .chunked = true },
    };
    mock_server_t srv;
    pthread_t th;
    CHECK(mock_server_start(&srv, resps, 2, &th));

    char base_url[128];
    snprintf(base_url, sizeof(base_url), "http://127.0.0.1:%u/v1", srv.port);
    fly_provider_runtime_t rt = { .max_retries = 1, .base_delay_ms = 5, .max_delay_ms = 20 };
    fly_agent_tool_t tools[] = {
        {
            .name = "echo",
            .label = "Echo",
            .description = "Echo",
            .parameters_json = "{\"type\":\"object\",\"required\":[\"msg\"],\"properties\":{\"msg\":{\"type\":\"string\"}}}",
            .execute = echo_tool_exec,
        },
    };
    fly_agent_config_t cfg = {
        .model = { .id = "gpt-test", .name = "GPT Test", .api = "openai-completions", .provider = "openai", .base_url = base_url },
        .stream_fn = fly_provider_openai_completions_stream,
        .stream_ctx = &rt,
        .hooks = { .get_api_key = mock_api_key },
    };
    fly_agent_t agent;
    CHECK(fly_agent_init(&agent, &cfg) == FLY_OK);
    CHECK(fly_agent_set_tools(&agent, tools, 1) == FLY_OK);
    CHECK(fly_agent_prompt_text(&agent, "hello") == FLY_OK);
    mock_server_stop(&srv, th);

    CHECK(srv.served == 2);
    CHECK(srv.saw_auth);
    const fly_message_t *last = &agent.messages[agent.messages_len - 1];
    CHECK(last->role == FLY_ROLE_ASSISTANT && strcmp(last->content[0].as.text.text, "completed") == 0);
    fly_agent_destroy(&agent);
}

static void test_openai_responses_provider(void) {
    static const char *RESP_TURN1 =
        "data: {\"type\":\"response.created\"}\n\n"
        "data: {\"type\":\"response.output_text.delta\",\"delta\":\"checking\"}\n\n"
        "data: {\"type\":\"response.output_item.added\",\"item\":{\"type\":\"function_call\",\"call_id\":\"fc_1\",\"name\":\"echo\"}}\n\n"
        "data: {\"type\":\"response.function_call_arguments.delta\",\"delta\":\"{\\\"msg\\\":\\\"yo\\\"}\"}\n\n"
        "data: {\"type\":\"response.function_call_arguments.done\",\"arguments\":\"{\\\"msg\\\":\\\"yo\\\"}\"}\n\n"
        "data: {\"type\":\"response.completed\",\"response\":{\"usage\":{\"input_tokens\":7,\"output_tokens\":3,\"total_tokens\":10}}}\n\n";
    static const char *RESP_TURN2 =
        "data: {\"type\":\"response.created\"}\n\n"
        "data: {\"type\":\"response.output_text.delta\",\"delta\":\"all good\"}\n\n"
        "data: {\"type\":\"response.completed\",\"response\":{\"usage\":{\"input_tokens\":9,\"input_tokens_details\":{\"cached_tokens\":4,\"cache_write_tokens\":3},\"output_tokens\":2,\"total_tokens\":11}}}\n\n";

    mock_resp_t resps[] = {
        { .status = 200, .body = RESP_TURN1, .chunked = true },
        { .status = 200, .body = RESP_TURN2, .chunked = true },
    };
    mock_server_t srv;
    pthread_t th;
    CHECK(mock_server_start(&srv, resps, 2, &th));

    char base_url[128];
    snprintf(base_url, sizeof(base_url), "http://127.0.0.1:%u/v1", srv.port);
    fly_provider_runtime_t rt = { .max_retries = 1, .base_delay_ms = 5, .max_delay_ms = 20 };
    fly_agent_tool_t tools[] = {
        {
            .name = "echo",
            .label = "Echo",
            .description = "Echo",
            .parameters_json = "{\"type\":\"object\",\"required\":[\"msg\"],\"properties\":{\"msg\":{\"type\":\"string\"}}}",
            .execute = echo_tool_exec,
        },
    };
    fly_agent_config_t cfg = {
        .model = { .id = "gpt-resp-test", .name = "GPT Resp", .api = "openai-responses", .provider = "openai", .base_url = base_url },
        .stream_fn = fly_provider_openai_responses_stream,
        .stream_ctx = &rt,
        .hooks = { .get_api_key = mock_api_key },
    };
    fly_agent_t agent;
    CHECK(fly_agent_init(&agent, &cfg) == FLY_OK);
    CHECK(fly_agent_set_tools(&agent, tools, 1) == FLY_OK);
    CHECK(fly_agent_prompt_text(&agent, "go") == FLY_OK);
    mock_server_stop(&srv, th);

    CHECK(srv.served == 2);
    CHECK(srv.saw_auth);
    const fly_message_t *last = &agent.messages[agent.messages_len - 1];
    CHECK(last->role == FLY_ROLE_ASSISTANT && strcmp(last->content[0].as.text.text, "all good") == 0);
    CHECK(last->usage.total_tokens == 11);
    CHECK(last->usage.input == 2 && last->usage.cache_read == 4 && last->usage.cache_write == 3);
    fly_agent_destroy(&agent);
}

int main(void) {
    test_sse_url_retry_auth();
    test_mbedtls_system_ca();
    test_anthropic_provider_retry_and_tool_roundtrip();
    test_openai_completions_provider();
    test_openai_responses_provider();

    if (g_failures > 0) {
        fprintf(stderr, "[M2] FAILED (%d failures)\n", g_failures);
        return 1;
    }
    puts("[M2] ALL TESTS PASSED");
    return 0;
}
