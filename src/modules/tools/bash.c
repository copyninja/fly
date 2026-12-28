#include "fly/module.h"
#include "tool_common.h"

#include <poll.h>
#include <signal.h>
#include <sys/wait.h>

static fly_status_t tool_bash_exec(const fly_tool_exec_ctx_t *ctx, fly_tool_result_t *out) {
    fly_tool_env_t *env = (fly_tool_env_t *)ctx->tool_ctx;
    const fly_json_t *cmd_n = fly_json_obj_get(ctx->args, "command");
    if (cmd_n == nullptr || cmd_n->kind != FLY_JSON_STRING) {
        return fly_tool_result_set_text(out, "Missing required argument: command", true);
    }
    const fly_json_t *to_n = fly_json_obj_get(ctx->args, "timeout");
    uint64_t timeout_ms = (to_n != nullptr && to_n->kind == FLY_JSON_NUMBER && to_n->as.number > 0)
        ? (uint64_t)(to_n->as.number * 1000.0)
        : 120000ull;

    int out_pipe[2];
    if (pipe(out_pipe) != 0) {
        return fly_tool_result_set_text(out, "Failed to create stdout/stderr pipe", true);
    }

    pid_t pid = fork();
    if (pid < 0) {
        close(out_pipe[0]);
        close(out_pipe[1]);
        return fly_tool_result_set_text(out, "Failed to fork shell process", true);
    }

    if (pid == 0) {
        /* Child: own process group so cancel/timeout can kill the whole tree. */
        (void)setpgid(0, 0);
        if (env != nullptr && env->cwd != nullptr && env->cwd[0] != '\0') {
            (void)chdir(env->cwd);
        }
        dup2(out_pipe[1], STDOUT_FILENO);
        dup2(out_pipe[1], STDERR_FILENO);
        close(out_pipe[0]);
        close(out_pipe[1]);
        execl("/bin/sh", "sh", "-c", cmd_n->as.string.ptr, (char *)nullptr);
        _exit(127);
    }

    close(out_pipe[1]);
    int fl = fcntl(out_pipe[0], F_GETFL, 0);
    if (fl >= 0) (void)fcntl(out_pipe[0], F_SETFL, fl | O_NONBLOCK);

    fly_buf_t output;
    fly_buf_init(&output);
    uint64_t deadline = fly_monotonic_ms() + timeout_ms;
    bool aborted = false;
    bool timed_out = false;
    bool eof = false;
    uint64_t shown_at = 0;
    size_t shown_len = 0;

    while (!eof) {
        struct pollfd pfds[2];
        nfds_t nfds = 1;
        pfds[0].fd = out_pipe[0];
        pfds[0].events = POLLIN;
        pfds[0].revents = 0;
        int cfd = fly_cancel_fd(ctx->cancel);
        if (cfd >= 0) {
            pfds[1].fd = cfd;
            pfds[1].events = POLLIN;
            pfds[1].revents = 0;
            nfds = 2;
        }
        uint64_t now = fly_monotonic_ms();
        if (now >= deadline) {
            timed_out = true;
            break;
        }
        int rem = (int)(deadline - now);
        if (rem > 250) rem = 250;
        int rc = poll(pfds, nfds, rem);
        if (fly_cancel_is_cancelled(ctx->cancel) || (nfds == 2 && (pfds[1].revents & POLLIN))) {
            aborted = true;
            break;
        }
        if (rc > 0 && (pfds[0].revents & (POLLIN | POLLHUP | POLLERR))) {
            char buf[4096];
            ssize_t n;
            while ((n = read(out_pipe[0], buf, sizeof(buf))) > 0) {
                (void)fly_buf_append(&output, buf, (size_t)n);
            }
            if (n == 0) eof = true;
        }
        /* Live output: the last 8 KB, at most ten times a second. */
        now = fly_monotonic_ms();
        if (ctx->on_update != nullptr && !eof && output.len > shown_len && now - shown_at >= 100u) {
            size_t from = output.len > 8192u ? output.len - 8192u : 0;
            if (from > 0) {
                const char *nl = memchr(output.data + from, '\n', output.len - from);
                if (nl != nullptr) from = (size_t)(nl + 1 - output.data);
            }
            fly_tool_result_t part = {};
            if (fly_tool_result_set_text(&part, output.data + from, false) == FLY_OK) ctx->on_update(&part, ctx->update_ctx);
            fly_tool_result_free(&part);
            shown_at = now;
            shown_len = output.len;
        }
    }

    if (aborted || timed_out) {
        (void)kill(-pid, SIGTERM);
        uint64_t grace_end = fly_monotonic_ms() + 300u;
        int st = 0;
        while (waitpid(pid, &st, WNOHANG) == 0 && fly_monotonic_ms() < grace_end) {
            poll(nullptr, 0, 20);
        }
        if (waitpid(pid, &st, WNOHANG) == 0) {
            (void)kill(-pid, SIGKILL);
            (void)waitpid(pid, &st, 0);
        }
        /* Keep what it printed, including anything written while shutting down. */
        char rest[4096];
        ssize_t rn;
        while (output.len < 4u * 1024u * 1024u && (rn = read(out_pipe[0], rest, sizeof(rest))) > 0) {
            (void)fly_buf_append(&output, rest, (size_t)rn);
        }
        close(out_pipe[0]);
        fly_trunc_result_t kept;
        (void)fly_truncate_tail(output.data != nullptr ? output.data : "", output.len, FLY_DEFAULT_MAX_LINES, FLY_DEFAULT_MAX_BYTES, &kept);
        fly_buf_free(&output);
        fly_buf_t msg;
        fly_buf_init(&msg);
        (void)fly_buf_append_fmt(&msg, "%s%s%s", kept.content != nullptr ? kept.content : "",
                                 kept.content != nullptr && kept.content[0] != '\0' ? "\n\n" : "", aborted ? "Command aborted" : "Command timed out");
        fly_status_t kst = fly_tool_result_set_text(out, msg.data != nullptr ? msg.data : "Command stopped", true);
        fly_buf_free(&msg);
        fly_trunc_result_free(&kept);
        return kst;
    }

    close(out_pipe[0]);
    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    int exit_code = WIFEXITED(status) ? WEXITSTATUS(status) : (WIFSIGNALED(status) ? (128 + WTERMSIG(status)) : 1);

    fly_trunc_result_t tr;
    (void)fly_truncate_tail(output.data != nullptr ? output.data : "", output.len, FLY_DEFAULT_MAX_LINES, FLY_DEFAULT_MAX_BYTES, &tr);
    fly_buf_free(&output);

    fly_buf_t final_text;
    fly_buf_init(&final_text);
    (void)fly_buf_append_cstr(&final_text, tr.content != nullptr ? tr.content : "");
    if (tr.truncated) {
        (void)fly_buf_append_fmt(&final_text, "\n\n[Output truncated: showing last %zu of %zu lines]", tr.output_lines, tr.total_lines);
    }
    if (exit_code != 0) {
        (void)fly_buf_append_fmt(&final_text, "%sCommand exited with code %d", final_text.len > 0 ? "\n\n" : "", exit_code);
    }

    fly_status_t st = fly_tool_result_set_text(out, final_text.data != nullptr ? final_text.data : "", exit_code != 0);
    fly_buf_free(&final_text);
    fly_trunc_result_free(&tr);
    return st;
}

fly_agent_tool_t fly_tool_bash_make(fly_tool_env_t *env) {
    return (fly_agent_tool_t){
        .name = "bash",
        .label = "Bash",
        .description = "Execute a shell command in the workspace directory.",
        .parameters_json =
            "{\"type\":\"object\",\"required\":[\"command\"],\"properties\":{"
            "\"command\":{\"type\":\"string\",\"description\":\"Shell command to run\"},"
            "\"timeout\":{\"type\":\"number\",\"minimum\":0.1}}}",
        .execute = tool_bash_exec,
        .tool_ctx = env,
    };
}

FLY_EXPORT_MODULE(tool_bash) = {
    .abi_version = FLY_ABI_VERSION,
    .name        = "bash",
    .version     = FLY_VERSION,
    .kind_flags  = FLY_MOD_TOOL,
    .priority    = 11,
    .description = "Run shell commands with process-group kill and tail truncation",
    .init        = nullptr,
    .shutdown    = nullptr,
};
