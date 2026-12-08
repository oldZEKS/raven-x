#ifndef RAVENX_TX_ID_H
#define RAVENX_TX_ID_H

#include "http_winhttp.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct XTxIdState {
    uint8_t key_bytes[64];
    size_t  key_len;
    char    anim_key[128];
    int64_t fetched_at;
    bool    initialized;
} XTxIdState;

bool x_sha256(const uint8_t *data, size_t len, uint8_t out_hash[32]);

/*
 * Loads cached tx key material from disk (valid for 6 hours), or fetches
 * https://x.com/home + its ondemand.s.<hash>a.js script to bootstrap fresh
 * twitter-site-verification bytes and animation key material.
 */
bool x_tx_id_bootstrap(XHttpClient *http, const char *cache_path, XTxIdState *state);

/* Generates per-request x-client-transaction-id header value. */
bool x_tx_id_generate(const XTxIdState *state, const char *method,
                      const char *path, char *out_b64, size_t out_sz);

#endif /* RAVENX_TX_ID_H */
