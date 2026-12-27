#include "fly/tools.h"

#include <pthread.h>
#include <stdlib.h>
#include <string.h>

typedef struct path_lock {
    char             *path;
    size_t            waiters;
    bool              held;
    struct path_lock *next;
} path_lock_t;

struct fly_mutation_queue {
    pthread_mutex_t mu;
    pthread_cond_t  cv;
    path_lock_t    *locks;
};

fly_mutation_queue_t *fly_mutation_queue_create(void) {
    fly_mutation_queue_t *q = calloc(1, sizeof(fly_mutation_queue_t));
    if (q == nullptr) return nullptr;
    pthread_mutex_init(&q->mu, nullptr);
    pthread_cond_init(&q->cv, nullptr);
    return q;
}

void fly_mutation_queue_destroy(fly_mutation_queue_t *q) {
    if (q == nullptr) return;
    path_lock_t *cur = q->locks;
    while (cur != nullptr) {
        path_lock_t *next = cur->next;
        free(cur->path);
        free(cur);
        cur = next;
    }
    pthread_cond_destroy(&q->cv);
    pthread_mutex_destroy(&q->mu);
    free(q);
}

static path_lock_t *find_or_add(fly_mutation_queue_t *q, const char *path) {
    for (path_lock_t *cur = q->locks; cur != nullptr; cur = cur->next) {
        if (strcmp(cur->path, path) == 0) return cur;
    }
    path_lock_t *node = calloc(1, sizeof(path_lock_t));
    if (node == nullptr) return nullptr;
    node->path = fly_heap_strdup(path);
    node->next = q->locks;
    q->locks = node;
    return node;
}

void fly_mutation_queue_lock(fly_mutation_queue_t *q, const char *path) {
    if (q == nullptr || path == nullptr) return;
    pthread_mutex_lock(&q->mu);
    path_lock_t *node = find_or_add(q, path);
    if (node != nullptr) {
        ++node->waiters;
        while (node->held) {
            pthread_cond_wait(&q->cv, &q->mu);
        }
        node->held = true;
    }
    pthread_mutex_unlock(&q->mu);
}

void fly_mutation_queue_unlock(fly_mutation_queue_t *q, const char *path) {
    if (q == nullptr || path == nullptr) return;
    pthread_mutex_lock(&q->mu);
    path_lock_t **pp = &q->locks;
    while (*pp != nullptr) {
        path_lock_t *cur = *pp;
        if (strcmp(cur->path, path) == 0) {
            cur->held = false;
            --cur->waiters;
            if (cur->waiters == 0) {
                *pp = cur->next;
                free(cur->path);
                free(cur);
            }
            pthread_cond_broadcast(&q->cv);
            break;
        }
        pp = &cur->next;
    }
    pthread_mutex_unlock(&q->mu);
}
