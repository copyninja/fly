#ifndef FLY_PROVIDERS_H
#define FLY_PROVIDERS_H

#include "fly/ai.h"
#include "fly/tls.h"

typedef struct fly_provider_runtime {
    fly_tls_ctx_t  *tls_ctx;        /* optional; nullptr allowed for plain http:// */
    fly_tls_ctx_t *(*ensure_tls)(void *ctx); /* optional lazy TLS initializer */
    void           *ensure_tls_ctx;
    uint32_t        max_retries;    /* default 3 if 0 */
    uint32_t        base_delay_ms;  /* default 2000 if 0 */
    uint32_t        max_delay_ms;   /* default 60000 if 0 */
    bool            no_prompt_cache; /* anthropic: prompt_cache = false */
} fly_provider_runtime_t;

/* Compiled-in v1 provider stream entry points (M2). */
fly_status_t fly_provider_anthropic_stream(
    const fly_model_t           *model,
    const fly_transcript_t      *transcript,
    const fly_stream_opts_t     *opts,
    fly_cancel_t                *cancel,
    fly_assistant_event_sink_fn  sink,
    void                        *sink_ctx,
    void                        *fn_ctx
);

fly_status_t fly_provider_openai_completions_stream(
    const fly_model_t           *model,
    const fly_transcript_t      *transcript,
    const fly_stream_opts_t     *opts,
    fly_cancel_t                *cancel,
    fly_assistant_event_sink_fn  sink,
    void                        *sink_ctx,
    void                        *fn_ctx
);

fly_status_t fly_provider_openai_responses_stream(
    const fly_model_t           *model,
    const fly_transcript_t      *transcript,
    const fly_stream_opts_t     *opts,
    fly_cancel_t                *cancel,
    fly_assistant_event_sink_fn  sink,
    void                        *sink_ctx,
    void                        *fn_ctx
);

#endif /* FLY_PROVIDERS_H */
