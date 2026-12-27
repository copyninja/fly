#ifndef FLY_LOG_H
#define FLY_LOG_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum : uint8_t {
    FLY_LOG_DEBUG = 0,
    FLY_LOG_INFO  = 1,
    FLY_LOG_WARN  = 2,
    FLY_LOG_ERROR = 3,
} fly_log_level_t;

typedef struct fly_log_entry {
    uint64_t        ts_ms;
    fly_log_level_t level;
    char            tag[24];
    char            msg[256];
} fly_log_entry_t;

constexpr size_t FLY_LOG_RING_CAP = 256u;

void        fly_log_write(fly_log_level_t level, const char *tag, const char *fmt, ...);
size_t      fly_log_snapshot(fly_log_entry_t *out, size_t max_out); /* newest first */
size_t      fly_log_count(void);
uint64_t    fly_log_seq(void);
void        fly_log_clear(void);
void        fly_log_set_stderr(bool enabled);
const char *fly_log_level_str(fly_log_level_t level);

#define FLY_LOGD(tag, ...) fly_log_write(FLY_LOG_DEBUG, (tag), __VA_ARGS__)
#define FLY_LOGI(tag, ...) fly_log_write(FLY_LOG_INFO,  (tag), __VA_ARGS__)
#define FLY_LOGW(tag, ...) fly_log_write(FLY_LOG_WARN,  (tag), __VA_ARGS__)
#define FLY_LOGE(tag, ...) fly_log_write(FLY_LOG_ERROR, (tag), __VA_ARGS__)

#endif /* FLY_LOG_H */
