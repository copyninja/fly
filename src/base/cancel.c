#define _POSIX_C_SOURCE 200809L

#include "fly/base.h"

#include <errno.h>
#include <fcntl.h>
#include <stdatomic.h>
#include <unistd.h>

static void set_nonblock_cloexec(int fd) {
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags >= 0) {
        (void)fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    }
    int fdflags = fcntl(fd, F_GETFD, 0);
    if (fdflags >= 0) {
        (void)fcntl(fd, F_SETFD, fdflags | FD_CLOEXEC);
    }
}

fly_status_t fly_cancel_init(fly_cancel_t *cancel) {
    if (cancel == nullptr) {
        return FLY_ERR_INVALID_ARG;
    }
    atomic_init(&cancel->cancelled, false);
    cancel->pipe_rd = -1;
    cancel->pipe_wr = -1;

    int fds[2];
    if (pipe(fds) != 0) {
        return FLY_ERR_IO;
    }
    set_nonblock_cloexec(fds[0]);
    set_nonblock_cloexec(fds[1]);
    cancel->pipe_rd = fds[0];
    cancel->pipe_wr = fds[1];
    return FLY_OK;
}

void fly_cancel_trigger(fly_cancel_t *cancel) {
    if (cancel == nullptr) {
        return;
    }
    bool prev = atomic_exchange_explicit(&cancel->cancelled, true, memory_order_release);
    if (!prev && cancel->pipe_wr >= 0) {
        unsigned char byte = 1;
        ssize_t n;
        do {
            n = write(cancel->pipe_wr, &byte, 1);
        } while (n < 0 && errno == EINTR);
    }
}

void fly_cancel_reset(fly_cancel_t *cancel) {
    if (cancel == nullptr) {
        return;
    }
    if (cancel->pipe_rd >= 0) {
        unsigned char drain[64];
        while (read(cancel->pipe_rd, drain, sizeof(drain)) > 0) {
            /* drain pending wake bytes */
        }
    }
    atomic_store_explicit(&cancel->cancelled, false, memory_order_release);
}

bool fly_cancel_is_cancelled(const fly_cancel_t *cancel) {
    if (cancel == nullptr) {
        return false;
    }
    return atomic_load_explicit(&cancel->cancelled, memory_order_acquire);
}

int fly_cancel_fd(const fly_cancel_t *cancel) {
    return cancel != nullptr ? cancel->pipe_rd : -1;
}

void fly_cancel_destroy(fly_cancel_t *cancel) {
    if (cancel == nullptr) {
        return;
    }
    if (cancel->pipe_rd >= 0) {
        close(cancel->pipe_rd);
        cancel->pipe_rd = -1;
    }
    if (cancel->pipe_wr >= 0) {
        close(cancel->pipe_wr);
        cancel->pipe_wr = -1;
    }
}
