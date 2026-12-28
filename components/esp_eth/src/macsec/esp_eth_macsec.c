/*
 * SPDX-FileCopyrightText: 2025-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file esp_eth_macsec.c
 * @brief Private software MACsec/SecY implementation
 *
 * This low-level object is intentionally private. It provides a standalone
 * software SecY datapath and SA lifecycle without depending on 802.1X, MKA,
 * or any higher-level Ethernet security-session integration.
 */

#include "sdkconfig.h"

#if CONFIG_ETH_MACSEC_ENABLE

#include <string.h>
#include <stdlib.h>
#include <stdint.h>
#include <stdatomic.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_private/esp_eth_macsec_internal.h"
#if CONFIG_ETH_MACSEC_TEST_ENABLE
#include "esp_eth_macsec_test.h"
#endif
#include "esp_eth_macsec_driver_i.h"
#include "esp_eth_macsec_crypto.h"  /* Crypto backend abstraction */
#include "esp_eth_spec.h"  /* For ETH_ADDR_LEN, ETH_HEADER_LEN etc. */
#include "mbedtls/platform_util.h"

static const char *TAG = "eth_macsec";

/* Thread safety macros for SA operations */
#define MACSEC_KEY_LOCK(ctx)    xSemaphoreTake((ctx)->key_lock, portMAX_DELAY)
#define MACSEC_KEY_UNLOCK(ctx)  xSemaphoreGive((ctx)->key_lock)


/* TCI field bits */
#define TCI_V  0x80
#define TCI_ES 0x40
#define TCI_SC 0x20
#define TCI_SCB 0x10
#define TCI_E  0x08
#define TCI_C  0x04

/* Local constants (moved from public header) */
#define MACSEC_ICV_LEN          16  /* GCM-AES ICV length */
#define MACSEC_OVERHEAD         ESP_ETH_MACSEC_OVERHEAD

/* DA+SA only (no EtherType), ETH_HEADER_LEN includes EtherType */
#define MACSEC_DA_SA_LEN        (ETH_ADDR_LEN * 2)

/* MACsec constants */
#define MACSEC_SCI_LEN          8   /* Secure Channel Identifier length */
#define MACSEC_IV_LEN           12  /* GCM IV length (SCI + PN) */
#define MACSEC_SECTAG_SIZE      8   /* SecTAG without SCI: EtherType + TCI/SL + PN */
#define MACSEC_SECTAG_WITHOUT_SCI 6 /* SecTAG length when SC bit cleared (TCI+SL+PN) */
#define MACSEC_SAK_128_LEN      16  /* AES-128 key length */
#define MACSEC_SAK_256_LEN      32  /* AES-256 key length */
#define MACSEC_HEADROOM_SHIFT   32  /* Required headroom for in-place encryption */
#define MACSEC_ETHERTYPE_LEN    2   /* EtherType field length */
#define MACSEC_PN_LEN           4   /* Packet Number length */
#define MACSEC_TCI_SL_LEN       2   /* TCI + Short Length fields */
#define MACSEC_AN_MASK          0x03 /* Association Number mask (bits 0-1) */
#define MACSEC_INVALID_AN       0xFF /* Unconfigured Association Number */
#define MACSEC_MAX_SA_SLOTS     8   /* Four independent TX SAs + four independent RX SAs */
#define MACSEC_API_CLOSING_BIT  UINT32_C(0x80000000)
#define MACSEC_API_REF_MASK     UINT32_C(0x7fffffff)
/* Minimum syntactically parseable protected frame before FCS. */
#define MACSEC_MIN_FRAME_LEN    (MACSEC_DA_SA_LEN + MACSEC_SECTAG_SIZE + MACSEC_ICV_LEN)
/* Minimum Ethernet frame length excluding FCS (DA+SA+payload/pad). */
#define MACSEC_ETH_MIN_NO_FCS   (ETH_MIN_PACKET_SIZE - ETH_CRC_LEN)

/*
 * MACsec logging macros with level support.
 * When CONFIG_ETH_MACSEC_VERBOSE_LOGS is enabled:
 *   - LOGV and LOGD are promoted to INFO level
 *   - LOGE and LOGW remain at their original levels
 */
#define MACSEC_LOGE(tag, fmt, ...) ESP_LOGE(tag, fmt, ##__VA_ARGS__)
#define MACSEC_LOGW(tag, fmt, ...) ESP_LOGW(tag, fmt, ##__VA_ARGS__)
#define MACSEC_LOGI(tag, fmt, ...) ESP_LOGI(tag, fmt, ##__VA_ARGS__)

#if CONFIG_ETH_MACSEC_VERBOSE_LOGS
#define MACSEC_LOGD(tag, fmt, ...) ESP_LOGI(tag, fmt, ##__VA_ARGS__)
#define MACSEC_LOGV(tag, fmt, ...) ESP_LOGI(tag, fmt, ##__VA_ARGS__)
#else
#define MACSEC_LOGD(tag, fmt, ...) ESP_LOGD(tag, fmt, ##__VA_ARGS__)
#define MACSEC_LOGV(tag, fmt, ...) ESP_LOGV(tag, fmt, ##__VA_ARGS__)
#endif

#if CONFIG_ETH_MACSEC_TEST_ENABLE
/* One-shot initial TX PN override used only by PN-exhaustion/rekey tests. */
static _Atomic uint32_t s_initial_tx_pn = 1;
#endif

/*****************************************************************************
 * Software Driver Context
 ****************************************************************************/

/* The internal API uses esp_eth_macsec_ctx_t as an opaque handle.
 * Internally it's the same as esp_eth_macsec_driver_ctx_t.
 * Define them as the same struct to avoid UBSan type_mismatch. */
#define esp_eth_macsec_ctx esp_eth_macsec_driver_ctx

/**
 * @brief MACsec key slot (unified key + direction metadata)
 *
 * Each key slot contains:
 * - Crypto key (backend-agnostic via macsec_crypto_key_t)
 * - TX/RX Association Numbers
 * - TX/RX Confidentiality offsets
 * - TX/RX SCIs
 *
 * A slot may carry one or both directions, but normal public installation
 * allocates TX and RX SAs independently so opposite directions never need to
 * share key material. Eight slots cover all four AN values in both directions.
 */
typedef struct {
    bool valid;                       /* Is this key slot in use? */
    _Atomic uint8_t state;            /* Slot lifecycle state */
    _Atomic uint32_t refcnt;          /* In-flight datapath users */
    _Atomic uint32_t tx_refcnt;       /* In-flight TX users of TX metadata */
    _Atomic uint32_t rx_refcnt;       /* In-flight RX users of RX metadata */
    _Atomic bool tx_deleting;         /* Blocks TX reconfigure while delete drains */
    _Atomic bool rx_deleting;         /* Blocks RX reconfigure while delete drains */

    /* Crypto key (backend-agnostic) */
    macsec_crypto_key_t *crypto_key;   /* Opaque crypto key handle */
    SemaphoreHandle_t crypto_lock;      /* Serialize mutable backend context use */
    uint8_t sak_material[MACSEC_SAK_256_LEN]; /* Nonce-namespace check; zeroized on free */
    size_t sak_len;

    /* TX direction metadata */
    _Atomic uint8_t tx_an;            /* TX Association Number (0-3) */
    uint8_t tx_sci[MACSEC_SCI_LEN];   /* TX SCI (My MAC + Port) */
    esp_eth_macsec_conf_offset_t tx_conf_offset;
    _Atomic bool tx_enabled;
    _Atomic uint32_t tx_next_pn;        /* Per-TX-SA next packet number */

    /* RX direction metadata */
    _Atomic uint8_t rx_an;            /* RX Association Number (0-3) */
    uint8_t rx_sci[MACSEC_SCI_LEN];   /* RX SCI (Peer MAC + Port) */
    esp_eth_macsec_conf_offset_t rx_conf_offset;
    uint32_t rx_lowest_pn;              /* Per-RX-SA lowest acceptable PN */
    uint32_t rx_highest_pn;
    uint64_t rx_replay_bitmap;
    _Atomic bool rx_enabled;
} esp_eth_macsec_key_t;

typedef enum {
    MACSEC_SLOT_EMPTY = 0,
    MACSEC_SLOT_STAGED = 1,
    MACSEC_SLOT_ACTIVE = 2,
    MACSEC_SLOT_RETIRED_PENDING_FREE = 3,
} macsec_slot_state_t;

struct esp_eth_macsec_driver_ctx {
    const esp_eth_macsec_driver_t *driver; /* Driver instance for this context */
    esp_eth_macsec_cipher_t cipher;
    bool always_include_sci;
    _Atomic bool shutting_down;
    /* Closing bit and public-API references share one atomic word so API
     * admission and teardown have a single linearization point. */
    _Atomic uint32_t api_state;

    /* Four TX plus four RX SAs; directional installs are independent. */
    esp_eth_macsec_key_t keys[MACSEC_MAX_SA_SLOTS];
    _Atomic uint8_t active_key_slot;  /* Atomic: Index of selected TX slot */
    SemaphoreHandle_t key_lock;       /* Mutex for control-plane SA operations */

    bool replay_protect;
    uint32_t replay_window;

    /* Statistics are shared by concurrent datapath callers. A dedicated
     * mutex avoids relying on 64-bit C11 atomics on 32-bit targets. */
    SemaphoreHandle_t stats_lock;
    uint64_t stat_tx_protected;
    uint64_t stat_tx_bytes;
    uint64_t stat_rx_validated;
    uint64_t stat_rx_bytes;
    uint64_t stat_rx_integrity_fail;
    uint64_t stat_rx_replay_fail;

};

static bool macsec_api_enter(esp_eth_macsec_driver_ctx_t *ctx)
{
    if (!ctx) {
        return false;
    }

    uint32_t state = atomic_load_explicit(&ctx->api_state, memory_order_acquire);
    for (;;) {
        if (state & MACSEC_API_CLOSING_BIT) {
            return false;
        }
        if ((state & MACSEC_API_REF_MASK) == MACSEC_API_REF_MASK) {
            return false;
        }
        if (atomic_compare_exchange_weak_explicit(&ctx->api_state, &state, state + 1,
                                                  memory_order_acq_rel, memory_order_acquire)) {
            return true;
        }
    }
}

static void macsec_api_leave(esp_eth_macsec_driver_ctx_t *ctx)
{
    atomic_fetch_sub_explicit(&ctx->api_state, 1, memory_order_release);
}

static inline void macsec_stat_add(esp_eth_macsec_driver_ctx_t *ctx,
                                   uint64_t *counter, uint64_t value)
{
    if (!ctx || !ctx->stats_lock || !counter) {
        return;
    }
    xSemaphoreTake(ctx->stats_lock, portMAX_DELAY);
    *counter += value;
    xSemaphoreGive(ctx->stats_lock);
}

/*****************************************************************************
 * Key Slot Helpers
 ****************************************************************************/

/**
 * @brief Free crypto resources for a key slot
 *
 * Cleans up crypto key resources and clears slot metadata.
 */
static void free_key_slot(esp_eth_macsec_key_t *key)
{
    if (!key) return;
    if (key->crypto_key) {
        macsec_crypto_key_free(key->crypto_key);
        key->crypto_key = NULL;
    }
    mbedtls_platform_zeroize(key->sak_material, sizeof(key->sak_material));
    key->sak_len = 0;
    key->valid = false;
    atomic_store(&key->tx_an, MACSEC_INVALID_AN);
    atomic_store(&key->rx_an, MACSEC_INVALID_AN);
    memset(key->tx_sci, 0, sizeof(key->tx_sci));
    memset(key->rx_sci, 0, sizeof(key->rx_sci));
    key->tx_conf_offset = ESP_ETH_MACSEC_CONF_OFFSET_0;
    atomic_store(&key->tx_enabled, false);
    atomic_store(&key->tx_next_pn, 1);
    key->rx_conf_offset = ESP_ETH_MACSEC_CONF_OFFSET_0;
    atomic_store(&key->rx_enabled, false);
    key->rx_lowest_pn = 1;
    key->rx_highest_pn = 0;
    key->rx_replay_bitmap = 0;
    atomic_store(&key->state, MACSEC_SLOT_EMPTY);
    /* Leave refcnt/tx_refcnt/rx_refcnt alone. A datapath call may take its
     * reference after the caller saw zero, then drop it when its state recheck
     * fails. Clearing the counters in between would make that drop underflow,
     * and later deletes and deinit would wait forever. */
    atomic_store(&key->tx_deleting, false);
    atomic_store(&key->rx_deleting, false);
}

/**
 * @brief Install key material into a key slot
 *
 * Initializes crypto key with the provided SAK.
 * @return ESP_OK on success, error code otherwise
 */
static esp_err_t install_key_to_slot(esp_eth_macsec_key_t *key, const uint8_t *sak, size_t sak_len)
{
    if (!key || !sak || (sak_len != MACSEC_SAK_128_LEN && sak_len != MACSEC_SAK_256_LEN)) {
        return ESP_ERR_INVALID_ARG;
    }

    /* Clean up any existing key material first */
    free_key_slot(key);

    /* Import key (allocates new crypto context). Keep a private comparison
     * copy only after successful import so no other live SA can reuse the
     * same SAK+SCI nonce namespace. */
    esp_err_t ret = macsec_crypto_key_import(sak, sak_len, &key->crypto_key);
    if (ret != ESP_OK) {
        return ret;
    }
    memcpy(key->sak_material, sak, sak_len);
    key->sak_len = sak_len;
    return ESP_OK;
}

static int find_key_slot_by_direction_an_any_state(esp_eth_macsec_driver_ctx_t *ctx,
                                                       uint8_t an,
                                                       esp_eth_macsec_direction_t dir)
{
    for (int i = 0; i < MACSEC_MAX_SA_SLOTS; i++) {
        esp_eth_macsec_key_t *key = &ctx->keys[i];
        if (atomic_load(&key->state) == MACSEC_SLOT_EMPTY) {
            continue;
        }
        if (dir == ESP_ETH_MACSEC_DIR_TX && atomic_load(&key->tx_an) == an) {
            return i;
        }
        if (dir == ESP_ETH_MACSEC_DIR_RX && atomic_load(&key->rx_an) == an) {
            return i;
        }
    }
    return -1;
}

static int get_available_key_slot_locked(esp_eth_macsec_driver_ctx_t *ctx)
{
    for (int i = 0; i < MACSEC_MAX_SA_SLOTS; i++) {
        if (atomic_load(&ctx->keys[i].state) == MACSEC_SLOT_EMPTY) {
            return i;
        }
    }
    for (int i = 0; i < MACSEC_MAX_SA_SLOTS; i++) {
        if (atomic_load(&ctx->keys[i].state) == MACSEC_SLOT_RETIRED_PENDING_FREE &&
            atomic_load(&ctx->keys[i].refcnt) == 0) {
            free_key_slot(&ctx->keys[i]);
            return i;
        }
    }
    return -1;
}

static bool try_reclaim_slot_locked(esp_eth_macsec_key_t *key)
{
    macsec_slot_state_t state = atomic_load(&key->state);
    if (state == MACSEC_SLOT_EMPTY) {
        return true;
    }
    if (state != MACSEC_SLOT_RETIRED_PENDING_FREE || atomic_load(&key->refcnt) != 0) {
        return false;
    }
    free_key_slot(key);
    return true;
}

static void refresh_slot_state_locked(esp_eth_macsec_key_t *key)
{
    if (!key->valid) {
        atomic_store(&key->state, MACSEC_SLOT_EMPTY);
        return;
    }
    if (atomic_load(&key->tx_enabled) || atomic_load(&key->rx_enabled)) {
        atomic_store(&key->state, MACSEC_SLOT_ACTIVE);
        return;
    }
    if (atomic_load(&key->tx_an) != MACSEC_INVALID_AN ||
        atomic_load(&key->rx_an) != MACSEC_INVALID_AN) {
        atomic_store(&key->state, MACSEC_SLOT_STAGED);
    } else {
        atomic_store(&key->state, MACSEC_SLOT_RETIRED_PENDING_FREE);
    }
}

static int find_enabled_tx_slot_locked(esp_eth_macsec_driver_ctx_t *ctx, int exclude)
{
    for (int i = 0; i < MACSEC_MAX_SA_SLOTS; i++) {
        if (i == exclude) {
            continue;
        }
        esp_eth_macsec_key_t *key = &ctx->keys[i];
        if ((atomic_load(&key->state) == MACSEC_SLOT_ACTIVE ||
             atomic_load(&key->state) == MACSEC_SLOT_STAGED) &&
            atomic_load(&key->tx_enabled) &&
            atomic_load(&key->tx_an) != MACSEC_INVALID_AN) {
            return i;
        }
    }
    return -1;
}

static esp_eth_macsec_key_t *acquire_active_tx_key(esp_eth_macsec_driver_ctx_t *ctx, int *slot_idx)
{
    /* Deinit waits for admitted calls before it disables the TX SA, so a retry
     * must stop on shutting_down instead of waiting for the SA to go away. */
    while (!atomic_load(&ctx->shutting_down)) {
        int slot = atomic_load(&ctx->active_key_slot);
        esp_eth_macsec_key_t *key = &ctx->keys[slot];

        if (atomic_load(&key->state) != MACSEC_SLOT_ACTIVE ||
            !atomic_load(&key->tx_enabled)) {
            return NULL;
        }

        atomic_fetch_add(&key->tx_refcnt, 1);
        atomic_fetch_add(&key->refcnt, 1);

        if (!atomic_load(&ctx->shutting_down) &&
            atomic_load(&ctx->active_key_slot) == slot &&
            atomic_load(&key->state) == MACSEC_SLOT_ACTIVE &&
            atomic_load(&key->tx_enabled) &&
            !atomic_load(&key->tx_deleting)) {
            if (slot_idx) {
                *slot_idx = slot;
            }
            return key;
        }

        atomic_fetch_sub(&key->refcnt, 1);
        atomic_fetch_sub(&key->tx_refcnt, 1);
    }
    return NULL;
}

static esp_eth_macsec_key_t *acquire_rx_key_by_an(esp_eth_macsec_driver_ctx_t *ctx,
                                                  uint8_t an, int *slot_idx)
{
    if (atomic_load(&ctx->shutting_down)) {
        return NULL;
    }
    for (int i = 0; i < MACSEC_MAX_SA_SLOTS; i++) {
        esp_eth_macsec_key_t *key = &ctx->keys[i];
        macsec_slot_state_t state = atomic_load(&key->state);

        if (state != MACSEC_SLOT_STAGED && state != MACSEC_SLOT_ACTIVE) {
            continue;
        }

        atomic_fetch_add(&key->rx_refcnt, 1);
        atomic_fetch_add(&key->refcnt, 1);
        state = atomic_load(&key->state);
        if (!atomic_load(&ctx->shutting_down) &&
            (state == MACSEC_SLOT_STAGED || state == MACSEC_SLOT_ACTIVE) &&
            atomic_load(&key->rx_enabled) &&
            atomic_load(&key->rx_an) == an &&
            !atomic_load(&key->rx_deleting)) {
            if (slot_idx) {
                *slot_idx = i;
            }
            return key;
        }

        atomic_fetch_sub(&key->refcnt, 1);
        atomic_fetch_sub(&key->rx_refcnt, 1);
    }

    return NULL;
}

static inline void release_tx_key_slot(esp_eth_macsec_key_t *key)
{
    if (key) {
        atomic_fetch_sub(&key->refcnt, 1);
        atomic_fetch_sub(&key->tx_refcnt, 1);
    }
}

static inline void release_rx_key_slot(esp_eth_macsec_key_t *key)
{
    if (key) {
        atomic_fetch_sub(&key->refcnt, 1);
        atomic_fetch_sub(&key->rx_refcnt, 1);
    }
}

/**
 * @brief Build MACsec IV (Initialization Vector)
 *
 * IV = SCI (8 bytes) || PN (4 bytes)
 */
static void build_macsec_iv(uint8_t *iv, const uint8_t *sci, uint32_t pn)
{
    memcpy(iv, sci, MACSEC_SCI_LEN);
    iv[8] = (pn >> 24) & 0xFF;
    iv[9] = (pn >> 16) & 0xFF;
    iv[10] = (pn >> 8) & 0xFF;
    iv[11] = pn & 0xFF;
}

static bool macsec_ranges_overlap(const void *a, size_t a_len,
                                  const void *b, size_t b_len)
{
    if (!a || !b || a_len == 0 || b_len == 0) {
        return false;
    }
    uintptr_t a_start = (uintptr_t)a;
    uintptr_t b_start = (uintptr_t)b;
    return a_start <= b_start ? (b_start - a_start) < a_len :
                                (a_start - b_start) < b_len;
}

static esp_err_t validate_macsec_sectag(const uint8_t *frame, size_t frame_len,
                                        size_t data_start, size_t *protected_frame_len)
{
    uint8_t tci = frame[14];
    uint8_t sl_octet = frame[15];
    uint8_t short_len = sl_octet & 0x3F;

    if ((tci & TCI_V) != 0 || (sl_octet & 0xC0) != 0) {
        return ESP_ERR_INVALID_ARG;
    }
    if ((tci & (TCI_ES | TCI_SCB)) != 0) {
        return ESP_ERR_INVALID_ARG;
    }
    if (((tci & TCI_E) != 0) != ((tci & TCI_C) != 0)) {
        return ESP_ERR_INVALID_ARG;
    }

    uint32_t pn = ((uint32_t)frame[16] << 24) |
                  ((uint32_t)frame[17] << 16) |
                  ((uint32_t)frame[18] << 8) |
                  (uint32_t)frame[19];
    if (pn == 0) {
        return ESP_ERR_INVALID_ARG;
    }

    if (short_len != 0) {
        /* Secure Data includes the original EtherType. */
        if (short_len < MACSEC_ETHERTYPE_LEN || short_len >= 48) {
            return ESP_ERR_INVALID_ARG;
        }
        size_t protected_len = data_start + short_len + MACSEC_ICV_LEN;
        /* SL may locate the ICV before minimum-size Ethernet padding, but
         * arbitrary unauthenticated trailers are never accepted. */
        if (frame_len != protected_len &&
            !(protected_len < MACSEC_ETH_MIN_NO_FCS &&
              frame_len == MACSEC_ETH_MIN_NO_FCS)) {
            return ESP_ERR_INVALID_ARG;
        }
        *protected_frame_len = protected_len;
    } else {
        *protected_frame_len = 0;
    }
    return ESP_OK;
}

/*****************************************************************************
 * Software Driver Implementation
 ****************************************************************************/

static esp_err_t sw_macsec_init(esp_eth_macsec_cipher_t cipher,
                                 esp_eth_macsec_driver_ctx_t **out_ctx)
{
    ESP_RETURN_ON_FALSE(out_ctx, ESP_ERR_INVALID_ARG, TAG, "out_ctx is null");
    *out_ctx = NULL;
    ESP_RETURN_ON_FALSE(cipher == ESP_ETH_MACSEC_CIPHER_GCM_AES_128 ||
                        cipher == ESP_ETH_MACSEC_CIPHER_GCM_AES_256,
                        ESP_ERR_INVALID_ARG, TAG, "unsupported cipher");
#if CONFIG_MBEDTLS_AES_ONLY_128_BIT_KEY_LENGTH
    ESP_RETURN_ON_FALSE(cipher != ESP_ETH_MACSEC_CIPHER_GCM_AES_256,
                        ESP_ERR_NOT_SUPPORTED, TAG, "AES-256 disabled by mbedTLS configuration");
#endif

    /* ESP32's libc allocator may only guarantee word alignment, whereas
     * this SecY context contains 64-bit counters. Explicitly align the
     * entire object to avoid UBSan type_mismatch on strict-alignment builds. */
    esp_eth_macsec_driver_ctx_t *ctx =
        heap_caps_aligned_calloc(16, 1, sizeof(esp_eth_macsec_driver_ctx_t), MALLOC_CAP_8BIT);
    ESP_RETURN_ON_FALSE(ctx, ESP_ERR_NO_MEM, TAG, "failed to allocate context");

    ctx->cipher = cipher;
    ctx->always_include_sci = false;
    atomic_init(&ctx->shutting_down, false);
    atomic_init(&ctx->api_state, 0);

    for (int i = 0; i < MACSEC_MAX_SA_SLOTS; i++) {
        ctx->keys[i].crypto_lock = xSemaphoreCreateMutex();
        if (!ctx->keys[i].crypto_lock) {
            for (int j = 0; j < i; j++) {
                vSemaphoreDelete(ctx->keys[j].crypto_lock);
            }
            free(ctx);
            return ESP_ERR_NO_MEM;
        }
        free_key_slot(&ctx->keys[i]);
    }
    atomic_store(&ctx->active_key_slot, 0);
    ctx->replay_protect = true;
    ctx->replay_window = 0;

    ctx->stats_lock = xSemaphoreCreateMutex();
    if (ctx->stats_lock == NULL) {
        for (int i = 0; i < MACSEC_MAX_SA_SLOTS; i++) {
            if (ctx->keys[i].crypto_lock) {
                vSemaphoreDelete(ctx->keys[i].crypto_lock);
                ctx->keys[i].crypto_lock = NULL;
            }
        }
        free(ctx);
        ESP_LOGE(TAG, "failed to create stats_lock mutex");
        return ESP_ERR_NO_MEM;
    }

    /* Initialize thread safety mutex */
    ctx->key_lock = xSemaphoreCreateMutex();
    if (ctx->key_lock == NULL) {
        vSemaphoreDelete(ctx->stats_lock);
        ctx->stats_lock = NULL;
        for (int i = 0; i < MACSEC_MAX_SA_SLOTS; i++) {
            if (ctx->keys[i].crypto_lock) {
                vSemaphoreDelete(ctx->keys[i].crypto_lock);
                ctx->keys[i].crypto_lock = NULL;
            }
        }
        free(ctx);
        ESP_LOGE(TAG, "failed to create key_lock mutex");
        return ESP_ERR_NO_MEM;
    }

    *out_ctx = ctx;
    MACSEC_LOGI(TAG, "SW MACsec driver initialized");

    return ESP_OK;
}

static esp_err_t sw_macsec_deinit(esp_eth_macsec_driver_ctx_t *ctx)
{
    ESP_RETURN_ON_FALSE(ctx, ESP_ERR_INVALID_ARG, TAG, "null context");

    uint32_t old_api_state = atomic_fetch_or_explicit(&ctx->api_state, MACSEC_API_CLOSING_BIT,
                                                        memory_order_acq_rel);
    if (old_api_state & MACSEC_API_CLOSING_BIT) {
        return ESP_ERR_INVALID_STATE;
    }
    atomic_store_explicit(&ctx->shutting_down, true, memory_order_release);

    /* The closing bit rejects calls that entered while ctx was still live.
     * Terminal deinit MUST be externally serialized against any new API
     * entry: the closing bit cannot protect a caller that starts with a freed
     * context pointer. Drain calls admitted before destroying locks/keys. */
    while ((atomic_load_explicit(&ctx->api_state, memory_order_acquire) & MACSEC_API_REF_MASK) != 0) {
        vTaskDelay(1);
    }

    MACSEC_KEY_LOCK(ctx);
    for (int i = 0; i < MACSEC_MAX_SA_SLOTS; i++) {
        atomic_store(&ctx->keys[i].tx_enabled, false);
        atomic_store(&ctx->keys[i].rx_enabled, false);
        if (ctx->keys[i].valid) {
            atomic_store(&ctx->keys[i].state, MACSEC_SLOT_RETIRED_PENDING_FREE);
        }
    }
    MACSEC_KEY_UNLOCK(ctx);

    for (int i = 0; i < MACSEC_MAX_SA_SLOTS; i++) {
        while (atomic_load(&ctx->keys[i].refcnt) != 0) {
            vTaskDelay(1);
        }
    }

    MACSEC_KEY_LOCK(ctx);
    for (int i = 0; i < MACSEC_MAX_SA_SLOTS; i++) {
        free_key_slot(&ctx->keys[i]);
    }
    MACSEC_KEY_UNLOCK(ctx);

    for (int i = 0; i < MACSEC_MAX_SA_SLOTS; i++) {
        if (ctx->keys[i].crypto_lock) {
            vSemaphoreDelete(ctx->keys[i].crypto_lock);
            ctx->keys[i].crypto_lock = NULL;
        }
    }
    if (ctx->key_lock) {
        vSemaphoreDelete(ctx->key_lock);
        ctx->key_lock = NULL;
    }
    if (ctx->stats_lock) {
        vSemaphoreDelete(ctx->stats_lock);
        ctx->stats_lock = NULL;
    }

    free(ctx);
    MACSEC_LOGI(TAG, "SW MACsec driver deinitialized");
    return ESP_OK;
}

/*****************************************************************************
 * GCM Crypto Helpers (using crypto backend abstraction)
 ****************************************************************************/

/**
 * @brief GCM encrypt with authentication tag
 *
 * Wrapper around crypto backend.
 * Note: MACsec spec (IEEE 802.1AE) guarantees ICV immediately follows ciphertext.
 */
static esp_err_t macsec_gcm_encrypt(esp_eth_macsec_key_t *key,
                               const uint8_t *iv, size_t iv_len,
                               const uint8_t *aad, size_t aad_len,
                               const uint8_t *input, size_t input_len,
                               uint8_t *output, uint8_t *tag, size_t tag_len)
{
    if (!key || !key->crypto_lock || !macsec_crypto_key_valid(key->crypto_key)) {
        return ESP_ERR_INVALID_STATE;
    }
    xSemaphoreTake(key->crypto_lock, portMAX_DELAY);
    esp_err_t ret = macsec_crypto_gcm_encrypt(key->crypto_key, iv, iv_len,
                                       aad, aad_len, input, input_len,
                                       output, tag, tag_len);
    xSemaphoreGive(key->crypto_lock);
    return ret;
}

/**
 * @brief GCM decrypt with authentication verification
 *
 * Wrapper around crypto backend.
 * Note: MACsec spec (IEEE 802.1AE) guarantees ICV immediately follows ciphertext.
 */
static esp_err_t macsec_gcm_decrypt(esp_eth_macsec_key_t *key,
                               const uint8_t *iv, size_t iv_len,
                               const uint8_t *aad, size_t aad_len,
                               const uint8_t *input, size_t input_len,
                               const uint8_t *tag, size_t tag_len,
                               uint8_t *output)
{
    if (!key || !key->crypto_lock || !macsec_crypto_key_valid(key->crypto_key)) {
        return ESP_ERR_INVALID_STATE;
    }
    xSemaphoreTake(key->crypto_lock, portMAX_DELAY);
    esp_err_t ret = macsec_crypto_gcm_decrypt(key->crypto_key, iv, iv_len,
                                       aad, aad_len, input, input_len,
                                       tag, tag_len, output);
    xSemaphoreGive(key->crypto_lock);
    return ret;
}


/**
 * @brief Configure Secure Association (SA) (driver op implementation)
 *
 * New generations are staged without becoming usable. The control plane
 * explicitly enables, disables and deletes each direction; datapath
 * observation never retires an SA.
 */
static esp_err_t sw_macsec_config_sa(esp_eth_macsec_driver_ctx_t *ctx,
                                      const esp_eth_macsec_sa_t *sa,
                                      esp_eth_macsec_direction_t dir)
{
    if (!ctx || atomic_load(&ctx->shutting_down) || !sa || !sa->sak || sa->an > 3 ||
        (dir != ESP_ETH_MACSEC_DIR_TX &&
         dir != ESP_ETH_MACSEC_DIR_RX)) {
        return ESP_ERR_INVALID_ARG;
    }
    size_t expected_sak_len = (ctx->cipher == ESP_ETH_MACSEC_CIPHER_GCM_AES_256) ? 32 : 16;
    if (sa->sak_len != expected_sak_len ||
        (sa->conf_offset != ESP_ETH_MACSEC_CONF_OFFSET_0 &&
         sa->conf_offset != ESP_ETH_MACSEC_CONF_OFFSET_30 &&
         sa->conf_offset != ESP_ETH_MACSEC_CONF_OFFSET_50 &&
         sa->conf_offset != ESP_ETH_MACSEC_CONF_OFFSET_NONE)) {
        return ESP_ERR_INVALID_ARG;
    }

    MACSEC_KEY_LOCK(ctx);

    /* AN identifies an SA only within one direction. TX and RX SA 0 are
     * independent objects and may intentionally use different SAKs. Reject
     * only a duplicate SA in the same direction, then allocate fresh storage
     * for the requested directional association. */
    if (((dir == ESP_ETH_MACSEC_DIR_TX) &&
         find_key_slot_by_direction_an_any_state(ctx, sa->an, ESP_ETH_MACSEC_DIR_TX) >= 0) ||
        ((dir == ESP_ETH_MACSEC_DIR_RX) &&
         find_key_slot_by_direction_an_any_state(ctx, sa->an, ESP_ETH_MACSEC_DIR_RX) >= 0)) {
        MACSEC_KEY_UNLOCK(ctx);
        return ESP_ERR_INVALID_STATE;
    }

    int slot_idx = get_available_key_slot_locked(ctx);
    if (slot_idx < 0) {
        MACSEC_KEY_UNLOCK(ctx);
        return ESP_ERR_INVALID_STATE;
    }

    esp_eth_macsec_key_t *key = &ctx->keys[slot_idx];

    /*
     * For non-XPN GCM-AES the nonce is SCI || PN; AN is authenticated but is
     * not part of the nonce. Never allow two live SAs anywhere in this SecY
     * to use the same SAK and SCI: TX and RX PN spaces are independent too,
     * so a cross-direction SCI collision would be just as unsafe as reuse
     * across ANs in one direction.
     */
    for (int i = 0; i < MACSEC_MAX_SA_SLOTS; i++) {
        if (i == slot_idx) {
            continue;
        }
        esp_eth_macsec_key_t *other = &ctx->keys[i];
        if (!other->valid || other->sak_len != sa->sak_len ||
            memcmp(other->sak_material, sa->sak, sa->sak_len) != 0) {
            continue;
        }
        bool tx_sci_in_use = atomic_load(&other->tx_an) != MACSEC_INVALID_AN &&
                             memcmp(other->tx_sci, sa->sci, MACSEC_SCI_LEN) == 0;
        bool rx_sci_in_use = atomic_load(&other->rx_an) != MACSEC_INVALID_AN &&
                             memcmp(other->rx_sci, sa->sci, MACSEC_SCI_LEN) == 0;
        if (tx_sci_in_use || rx_sci_in_use) {
            MACSEC_KEY_UNLOCK(ctx);
            return ESP_ERR_INVALID_STATE;
        }
    }

    if (((dir == ESP_ETH_MACSEC_DIR_TX) &&
         (atomic_load(&key->tx_deleting) || atomic_load(&key->tx_refcnt) != 0)) ||
        ((dir == ESP_ETH_MACSEC_DIR_RX) &&
         (atomic_load(&key->rx_deleting) || atomic_load(&key->rx_refcnt) != 0))) {
        /* A direction may have been disabled while a datapath user admitted
         * just before disable is still draining. Never rewrite its metadata
         * until that direction has no in-flight readers. */
        MACSEC_KEY_UNLOCK(ctx);
        return ESP_ERR_INVALID_STATE;
    }
    /* get_available_key_slot_locked() returns an empty or reclaimed slot. */
    if (key->valid) {
        MACSEC_KEY_UNLOCK(ctx);
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t err = install_key_to_slot(key, sa->sak, sa->sak_len);
    if (err != ESP_OK) {
        MACSEC_KEY_UNLOCK(ctx);
        return err;
    }
    key->valid = true;
    atomic_store(&key->state, MACSEC_SLOT_STAGED);

    /* Validate the requested directional transition before mutation. */
    if ((dir == ESP_ETH_MACSEC_DIR_TX) &&
        atomic_load(&key->tx_an) != MACSEC_INVALID_AN) {
        MACSEC_KEY_UNLOCK(ctx);
        return ESP_ERR_INVALID_STATE;
    }
    if ((dir == ESP_ETH_MACSEC_DIR_RX) &&
        atomic_load(&key->rx_an) != MACSEC_INVALID_AN) {
        MACSEC_KEY_UNLOCK(ctx);
        return ESP_ERR_INVALID_STATE;
    }

    uint32_t initial_pn = sa->initial_pn ? sa->initial_pn : 1;
    if (dir == ESP_ETH_MACSEC_DIR_TX) {
        uint32_t tx_initial_pn = initial_pn;
#if CONFIG_ETH_MACSEC_TEST_ENABLE
        /* The pre-install test override is one-shot: force only the first SA
         * near exhaustion, then let the replacement generation use its normal
         * configured PN rather than repeatedly exhausting every new SA. */
        uint32_t test_initial_pn = atomic_exchange(&s_initial_tx_pn, 1);
        if (test_initial_pn != 1) {
            tx_initial_pn = test_initial_pn;
        }
#endif
        memcpy(key->tx_sci, sa->sci, MACSEC_SCI_LEN);
        key->tx_conf_offset = sa->conf_offset;
        atomic_store(&key->tx_an, sa->an);
        atomic_store(&key->tx_next_pn, tx_initial_pn);
        atomic_store(&key->tx_enabled, false);
    }

    if (dir == ESP_ETH_MACSEC_DIR_RX) {
        memcpy(key->rx_sci, sa->sci, MACSEC_SCI_LEN);
        key->rx_conf_offset = sa->conf_offset;
        atomic_store(&key->rx_an, sa->an);
        key->rx_lowest_pn = initial_pn;
        key->rx_highest_pn = 0;
        key->rx_replay_bitmap = 0;
        atomic_store(&key->rx_enabled, false);
    }

    refresh_slot_state_locked(key);
    MACSEC_KEY_UNLOCK(ctx);
    MACSEC_LOGD(TAG, "SA created/staged: AN=%u dir=%u slot=%d", sa->an, dir, slot_idx);
    return ESP_OK;
}

static esp_err_t sw_macsec_set_sa_enabled(esp_eth_macsec_driver_ctx_t *ctx, uint8_t an,
                                          esp_eth_macsec_direction_t dir, bool enabled)
{
    ESP_RETURN_ON_FALSE(ctx && an <= 3, ESP_ERR_INVALID_ARG, TAG, "invalid SA");
    ESP_RETURN_ON_FALSE(dir == ESP_ETH_MACSEC_DIR_TX || dir == ESP_ETH_MACSEC_DIR_RX,
                        ESP_ERR_INVALID_ARG, TAG, "direction must be singular");
    ESP_RETURN_ON_FALSE(!atomic_load(&ctx->shutting_down), ESP_ERR_INVALID_STATE, TAG, "MACsec shutting down");

    MACSEC_KEY_LOCK(ctx);
    int slot_idx = find_key_slot_by_direction_an_any_state(ctx, an, dir);
    if (slot_idx < 0) {
        MACSEC_KEY_UNLOCK(ctx);
        return ESP_ERR_NOT_FOUND;
    }
    esp_eth_macsec_key_t *key = &ctx->keys[slot_idx];
    if (atomic_load(&key->state) == MACSEC_SLOT_RETIRED_PENDING_FREE ||
        (dir == ESP_ETH_MACSEC_DIR_TX && atomic_load(&key->tx_deleting)) ||
        (dir == ESP_ETH_MACSEC_DIR_RX && atomic_load(&key->rx_deleting))) {
        MACSEC_KEY_UNLOCK(ctx);
        return ESP_ERR_INVALID_STATE;
    }

    if (dir == ESP_ETH_MACSEC_DIR_TX) {
        if (enabled && atomic_load(&key->tx_next_pn) == 0) {
            MACSEC_KEY_UNLOCK(ctx);
            return ESP_ERR_INVALID_STATE;
        }
        atomic_store(&key->tx_enabled, enabled);
        if (enabled) {
            atomic_store(&ctx->active_key_slot, slot_idx);
        } else if (atomic_load(&ctx->active_key_slot) == slot_idx) {
            int fallback = find_enabled_tx_slot_locked(ctx, slot_idx);
            if (fallback >= 0) {
                atomic_store(&ctx->active_key_slot, fallback);
            }
        }
    } else {
        atomic_store(&key->rx_enabled, enabled);
    }
    refresh_slot_state_locked(key);
    MACSEC_KEY_UNLOCK(ctx);
    return ESP_OK;
}

static esp_err_t sw_macsec_delete_sa(esp_eth_macsec_driver_ctx_t *ctx, uint8_t an,
                                      esp_eth_macsec_direction_t dir)
{
    ESP_RETURN_ON_FALSE(ctx && an <= 3, ESP_ERR_INVALID_ARG, TAG, "invalid SA");
    ESP_RETURN_ON_FALSE(!atomic_load(&ctx->shutting_down), ESP_ERR_INVALID_STATE, TAG, "MACsec shutting down");
    ESP_RETURN_ON_FALSE(dir == ESP_ETH_MACSEC_DIR_TX || dir == ESP_ETH_MACSEC_DIR_RX,
                        ESP_ERR_INVALID_ARG, TAG, "direction must be singular");

    MACSEC_KEY_LOCK(ctx);
    int slot_idx = find_key_slot_by_direction_an_any_state(ctx, an, dir);
    if (slot_idx < 0) {
        MACSEC_KEY_UNLOCK(ctx);
        return ESP_ERR_NOT_FOUND;
    }
    esp_eth_macsec_key_t *key = &ctx->keys[slot_idx];

    if ((dir == ESP_ETH_MACSEC_DIR_TX && atomic_load(&key->tx_enabled)) ||
        (dir == ESP_ETH_MACSEC_DIR_RX && atomic_load(&key->rx_enabled)) ||
        (dir == ESP_ETH_MACSEC_DIR_TX && atomic_load(&key->tx_deleting)) ||
        (dir == ESP_ETH_MACSEC_DIR_RX && atomic_load(&key->rx_deleting))) {
        MACSEC_KEY_UNLOCK(ctx);
        return ESP_ERR_INVALID_STATE;
    }

    /* Disable happens before delete. Mark the direction as deleting while the
     * control lock is held, then drop the lock so admitted RX can finish its
     * replay-critical section. No new datapath admission can pass the
     * enabled/deleting recheck after this point. */
    if (dir == ESP_ETH_MACSEC_DIR_TX) {
        atomic_store(&key->tx_deleting, true);
    } else {
        atomic_store(&key->rx_deleting, true);
    }
    MACSEC_KEY_UNLOCK(ctx);

    _Atomic uint32_t *dir_refs = dir == ESP_ETH_MACSEC_DIR_TX ?
                                 &key->tx_refcnt : &key->rx_refcnt;
    while (atomic_load(dir_refs) != 0) {
        vTaskDelay(1);
    }

    MACSEC_KEY_LOCK(ctx);
    if (dir == ESP_ETH_MACSEC_DIR_TX) {
        if (atomic_load(&ctx->active_key_slot) == slot_idx) {
            int fallback = find_enabled_tx_slot_locked(ctx, slot_idx);
            if (fallback >= 0) {
                atomic_store(&ctx->active_key_slot, fallback);
            }
        }
        atomic_store(&key->tx_an, MACSEC_INVALID_AN);
        memset(key->tx_sci, 0, sizeof(key->tx_sci));
        key->tx_conf_offset = ESP_ETH_MACSEC_CONF_OFFSET_0;
        atomic_store(&key->tx_next_pn, 1);
        atomic_store(&key->tx_deleting, false);
    } else {
        atomic_store(&key->rx_an, MACSEC_INVALID_AN);
        memset(key->rx_sci, 0, sizeof(key->rx_sci));
        key->rx_conf_offset = ESP_ETH_MACSEC_CONF_OFFSET_0;
        key->rx_lowest_pn = 1;
        key->rx_highest_pn = 0;
        key->rx_replay_bitmap = 0;
        atomic_store(&key->rx_deleting, false);
    }
    refresh_slot_state_locked(key);
    bool retire = atomic_load(&key->state) == MACSEC_SLOT_RETIRED_PENDING_FREE;
    MACSEC_KEY_UNLOCK(ctx);

    if (retire) {
        while (atomic_load(&key->refcnt) != 0) {
            vTaskDelay(1);
        }
        MACSEC_KEY_LOCK(ctx);
        (void)try_reclaim_slot_locked(key);
        MACSEC_KEY_UNLOCK(ctx);
    }
    return ESP_OK;
}

static esp_err_t sw_macsec_get_sa_pn(esp_eth_macsec_driver_ctx_t *ctx, uint8_t an,
                                      esp_eth_macsec_direction_t dir, uint32_t *pn)
{
    ESP_RETURN_ON_FALSE(ctx && pn && an <= 3, ESP_ERR_INVALID_ARG, TAG, "invalid SA/PN");
    ESP_RETURN_ON_FALSE(dir == ESP_ETH_MACSEC_DIR_TX || dir == ESP_ETH_MACSEC_DIR_RX,
                        ESP_ERR_INVALID_ARG, TAG, "direction must be singular");
    ESP_RETURN_ON_FALSE(!atomic_load(&ctx->shutting_down), ESP_ERR_INVALID_STATE, TAG, "MACsec shutting down");
    MACSEC_KEY_LOCK(ctx);
    int slot_idx = find_key_slot_by_direction_an_any_state(ctx, an, dir);
    if (slot_idx < 0) {
        MACSEC_KEY_UNLOCK(ctx);
        return ESP_ERR_NOT_FOUND;
    }
    esp_eth_macsec_key_t *key = &ctx->keys[slot_idx];
    *pn = (dir == ESP_ETH_MACSEC_DIR_TX) ? atomic_load(&key->tx_next_pn) : key->rx_lowest_pn;
    MACSEC_KEY_UNLOCK(ctx);
    return ESP_OK;
}

static esp_err_t sw_macsec_set_sa_pn(esp_eth_macsec_driver_ctx_t *ctx, uint8_t an,
                                      esp_eth_macsec_direction_t dir, uint32_t pn)
{
    ESP_RETURN_ON_FALSE(ctx && pn != 0 && an <= 3, ESP_ERR_INVALID_ARG, TAG, "invalid SA/PN");
    ESP_RETURN_ON_FALSE(!atomic_load(&ctx->shutting_down), ESP_ERR_INVALID_STATE, TAG, "MACsec shutting down");
    if (dir == ESP_ETH_MACSEC_DIR_TX) {
        MACSEC_KEY_LOCK(ctx);
        int slot_idx = find_key_slot_by_direction_an_any_state(ctx, an, dir);
        if (slot_idx < 0) {
            MACSEC_KEY_UNLOCK(ctx);
            return ESP_ERR_NOT_FOUND;
        }
        esp_eth_macsec_key_t *key = &ctx->keys[slot_idx];
        uint32_t current = atomic_load(&key->tx_next_pn);
        if (current == 0) {
            MACSEC_KEY_UNLOCK(ctx);
            return ESP_ERR_INVALID_STATE;
        }
        while (pn > current && !atomic_compare_exchange_weak(&key->tx_next_pn, &current, pn)) {
            if (current == 0) {
                MACSEC_KEY_UNLOCK(ctx);
                return ESP_ERR_INVALID_STATE;
            }
        }
        MACSEC_KEY_UNLOCK(ctx);
        return pn < current ? ESP_ERR_INVALID_STATE : ESP_OK;
    }

    ESP_RETURN_ON_FALSE(dir == ESP_ETH_MACSEC_DIR_RX, ESP_ERR_INVALID_ARG, TAG, "invalid direction");
    MACSEC_KEY_LOCK(ctx);
    int slot_idx = find_key_slot_by_direction_an_any_state(ctx, an, dir);
    if (slot_idx < 0) {
        MACSEC_KEY_UNLOCK(ctx);
        return ESP_ERR_NOT_FOUND;
    }
    esp_eth_macsec_key_t *key = &ctx->keys[slot_idx];
    if (pn < key->rx_lowest_pn) {
        MACSEC_KEY_UNLOCK(ctx);
        return ESP_ERR_INVALID_STATE;
    }
    key->rx_lowest_pn = pn;
    MACSEC_KEY_UNLOCK(ctx);
    return ESP_OK;
}

static esp_err_t sw_macsec_set_replay_protect(esp_eth_macsec_driver_ctx_t *ctx,
                                               bool enable, uint32_t window)
{
    ESP_RETURN_ON_FALSE(ctx, ESP_ERR_INVALID_ARG, TAG, "null context");
    ESP_RETURN_ON_FALSE(!atomic_load(&ctx->shutting_down), ESP_ERR_INVALID_STATE, TAG, "MACsec shutting down");
    ESP_RETURN_ON_FALSE(window <= 63, ESP_ERR_NOT_SUPPORTED, TAG, "replay window > 63 not supported");

    MACSEC_KEY_LOCK(ctx);
    ctx->replay_protect = enable;
    ctx->replay_window = window;
    if (enable) {
        for (int i = 0; i < MACSEC_MAX_SA_SLOTS; i++) {
            esp_eth_macsec_key_t *key = &ctx->keys[i];
            if (atomic_load(&key->rx_an) == MACSEC_INVALID_AN || key->rx_highest_pn == 0) {
                continue;
            }
            uint32_t lowest = window == 0 ?
                              (key->rx_highest_pn == UINT32_MAX ? UINT32_MAX : key->rx_highest_pn + 1) :
                              (key->rx_highest_pn >= window ?
                               key->rx_highest_pn - window + 1 : 1);
            if (lowest > key->rx_lowest_pn) {
                key->rx_lowest_pn = lowest;
            }
        }
    }
    MACSEC_KEY_UNLOCK(ctx);
    return ESP_OK;
}

/**
 * Validate anti-replay state without mutating it. The caller holds key_lock.
 * Replay state is committed only after successful GCM authentication.
 */
static esp_err_t sw_macsec_replay_check_locked(esp_eth_macsec_driver_ctx_t *ctx,
                                                esp_eth_macsec_key_t *key,
                                                uint32_t pn)
{
    if (pn == 0 || pn < key->rx_lowest_pn) {
        macsec_stat_add(ctx, &ctx->stat_rx_replay_fail, 1);
        return ESP_ERR_INVALID_STATE;
    }
    if (!ctx->replay_protect || key->rx_highest_pn == 0 || pn > key->rx_highest_pn) {
        return ESP_OK;
    }

    uint32_t delta = key->rx_highest_pn - pn;
    if (ctx->replay_window == 0 || delta >= ctx->replay_window ||
        (key->rx_replay_bitmap & (UINT64_C(1) << delta))) {
        macsec_stat_add(ctx, &ctx->stat_rx_replay_fail, 1);
        return ESP_ERR_INVALID_STATE;
    }
    return ESP_OK;
}

static void sw_macsec_replay_commit_locked(esp_eth_macsec_driver_ctx_t *ctx,
                                            esp_eth_macsec_key_t *key,
                                            uint32_t pn)
{
    /* Always track authenticated PN history, even while enforcement is
     * disabled. This makes a later replay-protection enable conservative and
     * prevents packets accepted during the disabled interval from becoming
     * "new" again. The configured lowest-PN floor is advanced only while
     * replay protection is enabled. */
    if (key->rx_highest_pn == 0) {
        key->rx_highest_pn = pn;
        key->rx_replay_bitmap = UINT64_C(1);
    } else if (pn > key->rx_highest_pn) {
        uint32_t shift = pn - key->rx_highest_pn;
        key->rx_replay_bitmap = shift >= 64 ? UINT64_C(1) :
                                (key->rx_replay_bitmap << shift) | UINT64_C(1);
        key->rx_highest_pn = pn;
    } else {
        uint32_t delta = key->rx_highest_pn - pn;
        if (delta < 64) {
            key->rx_replay_bitmap |= UINT64_C(1) << delta;
        }
    }

    if (ctx->replay_protect) {
        uint32_t new_lowest;
        if (ctx->replay_window == 0) {
            new_lowest = pn == UINT32_MAX ? UINT32_MAX : pn + 1;
        } else if (key->rx_highest_pn >= ctx->replay_window) {
            new_lowest = key->rx_highest_pn - ctx->replay_window + 1;
        } else {
            new_lowest = 1;
        }
        if (new_lowest > key->rx_lowest_pn) {
            key->rx_lowest_pn = new_lowest;
        }
    }
}

static esp_err_t sw_macsec_take_tx_pn(esp_eth_macsec_key_t *key, uint32_t *pn)
{
    uint32_t current = atomic_load(&key->tx_next_pn);
    while (true) {
        if (current == 0) {
            MACSEC_LOGE(TAG, "TX SA PN exhausted, rekey required");
            return ESP_ERR_INVALID_STATE;
        }
        uint32_t next = current == UINT32_MAX ? 0 : current + 1;
        if (atomic_compare_exchange_weak(&key->tx_next_pn, &current, next)) {
            *pn = current;
            return ESP_OK;
        }
    }
}

/**
 * @brief In-place encryption with in-place (TX path)
 *
 * Uses memmove to shift user data to the encryption destination position,
 * then encrypts with input==output pointer for true in-place GCM.
 *
 * Buffer layout:
 *   Before: [32-byte headroom][DA|SA|user_data...]
 *                             ^frame
 *   After:  [DA|SA|SecTAG|encrypted_data...|ICV]
 *           ^out_frame (frame - 32)
 *
 * The key insight: By shifting user data to its final position FIRST,
 * we can use mbedtls GCM with input==output for true in-place encryption.
 *
 * Requires: CONFIG_LWIP_PBUF_LINK_ENCAPSULATION_HLEN >= 32
 */
static esp_err_t sw_macsec_encrypt(esp_eth_macsec_driver_ctx_t *ctx,
                                    uint8_t *frame, size_t frame_len,
                                    size_t *out_len)
{
    if (!ctx || !frame || !out_len || frame_len < ETH_HEADER_LEN) {
        return ESP_ERR_INVALID_ARG;
    }
    if (frame_len > SIZE_MAX - ESP_ETH_MACSEC_OVERHEAD) {
        return ESP_ERR_INVALID_SIZE;
    }
    *out_len = 0;

    esp_err_t ret_status = ESP_OK;
    esp_eth_macsec_key_t *key = NULL;

    /* User data: original EtherType + payload */
    size_t user_data_len = frame_len - MACSEC_DA_SA_LEN;

    /* Output frame starts 32 bytes before input (uses headroom) */
    uint8_t *out_frame = frame - MACSEC_HEADROOM_SHIFT;

    /* Debug log at entry to confirm we reached here */
    MACSEC_LOGD(TAG, "TX encrypt: frame=%p len=%zu out_frame=%p", frame, frame_len, out_frame);

    /* Get active key */
    key = acquire_active_tx_key(ctx, NULL);
    if (!key) {
        ret_status = ESP_ERR_INVALID_STATE;
        goto unlock;
    }

    /* Reserve the current PN. After 0xffffffff the next-PN state becomes
     * terminal zero, so the SAK can never reuse a nonce. */
    uint32_t pn = 0;
    if (sw_macsec_take_tx_pn(key, &pn) != ESP_OK) {
        ret_status = ESP_ERR_INVALID_STATE;
        goto unlock;
    }

    /* Build IV: SCI (8 bytes) + PN (4 bytes) */
    uint8_t iv[MACSEC_IV_LEN];
    build_macsec_iv(iv, key->tx_sci, pn);
    MACSEC_LOGD(TAG, "TX SCI: %02x:%02x:%02x:%02x:%02x:%02x port=%02x%02x",
                key->tx_sci[0], key->tx_sci[1], key->tx_sci[2], key->tx_sci[3],
                key->tx_sci[4], key->tx_sci[5], key->tx_sci[6], key->tx_sci[7]);

    /* Build SecTAG. Callers may request explicit SCI or use the compact
     * implicit-SCI form. */
    const bool include_sci = ctx->always_include_sci;
    const size_t sectag_size = MACSEC_SECTAG_SIZE + (include_sci ? MACSEC_SCI_LEN : 0);
    uint8_t sectag[MACSEC_SECTAG_SIZE + MACSEC_SCI_LEN] = {0};
    sectag[0] = (ESP_ETH_P_MACSEC >> 8) & 0xFF;
    sectag[1] = ESP_ETH_P_MACSEC & 0xFF;
    sectag[3] = (user_data_len < 48) ? (uint8_t)user_data_len : 0;
    sectag[4] = (pn >> 24) & 0xFF;
    sectag[5] = (pn >> 16) & 0xFF;
    sectag[6] = (pn >> 8) & 0xFF;
    sectag[7] = pn & 0xFF;
    if (include_sci) {
        memcpy(&sectag[8], key->tx_sci, MACSEC_SCI_LEN);
    }

    /* Confidentiality offset - handle CONF_OFFSET_NONE for Integrity Only */
    size_t conf_offset = key->tx_conf_offset;
    /* Explicitly check for 0xFF (255) which is ESP_ETH_MACSEC_CONF_OFFSET_NONE */
    if (conf_offset == 0xFF || conf_offset == ESP_ETH_MACSEC_CONF_OFFSET_NONE || conf_offset > user_data_len) {
        conf_offset = user_data_len;  /* Integrity Only: all data is cleartext */
        MACSEC_LOGD(TAG, "TX: Integrity Only mode (offset=%zu)", conf_offset);
    }
    size_t plaintext_portion = conf_offset;
    size_t encrypt_len = user_data_len - plaintext_portion;

    /* Set TCI based on whether we have data to encrypt */
    if (encrypt_len > 0) {
        sectag[2] = TCI_E | TCI_C | (include_sci ? TCI_SC : 0) |
                     (atomic_load(&key->tx_an) & MACSEC_AN_MASK);
    } else {
        sectag[2] = (include_sci ? TCI_SC : 0) |
                     (atomic_load(&key->tx_an) & MACSEC_AN_MASK);
    }

    /* Preserve the Ethernet addresses before shifting the payload backward:
     * the destination range overlaps frame[0..11]. */
    memcpy(out_frame, frame, MACSEC_DA_SA_LEN);

    uint8_t *dest_user_data = out_frame + MACSEC_DA_SA_LEN + sectag_size;
    uint8_t *src_user_data = frame + MACSEC_DA_SA_LEN;
    memmove(dest_user_data, src_user_data, user_data_len);

    /* The preserved DA/SA plus SecTAG form the beginning of the AAD. */
    memcpy(out_frame + MACSEC_DA_SA_LEN, sectag, sectag_size);

    /* Step 3: In-place AAD
     * The out_frame now contains: [DA][SA][SecTAG][Plaintext][Ciphertext_Space]
     * AAD = DA + SA + SecTAG + Plaintext
     */
    const uint8_t *aad = out_frame;
    size_t aad_len = MACSEC_DA_SA_LEN + sectag_size + plaintext_portion;

    /* Step 4: Compute ICV offset - tag goes directly here. */
    size_t icv_offset = MACSEC_DA_SA_LEN + sectag_size + user_data_len;
    uint8_t *tag_out = out_frame + icv_offset;

    /* Step 5: GCM encrypt TRUE IN-PLACE */
    esp_err_t ret;

    const uint8_t *gcm_input = dest_user_data + plaintext_portion;

    /* Note: input IS output for in-place encryption. The crypto abstraction
     * stages this operation when the selected backend forbids overlap. */
    ret = macsec_gcm_encrypt(key, iv, sizeof(iv), aad, aad_len,
                             gcm_input, encrypt_len,
                             (uint8_t*)gcm_input, tag_out, MACSEC_ICV_LEN);

    if (ret != ESP_OK) {
        MACSEC_LOGE(TAG, "GCM encrypt failed: %d", ret);
        ret_status = ret;
        goto unlock;
    }

    /* ICV is already at the right position (tag_out), no memcpy needed */
    *out_len = icv_offset + MACSEC_ICV_LEN;

    /* Debug output */
    MACSEC_LOGD(TAG, "TX encrypted: pn=%lu len=%zu->%zu", (unsigned long)pn, frame_len, *out_len);

    MACSEC_LOGV(TAG, "TX crypto: aad_len=%zu iv_len=%u icv_len=%u",
                aad_len, (unsigned)MACSEC_IV_LEN, (unsigned)MACSEC_ICV_LEN);

    /* Update stats */
    macsec_stat_add(ctx, &ctx->stat_tx_protected, 1);
    macsec_stat_add(ctx, &ctx->stat_tx_bytes, frame_len);

unlock:
    release_tx_key_slot(key);
    return ret_status;
}

/**
 * @brief In-place decryption (RX path, in-place)
 *
 * Decrypts the frame in-place. The plaintext (DA+SA+EtherType+Payload)
 * overwrites the SecTAG area. Output is shorter than input.
 */
static esp_err_t sw_macsec_decrypt(esp_eth_macsec_driver_ctx_t *ctx,
                                    uint8_t *frame, size_t frame_len,
                                    size_t *out_len)
{
    if (!ctx || !frame || !out_len) {
        return ESP_ERR_INVALID_ARG;
    }
    *out_len = 0;

    esp_err_t ret_status = ESP_OK;
    esp_eth_macsec_key_t *key = NULL;
    int used_slot = -1;
    bool replay_lock_held = false;

    MACSEC_LOGV(TAG, "RX decrypt: frame=%p len=%zu", frame, frame_len);

    /* The standalone SecY contract always receives frames without FCS.
     * Driver-specific FCS handling belongs below this transform. */
    size_t effective_frame_len = frame_len;

    /* Minimum frame: DA(6) + SA(6) + EtherType(2) + SecTAG(6) + ICV(16) = 36 */
    if (effective_frame_len < MACSEC_MIN_FRAME_LEN) {
        MACSEC_LOGW(TAG, "Frame too short for MACsec: %zu", effective_frame_len);
        return ESP_ERR_INVALID_ARG;
    }

    /* Parse SecTAG */
    uint16_t ethertype = (frame[12] << 8) | frame[13];
    if (ethertype != ESP_ETH_P_MACSEC) {
        MACSEC_LOGW(TAG, "Not a MACsec frame: ethertype=0x%04x", ethertype);
        return ESP_ERR_INVALID_ARG;
    }

    uint8_t tci = frame[14];
    bool has_sci = (tci & TCI_SC) != 0;
    size_t sectag_len = has_sci ? ETH_HEADER_LEN : MACSEC_SECTAG_WITHOUT_SCI;  /* SecTAG: TCI(1)+SL(1)+PN(4)+[SCI(8)] */
    size_t data_start = MACSEC_DA_SA_LEN + 2 + sectag_len;  /* DA+SA + EtherType + SecTAG */
    size_t short_frame_len = 0;
    if (validate_macsec_sectag(frame, effective_frame_len, data_start, &short_frame_len) != ESP_OK) {
        MACSEC_LOGW(TAG, "Invalid MACsec SecTAG");
        return ESP_ERR_INVALID_ARG;
    }
    if (short_frame_len != 0) {
        effective_frame_len = short_frame_len;
    }

    /* Extract AN from TCI byte (bits 0-1) for key rotation lookup */
    uint8_t rx_an = tci & MACSEC_AN_MASK;

    /* Extract PN from SecTAG (for IV construction - replay protection done by caller) */
    uint32_t pn = ((uint32_t)frame[16] << 24) |
                  ((uint32_t)frame[17] << 16) |
                  ((uint32_t)frame[18] << 8)  |
                  (uint32_t)frame[19];

    key = acquire_rx_key_by_an(ctx, rx_an, &used_slot);
    if (!key) {
        MACSEC_LOGW(TAG, "No valid key for decryption (AN=%u)", rx_an);
        macsec_stat_add(ctx, &ctx->stat_rx_integrity_fail, 1);
        ret_status = ESP_ERR_INVALID_STATE;
        goto unlock;
    }

    if (has_sci && memcmp(frame + 20, key->rx_sci, MACSEC_SCI_LEN) != 0) {
        MACSEC_LOGW(TAG, "RX SCI does not match configured SA (AN=%u)", rx_an);
        macsec_stat_add(ctx, &ctx->stat_rx_integrity_fail, 1);
        ret_status = ESP_ERR_INVALID_STATE;
        goto unlock;
    }

    MACSEC_KEY_LOCK(ctx);
    replay_lock_held = true;
    if (sw_macsec_replay_check_locked(ctx, key, pn) != ESP_OK) {
        ret_status = ESP_ERR_INVALID_STATE;
        goto unlock;
    }

    /* Build IV */
    uint8_t iv[MACSEC_IV_LEN];
    if (has_sci) {
        /* Explicit SCI in packet (offset 20, after TCI/SL/PN) */
        /* IV = Packet SCI || Packet PN */
        build_macsec_iv(iv, &frame[20], pn);
    } else {
        /* Implicit SCI - use configured RX SCI */
        /* IV = Configured SCI || Packet PN */
        build_macsec_iv(iv, key->rx_sci, pn);
    }

    MACSEC_LOGV(TAG, "RX IV length=%u", (unsigned)MACSEC_IV_LEN);

    /* Calculate ciphertext and ICV locations */
    if (effective_frame_len < data_start + MACSEC_ICV_LEN) {
        MACSEC_LOGW(TAG, "Frame too short: %zu < %zu", effective_frame_len, data_start + MACSEC_ICV_LEN);
        ret_status = ESP_ERR_INVALID_ARG;
        goto unlock;
    }

    /* Total user data after SecTAG (before ICV) */
    size_t total_user_data = effective_frame_len - data_start - MACSEC_ICV_LEN;
    if (short_frame_len == 0 && total_user_data < 48) {
        MACSEC_LOGW(TAG, "MACsec non-short frame has only %zu bytes of secure data", total_user_data);
        ret_status = ESP_ERR_INVALID_ARG;
        goto unlock;
    }

    /* Check encryption/change-text bits against the configured SA mode. */
    bool is_encrypted = (tci & TCI_E) != 0;
    bool changed_text = (tci & TCI_C) != 0;
    size_t configured_offset = key->rx_conf_offset;
    bool expect_encryption = configured_offset != ESP_ETH_MACSEC_CONF_OFFSET_NONE &&
                             total_user_data > configured_offset;
    if (is_encrypted != expect_encryption ||
        changed_text != expect_encryption) {
        MACSEC_LOGW(TAG, "RX confidentiality policy mismatch: E=%d C=%d expected=%d",
                    is_encrypted, changed_text, expect_encryption);
        macsec_stat_add(ctx, &ctx->stat_rx_integrity_fail, 1);
        ret_status = ESP_ERR_INVALID_STATE;
        goto unlock;
    }

    /* IEEE 802.1AE Confidentiality Offset */
    size_t conf_offset = key->rx_conf_offset;
    if (conf_offset > total_user_data) {
        conf_offset = total_user_data;  /* Cap at available data */
    }

    /* If E bit is clear, there is no confidentiality (Integrity Only) */
    size_t plaintext_portion = is_encrypted ? conf_offset : total_user_data;
    size_t ciphertext_len = total_user_data - plaintext_portion;

    MACSEC_LOGV(TAG, "RX: total_user=%zu conf_offset=%zu is_encrypted=%d plaintext_portion=%zu",
                total_user_data, conf_offset, is_encrypted, plaintext_portion);

    /* Zero-copy AAD: The RX frame already contains [DA][SA][SecTAG][Plaintext][Ciphertext]
     * AAD includes DA, SA, SecTAG, and Plaintext portion.
     * We can point directly to the frame buffer. */
    const uint8_t *aad = frame;
    /* EtherType (2) + SecTAG Len */
    size_t sectag_full_len = 2 + sectag_len;
    size_t aad_len = MACSEC_DA_SA_LEN + sectag_full_len + plaintext_portion;

    MACSEC_LOGV(TAG, "Frame SecTAG length=%zu", sectag_full_len);

    /* Ciphertext follows AAD */
    /* Note: data_start is relative to frame (12 + sectag_full_len).
     * aad_len = 12 + sectag_full_len + plaintext_portion.
     * So frame + aad_len points exactly to ciphertext start. */
    const uint8_t *ciphertext = frame + aad_len;
    const uint8_t *tag = frame + effective_frame_len - MACSEC_ICV_LEN;

    MACSEC_LOGV(TAG, "GCM decrypt params: ciphertext_len=%zu aad_len=%zu", ciphertext_len, aad_len);

    /* Decrypt / Verify in-place
     * If encrypted, we overwrite ciphertext with plaintext (in same location).
     * If integrity only, ciphertext_len is 0, we just verify tag.
     * Note: We pass 'ciphertext' as output buffer for in-place operation.
     * We MUST process GCM before modifying the buffer (shifting SecTAG out),
     * because buffer contains our AAD!
     */
    esp_err_t ret = ESP_OK;

    /* Ensure input pointer is valid even if len is 0 to avoid mbedtls checks */
    const uint8_t *gcm_input = (ciphertext_len > 0) ? ciphertext : (const uint8_t*)"";
    uint8_t *gcm_output = (uint8_t *)ciphertext; /* Cast away const for in-place write */

    ret = macsec_gcm_decrypt(key, iv, sizeof(iv), aad, aad_len,
                              gcm_input, ciphertext_len,
                              tag, MACSEC_ICV_LEN,
                              gcm_output);


    if (ret != ESP_OK) {
        /* AEAD backends do not all guarantee unchanged output after an
         * authentication failure. This is an in-place API, so erase the
         * region that could otherwise contain unauthenticated plaintext. */
        if (ciphertext_len > 0) {
            mbedtls_platform_zeroize(gcm_output, ciphertext_len);
        }
        MACSEC_LOGW(TAG, "GCM auth decrypt failed: %d (pn=%lu)", ret, (unsigned long)pn);
        /* Packet contents can include cleartext in integrity-only/offset modes.
         * Keep failure diagnostics metadata-only at every log level. */
        MACSEC_LOGV(TAG, "GCM decrypt failure: frame_len=%zu effective=%zu data_start=%zu",
                    frame_len, effective_frame_len, data_start);
        MACSEC_LOGV(TAG, "tci=0x%02x has_sci=%d rx_an=%u sectag_len=%zu encrypted=%d",
                    tci, has_sci, rx_an, sectag_len, is_encrypted);
        MACSEC_LOGV(TAG, "conf_offset=%zu total_user=%zu cipher_len=%zu plain=%zu",
                    conf_offset, total_user_data, ciphertext_len, plaintext_portion);
        MACSEC_LOGV(TAG, "GCM failure metadata: iv_len=%u aad_len=%zu icv_len=%u",
                    (unsigned)MACSEC_IV_LEN, aad_len, (unsigned)MACSEC_ICV_LEN);
        if (ret == ESP_ERR_INVALID_CRC) {
            macsec_stat_add(ctx, &ctx->stat_rx_integrity_fail, 1);
        }
        ret_status = ret;
        goto unlock;
    }

    sw_macsec_replay_commit_locked(ctx, key, pn);

    /* Decryption success! Now we remove SecTAG by shifting payload.
     * Destination: frame + 12 (DA+SA)
     * Source: frame + data_start (which now contains full plaintext)
     * Length: total_user_data
     */
    uint8_t *dest_payload = frame + MACSEC_DA_SA_LEN;
    const uint8_t *src_payload = frame + data_start;

    if (total_user_data > 0) {
        memmove(dest_payload, src_payload, total_user_data);
    }

    /* SA retirement is controlled only by explicit disable/delete calls. */

    /* DA+SA are already in place at frame[0..11] */
    /* Plaintext (original EtherType + payload) is now at frame[12..] */
    *out_len = MACSEC_DA_SA_LEN + total_user_data;

    /* Update stats */
    macsec_stat_add(ctx, &ctx->stat_rx_validated, 1);
    macsec_stat_add(ctx, &ctx->stat_rx_bytes, *out_len);

    MACSEC_LOGD(TAG, "RX decrypted (in-place): pn=%lu out_len=%zu", (unsigned long)pn, *out_len);

unlock:
    if (replay_lock_held) {
        MACSEC_KEY_UNLOCK(ctx);
    }
    release_rx_key_slot(key);
    return ret_status;
}

static esp_err_t sw_macsec_encrypt_copy(esp_eth_macsec_driver_ctx_t *ctx,
                                         const uint8_t *frame, size_t frame_len,
                                         uint8_t *out_frame, size_t *out_len)
{
    if (!ctx || !frame || !out_frame || !out_len || frame_len < ETH_HEADER_LEN) {
        return ESP_ERR_INVALID_ARG;
    }
    if (frame_len > SIZE_MAX - ESP_ETH_MACSEC_OVERHEAD) {
        return ESP_ERR_INVALID_SIZE;
    }
    if (macsec_ranges_overlap(frame, frame_len, out_frame,
                              frame_len + ESP_ETH_MACSEC_OVERHEAD)) {
        return ESP_ERR_INVALID_ARG;
    }
    *out_len = 0;

    esp_err_t ret_status = ESP_OK;
    size_t out_idx = 0;
    esp_eth_macsec_key_t *key = NULL;

    /* Copy DA and SA */
    memcpy(out_frame, frame, MACSEC_DA_SA_LEN);
    out_idx = MACSEC_DA_SA_LEN;

    /* MACsec Ethertype */
    out_frame[out_idx++] = (ESP_ETH_P_MACSEC >> 8) & 0xFF;
    out_frame[out_idx++] = ESP_ETH_P_MACSEC & 0xFF;

    /* Get active key */
    key = acquire_active_tx_key(ctx, NULL);
    if (!key) {
        ret_status = ESP_ERR_INVALID_STATE;
        goto unlock;
    }

    /* SecTAG (6 bytes, no SCI - TCI_SC not set) */
    /* TCI construction deferred until encrypt_len is known */
    size_t tci_idx = out_idx++;
    size_t sl_idx = out_idx++;

    /* Packet Number */
    uint32_t pn = 0;
    if (sw_macsec_take_tx_pn(key, &pn) != ESP_OK) {
        ret_status = ESP_ERR_INVALID_STATE;
        goto unlock;
    }
    out_frame[out_idx++] = (pn >> 24) & 0xFF;
    out_frame[out_idx++] = (pn >> 16) & 0xFF;
    out_frame[out_idx++] = (pn >> 8) & 0xFF;
    out_frame[out_idx++] = pn & 0xFF;
    const bool include_sci = ctx->always_include_sci;
    if (include_sci) {
        memcpy(out_frame + out_idx, key->tx_sci, MACSEC_SCI_LEN);
        out_idx += MACSEC_SCI_LEN;
    }

    /* Build IV: SCI (8 bytes) + PN (4 bytes) */
    uint8_t iv[MACSEC_IV_LEN];
    build_macsec_iv(iv, key->tx_sci, pn);

    /* User data: original EtherType + payload */
    size_t user_data_len = frame_len - MACSEC_DA_SA_LEN;
    out_frame[sl_idx] = (user_data_len < 48) ? (uint8_t)user_data_len : 0;

    /* IEEE 802.1AE Confidentiality Offset - handle CONF_OFFSET_NONE for Integrity Only */
    size_t conf_offset = key->tx_conf_offset;
    /* Explicitly check for 0xFF (255) which is ESP_ETH_MACSEC_CONF_OFFSET_NONE */
    if (conf_offset == 0xFF || conf_offset == ESP_ETH_MACSEC_CONF_OFFSET_NONE || conf_offset > user_data_len) {
        conf_offset = user_data_len;  /* Integrity Only: all data is cleartext */
        MACSEC_LOGD(TAG, "TX Copy: Integrity Only mode (offset=%zu)", conf_offset);
    }
    size_t plaintext_portion = conf_offset;
    size_t encrypt_len = user_data_len - plaintext_portion;

    /* Set TCI based on whether we have data to encrypt */
    if (encrypt_len > 0) {
        out_frame[tci_idx] = TCI_E | TCI_C | (include_sci ? TCI_SC : 0) |
                              (atomic_load(&key->tx_an) & MACSEC_AN_MASK);
    } else {
        out_frame[tci_idx] = (include_sci ? TCI_SC : 0) |
                              (atomic_load(&key->tx_an) & MACSEC_AN_MASK);
    }

    /* Copy plaintext portion to output frame NOW so we can use it for In-place AAD */
    uint8_t *dest = out_frame + out_idx;
    if (plaintext_portion > 0) {
        memcpy(dest, frame + MACSEC_DA_SA_LEN, plaintext_portion);
    }

    /* In-place AAD: DA + SA + SecTAG + Plaintext
     * The out_frame now contains: [DA][SA][SecTAG][Plaintext]...
     */
    const uint8_t *aad = out_frame;
    size_t aad_len = out_idx + plaintext_portion;

    /* Debug log for AAD calculation */
    MACSEC_LOGV(TAG, "TX Copy AAD: len=%zu plain=%zu", aad_len, plaintext_portion);

    /* Compute ICV offset BEFORE encryption - tag goes directly here.
     * This avoids extra memcpy in both PSA and mbedTLS paths. */
    size_t icv_offset = out_idx + user_data_len;
    uint8_t *tag_out = out_frame + icv_offset;

    /* Encrypt remaining data */
    const uint8_t *src_encrypted = frame + MACSEC_DA_SA_LEN + plaintext_portion;
    uint8_t *ciphertext = dest + plaintext_portion;

    esp_err_t ret = ESP_OK;
    if (encrypt_len > 0) {
        ret = macsec_gcm_encrypt(key, iv, sizeof(iv), aad, aad_len,
                                  src_encrypted, encrypt_len,
                                  ciphertext, tag_out, MACSEC_ICV_LEN);
    } else {
        /* No data to encrypt, just compute tag over AAD */
        ret = macsec_gcm_encrypt(key, iv, sizeof(iv), aad, aad_len,
                                  NULL, 0, NULL, tag_out, MACSEC_ICV_LEN);
    }

    if (ret != ESP_OK) {
        MACSEC_LOGE(TAG, "GCM encrypt failed: %d", ret);
        ret_status = ret;
        goto unlock;
    }

    /* ICV is already at the right position (tag_out), no memcpy needed */
    *out_len = icv_offset + MACSEC_ICV_LEN;

    /* Update stats */
    macsec_stat_add(ctx, &ctx->stat_tx_protected, 1);
    macsec_stat_add(ctx, &ctx->stat_tx_bytes, frame_len);

    MACSEC_LOGD(TAG, "TX encrypted: pn=%lu out_len=%zu conf_offset=%zu", (unsigned long)pn, *out_len, conf_offset);

unlock:
    release_tx_key_slot(key);
    return ret_status;
}

static esp_err_t sw_macsec_decrypt_copy(esp_eth_macsec_driver_ctx_t *ctx,
                                         const uint8_t *frame, size_t frame_len,
                                         uint8_t *out_frame, size_t *out_len)
{
    if (!ctx || !frame || !out_frame || !out_len) {
        return ESP_ERR_INVALID_ARG;
    }
    *out_len = 0;

    /* The standalone SecY contract always receives frames without FCS.
     * Driver-specific FCS handling belongs below this transform. */
    size_t effective_frame_len = frame_len;
    if (effective_frame_len < MACSEC_MIN_FRAME_LEN) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t ret_status = ESP_OK;
    esp_eth_macsec_key_t *key = NULL;
    int used_slot = -1;
    bool replay_lock_held = false;

    /* Check ethertype */
    uint16_t ethertype = ((uint16_t)frame[12] << 8) | frame[13];
    if (ethertype != ESP_ETH_P_MACSEC) {
        return ESP_ERR_INVALID_ARG;
    }

    /* Parse SecTAG */
    uint8_t tci_an = frame[14];
    bool sci_present = (tci_an & TCI_SC) != 0;  /* TCI_SC = 0x20 */

    size_t sectag_len = sci_present ? (6 + 8) : 6;  /* 6 bytes + optional 8-byte SCI */
    size_t data_start = ETH_HEADER_LEN + sectag_len;
    size_t short_frame_len = 0;
    if (validate_macsec_sectag(frame, effective_frame_len, data_start, &short_frame_len) != ESP_OK) {
        MACSEC_LOGW(TAG, "Invalid MACsec SecTAG");
        return ESP_ERR_INVALID_ARG;
    }

    /* The output is DA/SA plus the secure data, so its size is known once the
     * SecTAG is parsed. Reject overlapping buffers before touching any SA state. */
    size_t protected_len = short_frame_len != 0 ? short_frame_len : effective_frame_len;
    size_t out_max = protected_len >= data_start + MACSEC_ICV_LEN ?
                     MACSEC_DA_SA_LEN + protected_len - data_start - MACSEC_ICV_LEN : 0;
    if (macsec_ranges_overlap(frame, frame_len, out_frame, out_max)) {
        MACSEC_LOGW(TAG, "copy buffers overlap");
        return ESP_ERR_INVALID_ARG;
    }

    MACSEC_LOGV(TAG, "RX: TCI=0x%02x SCI_present=%d frame_len=%zu", tci_an, sci_present, frame_len);

    /* Extract AN from TCI byte (bits 0-1) for key rotation lookup */
    uint8_t rx_an = tci_an & MACSEC_AN_MASK;

    /* Extract PN from SecTAG (for IV construction) */
    uint32_t pn = ((uint32_t)frame[16] << 24) | ((uint32_t)frame[17] << 16) |
                  ((uint32_t)frame[18] << 8) | frame[19];

    key = acquire_rx_key_by_an(ctx, rx_an, &used_slot);
    if (!key) {
        MACSEC_LOGW(TAG, "No valid key for decryption (AN=%u)", rx_an);
        macsec_stat_add(ctx, &ctx->stat_rx_integrity_fail, 1);
        ret_status = ESP_ERR_INVALID_STATE;
        goto unlock;
    }

    if (sci_present && memcmp(frame + 20, key->rx_sci, MACSEC_SCI_LEN) != 0) {
        MACSEC_LOGW(TAG, "RX SCI does not match configured SA (AN=%u)", rx_an);
        macsec_stat_add(ctx, &ctx->stat_rx_integrity_fail, 1);
        ret_status = ESP_ERR_INVALID_STATE;
        goto unlock;
    }

    MACSEC_KEY_LOCK(ctx);
    replay_lock_held = true;
    if (sw_macsec_replay_check_locked(ctx, key, pn) != ESP_OK) {
        ret_status = ESP_ERR_INVALID_STATE;
        goto unlock;
    }

    /* Build IV: SCI (8 bytes) + PN (4 bytes) */
    uint8_t iv[MACSEC_IV_LEN];
    if (sci_present) {
        /* Explicit SCI is in frame at offset 20-27 */
        /* IV = Packet SCI || Packet PN */
        build_macsec_iv(iv, frame + 20, pn);
    } else {
        /* Implicit SCI - use the SCI configured on this RX SA. */
        /* IV = Configured SCI || Packet PN */
        build_macsec_iv(iv, key->rx_sci, pn);
    }

    /* AAD is the contiguous frame prefix through the cleartext portion.
     * Do not copy it into a fixed-size buffer: integrity-only mode authenticates
     * the complete MSDU, which can be close to the Ethernet MTU. */

    /* --- Decryption --- */

    /* SL may locate the ICV before minimum-frame Ethernet padding. */
    if (short_frame_len != 0) {
        effective_frame_len = short_frame_len;
    }

    /* Calculate ciphertext and ICV locations */
    if (effective_frame_len < data_start + MACSEC_ICV_LEN) {
        MACSEC_LOGW(TAG, "Frame too short for MACsec: %zu", effective_frame_len);
        ret_status = ESP_ERR_INVALID_ARG;
        goto unlock;
    }

    /* Total user data after SecTAG (before ICV) */
    size_t total_user_data = effective_frame_len - data_start - MACSEC_ICV_LEN;
    if (short_frame_len == 0 && total_user_data < 48) {
        MACSEC_LOGW(TAG, "MACsec non-short frame has only %zu bytes of secure data", total_user_data);
        ret_status = ESP_ERR_INVALID_ARG;
        goto unlock;
    }

    /* Enforce the same negotiated confidentiality policy as the in-place
     * production RX path. */
    bool is_encrypted = (tci_an & TCI_E) != 0;
    bool changed_text = (tci_an & TCI_C) != 0;
    size_t configured_offset = key->rx_conf_offset;
    bool expect_encryption = configured_offset != ESP_ETH_MACSEC_CONF_OFFSET_NONE &&
                             total_user_data > configured_offset;
    if (is_encrypted != expect_encryption ||
        changed_text != expect_encryption) {
        MACSEC_LOGW(TAG, "RX confidentiality policy mismatch: E=%d C=%d expected=%d",
                    is_encrypted, changed_text, expect_encryption);
        macsec_stat_add(ctx, &ctx->stat_rx_integrity_fail, 1);
        ret_status = ESP_ERR_INVALID_STATE;
        goto unlock;
    }

    /* IEEE 802.1AE Confidentiality Offset */
    size_t conf_offset = key->rx_conf_offset;
    if (conf_offset > total_user_data) {
        conf_offset = total_user_data;
    }

    /* If E bit is clear, there is no confidentiality (Integrity Only) */
    size_t plaintext_portion = is_encrypted ? conf_offset : total_user_data;
    size_t ciphertext_len = total_user_data - plaintext_portion;

    const uint8_t *aad = frame;
    size_t aad_len = data_start + plaintext_portion;

    const uint8_t *ciphertext = frame + data_start + plaintext_portion;
    const uint8_t *tag = frame + effective_frame_len - MACSEC_ICV_LEN;

    /* Keep unauthenticated cleartext out of the caller's output. The
     * ciphertext plaintext may be produced directly into its final position,
     * but DA/SA and the clear confidentiality-offset portion are published
     * only after the ICV has been verified. */
    uint8_t *plaintext = out_frame + MACSEC_DA_SA_LEN;

    MACSEC_LOGV(TAG, "RX decrypt: frame_len=%zu effective=%zu total_user=%zu cipher_len=%zu conf_offset=%zu is_encrypted=%d aad_len=%zu",
               frame_len, effective_frame_len, total_user_data, ciphertext_len,
               conf_offset, is_encrypted, aad_len);

    /* Decrypt ciphertext portion into output after plaintext portion */
    esp_err_t ret = ESP_OK;
    if (ciphertext_len > 0) {
        ret = macsec_gcm_decrypt(key, iv, sizeof(iv), aad, aad_len,
                                  ciphertext, ciphertext_len,
                                  tag, MACSEC_ICV_LEN,
                                  plaintext + plaintext_portion);
    } else {
        /* No ciphertext: still pass valid pointers because crypto backends may
         * validate pointer arguments even when the data length is zero. */
        const uint8_t *empty_in = frame + data_start + plaintext_portion;
        uint8_t *empty_out = plaintext + plaintext_portion;
        ret = macsec_gcm_decrypt(key, iv, sizeof(iv), aad, aad_len,
                                  empty_in, 0, tag, MACSEC_ICV_LEN, empty_out);
    }


    if (ret != ESP_OK) {
        /* Some AEAD backends do not promise useful output on authentication
         * failure. Never leave possibly unauthenticated decrypted bytes in
         * the caller's output buffer. */
        if (ciphertext_len > 0) {
            mbedtls_platform_zeroize(plaintext + plaintext_portion, ciphertext_len);
        }
        MACSEC_LOGW(TAG, "GCM auth/decrypt failed: %d (pn=%lu, cipher_len=%zu)",
                 ret, (unsigned long)pn, ciphertext_len);
        if (ret == ESP_ERR_INVALID_CRC) {
            macsec_stat_add(ctx, &ctx->stat_rx_integrity_fail, 1);
        }
        ret_status = ret;
        goto unlock;
    }

    /* Authentication succeeded. It is now safe to publish the clear fields
     * and clear confidentiality-offset bytes into the caller's output. */
    memcpy(out_frame, frame, MACSEC_DA_SA_LEN);
    if (plaintext_portion > 0) {
        memcpy(plaintext, frame + data_start, plaintext_portion);
    }

    sw_macsec_replay_commit_locked(ctx, key, pn);

    MACSEC_LOGD(TAG, "Decrypt used_slot=%d, AN=%u", used_slot, rx_an);

    /* SA retirement is controlled only by explicit disable/delete calls. */
    *out_len = MACSEC_DA_SA_LEN + total_user_data;

    /* Update stats */
    macsec_stat_add(ctx, &ctx->stat_rx_validated, 1);
    macsec_stat_add(ctx, &ctx->stat_rx_bytes, *out_len);

    MACSEC_LOGD(TAG, "RX decrypted: pn=%lu out_len=%zu", (unsigned long)pn, *out_len);

unlock:
    if (replay_lock_held) {
        MACSEC_KEY_UNLOCK(ctx);
    }
    release_rx_key_slot(key);
    return ret_status;
}

static esp_err_t sw_macsec_get_stats(esp_eth_macsec_driver_ctx_t *ctx,
                                      esp_eth_macsec_stats_t *stats)
{
    ESP_RETURN_ON_FALSE(ctx && stats && ctx->stats_lock,
                        ESP_ERR_INVALID_ARG, TAG, "null args");
    xSemaphoreTake(ctx->stats_lock, portMAX_DELAY);
    stats->tx_protected = ctx->stat_tx_protected;
    stats->tx_bytes = ctx->stat_tx_bytes;
    stats->rx_validated = ctx->stat_rx_validated;
    stats->rx_bytes = ctx->stat_rx_bytes;
    stats->rx_integrity_fail = ctx->stat_rx_integrity_fail;
    stats->rx_replay_fail = ctx->stat_rx_replay_fail;
    xSemaphoreGive(ctx->stats_lock);
    return ESP_OK;
}

/* Software driver instance */
static const esp_eth_macsec_driver_t s_sw_driver = {
    .type = ESP_ETH_MACSEC_DRIVER_SW,
    .name = "SW",
    .ops = {
        .init = sw_macsec_init,
        .deinit = sw_macsec_deinit,
        .config_sa = sw_macsec_config_sa,
        .set_sa_enabled = sw_macsec_set_sa_enabled,
        .delete_sa = sw_macsec_delete_sa,
        .get_sa_pn = sw_macsec_get_sa_pn,
        .set_sa_pn = sw_macsec_set_sa_pn,
        .set_replay_protect = sw_macsec_set_replay_protect,
        .encrypt = sw_macsec_encrypt,
        .decrypt = sw_macsec_decrypt,
        .encrypt_copy = sw_macsec_encrypt_copy,
        .decrypt_copy = sw_macsec_decrypt_copy,
        .get_stats = sw_macsec_get_stats,
    },
};

/*****************************************************************************
 * Internal SecY API
 ****************************************************************************/

const esp_eth_macsec_driver_t *esp_eth_macsec_get_sw_driver(void)
{
    return &s_sw_driver;
}

static const esp_eth_macsec_driver_t *get_active_driver(void)
{
    return esp_eth_macsec_get_sw_driver();
}

esp_err_t esp_eth_macsec_init(const esp_eth_macsec_config_t *config,
                               esp_eth_macsec_ctx_t **out_ctx)
{
    ESP_RETURN_ON_FALSE(config, ESP_ERR_INVALID_ARG, TAG, "config is null");
    ESP_RETURN_ON_FALSE(out_ctx, ESP_ERR_INVALID_ARG, TAG, "out_ctx is null");
    *out_ctx = NULL;

    const esp_eth_macsec_driver_t *driver = get_active_driver();
    MACSEC_LOGI(TAG, "MACsec init with driver: %s", driver->name);

    esp_eth_macsec_driver_ctx_t *new_ctx = NULL;
    esp_err_t ret = driver->ops.init(config->cipher, &new_ctx);
    ESP_RETURN_ON_ERROR(ret, TAG, "driver init failed");

    /* Assign driver instance and internal policy to context. */
    new_ctx->driver = driver;
    new_ctx->always_include_sci = config->always_include_sci;

    /* Apply config */
    ESP_GOTO_ON_FALSE(driver->ops.set_replay_protect != NULL,
                      ESP_ERR_NOT_SUPPORTED, err_deinit, TAG,
                      "replay protection policy unsupported");
    ret = driver->ops.set_replay_protect(new_ctx, config->replay_protect,
                                          config->replay_window);
    ESP_GOTO_ON_ERROR(ret, err_deinit, TAG, "set replay protection failed");

    *out_ctx = (esp_eth_macsec_ctx_t *)new_ctx;
    return ESP_OK;

err_deinit:
    if (driver->ops.deinit) {
        (void)driver->ops.deinit(new_ctx);
    }
    return ret;
}

esp_err_t esp_eth_macsec_deinit(esp_eth_macsec_ctx_t *ctx)
{
    ESP_RETURN_ON_FALSE(ctx, ESP_ERR_INVALID_ARG, TAG, "ctx is null");
    esp_eth_macsec_driver_ctx_t *active = (esp_eth_macsec_driver_ctx_t *)ctx;

    const esp_eth_macsec_driver_t *driver = active->driver;
    esp_err_t ret = driver->ops.deinit(active);

    return ret;
}

esp_err_t esp_eth_macsec_install_rx_sa(esp_eth_macsec_ctx_t *ctx,
                                        const esp_eth_macsec_sa_t *sa)
{
    ESP_RETURN_ON_FALSE(sa, ESP_ERR_INVALID_ARG, TAG, "sa is null");
    ESP_RETURN_ON_FALSE(sa->sak && (sa->sak_len == MACSEC_SAK_128_LEN || sa->sak_len == MACSEC_SAK_256_LEN),
                        ESP_ERR_INVALID_ARG, TAG, "invalid SAK");
    ESP_RETURN_ON_FALSE(sa->an <= 3, ESP_ERR_INVALID_ARG, TAG, "invalid AN");
    ESP_RETURN_ON_FALSE(sa->conf_offset == 0 || sa->conf_offset == 30 || sa->conf_offset == 50 ||
                        sa->conf_offset == ESP_ETH_MACSEC_CONF_OFFSET_NONE,
                        ESP_ERR_INVALID_ARG, TAG, "invalid conf_offset");

    esp_eth_macsec_driver_ctx_t *active = (esp_eth_macsec_driver_ctx_t *)ctx;
    ESP_RETURN_ON_FALSE(active, ESP_ERR_INVALID_STATE, TAG, "ctx is null");

    ESP_RETURN_ON_FALSE(macsec_api_enter(active), ESP_ERR_INVALID_STATE, TAG, "MACsec shutting down");
    const esp_eth_macsec_driver_t *driver = active->driver;
    esp_err_t ret = driver->ops.config_sa(active, sa, ESP_ETH_MACSEC_DIR_RX);
    macsec_api_leave(active);
    if (ret != ESP_OK) {
        return ret;
    }

    MACSEC_LOGI(TAG, "RX SA installed: AN=%u, conf_offset=%u, sak_len=%zu", sa->an, sa->conf_offset, sa->sak_len);
    MACSEC_LOGD(TAG, "RX SCI: %02x:%02x:%02x:%02x:%02x:%02x:%02x:%02x",
                sa->sci[0], sa->sci[1], sa->sci[2], sa->sci[3],
                sa->sci[4], sa->sci[5], sa->sci[6], sa->sci[7]);
    return ESP_OK;
}

esp_err_t esp_eth_macsec_install_tx_sa(esp_eth_macsec_ctx_t *ctx,
                                        const esp_eth_macsec_sa_t *sa)
{
    ESP_RETURN_ON_FALSE(sa, ESP_ERR_INVALID_ARG, TAG, "sa is null");
    ESP_RETURN_ON_FALSE(sa->sak && (sa->sak_len == MACSEC_SAK_128_LEN || sa->sak_len == MACSEC_SAK_256_LEN),
                        ESP_ERR_INVALID_ARG, TAG, "invalid SAK");
    ESP_RETURN_ON_FALSE(sa->an <= 3, ESP_ERR_INVALID_ARG, TAG, "invalid AN");
    ESP_RETURN_ON_FALSE(sa->conf_offset == 0 || sa->conf_offset == 30 || sa->conf_offset == 50 ||
                        sa->conf_offset == ESP_ETH_MACSEC_CONF_OFFSET_NONE,
                        ESP_ERR_INVALID_ARG, TAG, "invalid conf_offset");

    esp_eth_macsec_driver_ctx_t *active = (esp_eth_macsec_driver_ctx_t *)ctx;
    ESP_RETURN_ON_FALSE(active, ESP_ERR_INVALID_STATE, TAG, "ctx is null");

    ESP_RETURN_ON_FALSE(macsec_api_enter(active), ESP_ERR_INVALID_STATE, TAG, "MACsec shutting down");
    const esp_eth_macsec_driver_t *driver = active->driver;
    esp_err_t ret = driver->ops.config_sa(active, sa, ESP_ETH_MACSEC_DIR_TX);
    macsec_api_leave(active);
    if (ret != ESP_OK) {
        return ret;
    }

    MACSEC_LOGI(TAG, "TX SA installed: AN=%u, conf_offset=%u, sak_len=%zu", sa->an, sa->conf_offset, sa->sak_len);
    MACSEC_LOGD(TAG, "TX SCI: %02x:%02x:%02x:%02x:%02x:%02x:%02x:%02x",
                sa->sci[0], sa->sci[1], sa->sci[2], sa->sci[3],
                sa->sci[4], sa->sci[5], sa->sci[6], sa->sci[7]);
    return ESP_OK;
}

static esp_err_t esp_eth_macsec_set_sa_enabled_public(esp_eth_macsec_ctx_t *ctx, uint8_t an,
                                                       esp_eth_macsec_direction_t dir, bool enabled)
{
    esp_eth_macsec_driver_ctx_t *active = (esp_eth_macsec_driver_ctx_t *)ctx;
    ESP_RETURN_ON_FALSE(active && an <= 3, ESP_ERR_INVALID_ARG, TAG, "invalid SA");
    ESP_RETURN_ON_FALSE(macsec_api_enter(active), ESP_ERR_INVALID_STATE, TAG, "MACsec shutting down");
    const esp_eth_macsec_driver_t *driver = active->driver;
    if (!driver || !driver->ops.set_sa_enabled) {
        macsec_api_leave(active);
        return ESP_ERR_NOT_SUPPORTED;
    }
    esp_err_t ret = driver->ops.set_sa_enabled(active, an, dir, enabled);
    macsec_api_leave(active);
    return ret;
}

esp_err_t esp_eth_macsec_enable_rx_sa(esp_eth_macsec_ctx_t *ctx, uint8_t an)
{
    return esp_eth_macsec_set_sa_enabled_public(ctx, an, ESP_ETH_MACSEC_DIR_RX, true);
}
esp_err_t esp_eth_macsec_disable_rx_sa(esp_eth_macsec_ctx_t *ctx, uint8_t an)
{
    return esp_eth_macsec_set_sa_enabled_public(ctx, an, ESP_ETH_MACSEC_DIR_RX, false);
}
esp_err_t esp_eth_macsec_enable_tx_sa(esp_eth_macsec_ctx_t *ctx, uint8_t an)
{
    return esp_eth_macsec_set_sa_enabled_public(ctx, an, ESP_ETH_MACSEC_DIR_TX, true);
}
esp_err_t esp_eth_macsec_disable_tx_sa(esp_eth_macsec_ctx_t *ctx, uint8_t an)
{
    return esp_eth_macsec_set_sa_enabled_public(ctx, an, ESP_ETH_MACSEC_DIR_TX, false);
}

static esp_err_t esp_eth_macsec_get_sa_pn_public(esp_eth_macsec_ctx_t *ctx, uint8_t an,
                                                 esp_eth_macsec_direction_t dir, uint32_t *pn)
{
    esp_eth_macsec_driver_ctx_t *active = (esp_eth_macsec_driver_ctx_t *)ctx;
    ESP_RETURN_ON_FALSE(active && pn && an <= 3, ESP_ERR_INVALID_ARG, TAG, "invalid SA/PN");
    ESP_RETURN_ON_FALSE(macsec_api_enter(active), ESP_ERR_INVALID_STATE, TAG, "MACsec shutting down");
    const esp_eth_macsec_driver_t *driver = active->driver;
    if (!driver || !driver->ops.get_sa_pn) {
        macsec_api_leave(active);
        return ESP_ERR_NOT_SUPPORTED;
    }
    esp_err_t ret = driver->ops.get_sa_pn(active, an, dir, pn);
    macsec_api_leave(active);
    return ret;
}

static esp_err_t esp_eth_macsec_set_sa_pn_public(esp_eth_macsec_ctx_t *ctx, uint8_t an,
                                                 esp_eth_macsec_direction_t dir, uint32_t pn)
{
    esp_eth_macsec_driver_ctx_t *active = (esp_eth_macsec_driver_ctx_t *)ctx;
    ESP_RETURN_ON_FALSE(active && pn && an <= 3, ESP_ERR_INVALID_ARG, TAG, "invalid SA/PN");
    ESP_RETURN_ON_FALSE(macsec_api_enter(active), ESP_ERR_INVALID_STATE, TAG, "MACsec shutting down");
    const esp_eth_macsec_driver_t *driver = active->driver;
    if (!driver || !driver->ops.set_sa_pn) {
        macsec_api_leave(active);
        return ESP_ERR_NOT_SUPPORTED;
    }
    esp_err_t ret = driver->ops.set_sa_pn(active, an, dir, pn);
    macsec_api_leave(active);
    return ret;
}

esp_err_t esp_eth_macsec_get_tx_sa_next_pn(esp_eth_macsec_ctx_t *ctx, uint8_t an, uint32_t *pn)
{
    return esp_eth_macsec_get_sa_pn_public(ctx, an, ESP_ETH_MACSEC_DIR_TX, pn);
}
esp_err_t esp_eth_macsec_set_tx_sa_next_pn(esp_eth_macsec_ctx_t *ctx, uint8_t an, uint32_t pn)
{
    return esp_eth_macsec_set_sa_pn_public(ctx, an, ESP_ETH_MACSEC_DIR_TX, pn);
}
esp_err_t esp_eth_macsec_get_rx_sa_lowest_pn(esp_eth_macsec_ctx_t *ctx, uint8_t an, uint32_t *pn)
{
    return esp_eth_macsec_get_sa_pn_public(ctx, an, ESP_ETH_MACSEC_DIR_RX, pn);
}
esp_err_t esp_eth_macsec_set_rx_sa_lowest_pn(esp_eth_macsec_ctx_t *ctx, uint8_t an, uint32_t pn)
{
    return esp_eth_macsec_set_sa_pn_public(ctx, an, ESP_ETH_MACSEC_DIR_RX, pn);
}

esp_err_t esp_eth_macsec_delete_rx_sa(esp_eth_macsec_ctx_t *ctx, uint8_t an)
{
    ESP_RETURN_ON_FALSE(an <= 3, ESP_ERR_INVALID_ARG, TAG, "invalid AN");
    esp_eth_macsec_driver_ctx_t *active = (esp_eth_macsec_driver_ctx_t *)ctx;
    ESP_RETURN_ON_FALSE(active, ESP_ERR_INVALID_STATE, TAG, "ctx is null");

    ESP_RETURN_ON_FALSE(macsec_api_enter(active), ESP_ERR_INVALID_STATE, TAG, "MACsec shutting down");
    const esp_eth_macsec_driver_t *driver = active->driver;
    if (!driver || !driver->ops.delete_sa) {
        macsec_api_leave(active);
        return ESP_ERR_NOT_SUPPORTED;
    }
    esp_err_t ret = driver->ops.delete_sa(active, an, ESP_ETH_MACSEC_DIR_RX);
    macsec_api_leave(active);
    return ret;
}

esp_err_t esp_eth_macsec_delete_tx_sa(esp_eth_macsec_ctx_t *ctx, uint8_t an)
{
    ESP_RETURN_ON_FALSE(an <= 3, ESP_ERR_INVALID_ARG, TAG, "invalid AN");
    esp_eth_macsec_driver_ctx_t *active = (esp_eth_macsec_driver_ctx_t *)ctx;
    ESP_RETURN_ON_FALSE(active, ESP_ERR_INVALID_STATE, TAG, "ctx is null");

    ESP_RETURN_ON_FALSE(macsec_api_enter(active), ESP_ERR_INVALID_STATE, TAG, "MACsec shutting down");
    const esp_eth_macsec_driver_t *driver = active->driver;
    if (!driver || !driver->ops.delete_sa) {
        macsec_api_leave(active);
        return ESP_ERR_NOT_SUPPORTED;
    }
    esp_err_t ret = driver->ops.delete_sa(active, an, ESP_ETH_MACSEC_DIR_TX);
    macsec_api_leave(active);
    return ret;
}

esp_err_t esp_eth_macsec_set_replay_protect(esp_eth_macsec_ctx_t *ctx,
                                             bool enable, uint32_t window)
{
    esp_eth_macsec_driver_ctx_t *active = (esp_eth_macsec_driver_ctx_t *)ctx;
    ESP_RETURN_ON_FALSE(active, ESP_ERR_INVALID_STATE, TAG, "ctx is null");

    ESP_RETURN_ON_FALSE(macsec_api_enter(active), ESP_ERR_INVALID_STATE, TAG, "MACsec shutting down");
    const esp_eth_macsec_driver_t *driver = active->driver;
    if (!driver || !driver->ops.set_replay_protect) {
        macsec_api_leave(active);
        return ESP_ERR_NOT_SUPPORTED;
    }
    esp_err_t ret = driver->ops.set_replay_protect(active, enable, window);
    macsec_api_leave(active);
    return ret;
}


esp_err_t esp_eth_macsec_encrypt(esp_eth_macsec_ctx_t *ctx,
                                  uint8_t *frame, size_t frame_len,
                                  size_t *out_len)
{
    if (out_len) {
        *out_len = 0;
    }
    esp_eth_macsec_driver_ctx_t *active = (esp_eth_macsec_driver_ctx_t *)ctx;
    ESP_RETURN_ON_FALSE(active, ESP_ERR_INVALID_STATE, TAG, "ctx is null");
    ESP_RETURN_ON_FALSE(frame && out_len, ESP_ERR_INVALID_ARG, TAG, "null args");
    ESP_RETURN_ON_FALSE(frame_len >= ETH_HEADER_LEN, ESP_ERR_INVALID_ARG, TAG, "frame too short");
    ESP_RETURN_ON_FALSE(frame_len <= SIZE_MAX - ESP_ETH_MACSEC_OVERHEAD,
                        ESP_ERR_INVALID_SIZE, TAG, "frame length overflow");

    ESP_RETURN_ON_FALSE(macsec_api_enter(active), ESP_ERR_INVALID_STATE, TAG, "MACsec shutting down");

    const esp_eth_macsec_driver_t *driver = active->driver;
    esp_err_t ret = driver->ops.encrypt(active, frame, frame_len, out_len);
    macsec_api_leave(active);
    return ret;
}

esp_err_t esp_eth_macsec_decrypt(esp_eth_macsec_ctx_t *ctx,
                                  uint8_t *frame, size_t frame_len,
                                  size_t *out_len)
{
    if (out_len) {
        *out_len = 0;
    }
    esp_eth_macsec_driver_ctx_t *active = (esp_eth_macsec_driver_ctx_t *)ctx;
    ESP_RETURN_ON_FALSE(active, ESP_ERR_INVALID_STATE, TAG, "ctx is null");
    ESP_RETURN_ON_FALSE(frame && out_len, ESP_ERR_INVALID_ARG, TAG, "null args");
    ESP_RETURN_ON_FALSE(frame_len >= MACSEC_MIN_FRAME_LEN, ESP_ERR_INVALID_ARG, TAG, "frame too short");

    ESP_RETURN_ON_FALSE(macsec_api_enter(active), ESP_ERR_INVALID_STATE, TAG, "MACsec shutting down");

    const esp_eth_macsec_driver_t *driver = active->driver;
    esp_err_t ret = driver->ops.decrypt(active, frame, frame_len, out_len);
    macsec_api_leave(active);
    return ret;
}

esp_err_t esp_eth_macsec_encrypt_copy(esp_eth_macsec_ctx_t *ctx,
                                       const uint8_t *frame, size_t frame_len,
                                       uint8_t *out_frame, size_t *out_len)
{
    if (out_len) {
        *out_len = 0;
    }
    esp_eth_macsec_driver_ctx_t *active = (esp_eth_macsec_driver_ctx_t *)ctx;
    ESP_RETURN_ON_FALSE(active, ESP_ERR_INVALID_STATE, TAG, "ctx is null");
    ESP_RETURN_ON_FALSE(frame && out_frame && out_len, ESP_ERR_INVALID_ARG, TAG, "null args");
    ESP_RETURN_ON_FALSE(frame_len >= ETH_HEADER_LEN, ESP_ERR_INVALID_ARG, TAG, "frame too short");
    ESP_RETURN_ON_FALSE(frame_len <= SIZE_MAX - ESP_ETH_MACSEC_OVERHEAD,
                        ESP_ERR_INVALID_SIZE, TAG, "frame length overflow");
    ESP_RETURN_ON_FALSE(!macsec_ranges_overlap(frame, frame_len, out_frame,
                                                frame_len + ESP_ETH_MACSEC_OVERHEAD),
                        ESP_ERR_INVALID_ARG, TAG, "copy buffers overlap");

    ESP_RETURN_ON_FALSE(macsec_api_enter(active), ESP_ERR_INVALID_STATE, TAG, "MACsec shutting down");

    const esp_eth_macsec_driver_t *driver = active->driver;
    esp_err_t ret = driver->ops.encrypt_copy(active, frame, frame_len, out_frame, out_len);
    macsec_api_leave(active);
    return ret;
}

esp_err_t esp_eth_macsec_decrypt_copy(esp_eth_macsec_ctx_t *ctx,
                                       const uint8_t *frame, size_t frame_len,
                                       uint8_t *out_frame, size_t *out_len)
{
    if (out_len) {
        *out_len = 0;
    }
    esp_eth_macsec_driver_ctx_t *active = (esp_eth_macsec_driver_ctx_t *)ctx;
    ESP_RETURN_ON_FALSE(active, ESP_ERR_INVALID_STATE, TAG, "ctx is null");
    ESP_RETURN_ON_FALSE(frame && out_frame && out_len, ESP_ERR_INVALID_ARG, TAG, "null args");
    ESP_RETURN_ON_FALSE(frame_len >= MACSEC_MIN_FRAME_LEN, ESP_ERR_INVALID_ARG, TAG, "frame too short");
    /* Overlapping buffers are rejected by the driver, which knows the exact
     * decrypted length only after parsing the SecTAG. */

    ESP_RETURN_ON_FALSE(macsec_api_enter(active), ESP_ERR_INVALID_STATE, TAG, "MACsec shutting down");

    const esp_eth_macsec_driver_t *driver = active->driver;
    esp_err_t ret = driver->ops.decrypt_copy(active, frame, frame_len, out_frame, out_len);
    macsec_api_leave(active);
    return ret;
}

#if CONFIG_ETH_MACSEC_TEST_ENABLE
/**
 * @brief Set initial TX packet number (for testing PN exhaustion rekey)
 *
 * Sets the initial TX PN that will be used when a new TX SA is installed.
 * Default is 1. Set to a high value before installing an SA to exercise
 * PN exhaustion and replacement behavior.
 *
 * @param ctx MACsec context (can be NULL - uses global value)
 * @param tx_pn New initial TX packet number value
 * @return ESP_OK on success
 */
esp_err_t esp_eth_macsec_set_tx_pn(esp_eth_macsec_ctx_t *ctx, uint32_t tx_pn)
{
    if (tx_pn == 0) {
        return ESP_ERR_INVALID_ARG;
    }

    if (!ctx) {
        atomic_store(&s_initial_tx_pn, tx_pn);
        MACSEC_LOGI(TAG, "Test: Initial TX PN set to %lu for future SAs", (unsigned long)tx_pn);
        return ESP_OK;
    }

    {
        esp_eth_macsec_driver_ctx_t *driver_ctx = (esp_eth_macsec_driver_ctx_t *)ctx;
        if (!macsec_api_enter(driver_ctx)) {
            return ESP_ERR_INVALID_STATE;
        }
        int slot = atomic_load(&driver_ctx->active_key_slot);
        esp_eth_macsec_key_t *key = &driver_ctx->keys[slot];
        if (!key->valid || atomic_load(&key->tx_an) == MACSEC_INVALID_AN) {
            macsec_api_leave(driver_ctx);
            return ESP_ERR_INVALID_STATE;
        }
        /* Test-only override may deliberately move the active PN. */
        atomic_store(&key->tx_next_pn, tx_pn);
        MACSEC_LOGI(TAG, "Test: Forced active TX SA PN to %lu", (unsigned long)tx_pn);
        macsec_api_leave(driver_ctx);
    }

    return ESP_OK;
}

#endif /* CONFIG_ETH_MACSEC_TEST_ENABLE */

esp_err_t esp_eth_macsec_get_stats(esp_eth_macsec_ctx_t *ctx,
                                    esp_eth_macsec_stats_t *stats)
{
    esp_eth_macsec_driver_ctx_t *active = (esp_eth_macsec_driver_ctx_t *)ctx;
    ESP_RETURN_ON_FALSE(active, ESP_ERR_INVALID_STATE, TAG, "ctx is null");
    ESP_RETURN_ON_FALSE(stats, ESP_ERR_INVALID_ARG, TAG, "null stats");

    ESP_RETURN_ON_FALSE(macsec_api_enter(active), ESP_ERR_INVALID_STATE, TAG, "MACsec shutting down");

    const esp_eth_macsec_driver_t *driver = active->driver;
    esp_err_t ret = driver->ops.get_stats(active, stats);
    macsec_api_leave(active);
    return ret;
}

/*****************************************************************************
 * Test Helper Functions (for unit testing with known vectors)
 ****************************************************************************/

#ifdef CONFIG_ETH_MACSEC_TEST_ENABLE

esp_err_t esp_eth_macsec_test_init(const uint8_t sci[8], const uint8_t *sak,
                                    size_t sak_len, esp_eth_macsec_ctx_t **out_ctx)
{
    ESP_RETURN_ON_FALSE(sci && sak && out_ctx, ESP_ERR_INVALID_ARG, TAG, "null args");
    *out_ctx = NULL;
    ESP_RETURN_ON_FALSE(sak_len == MACSEC_SAK_128_LEN || sak_len == MACSEC_SAK_256_LEN, ESP_ERR_INVALID_ARG, TAG, "invalid SAK len");
#if CONFIG_MBEDTLS_AES_ONLY_128_BIT_KEY_LENGTH
    ESP_RETURN_ON_FALSE(sak_len != MACSEC_SAK_256_LEN, ESP_ERR_NOT_SUPPORTED, TAG,
                        "AES-256 disabled by mbedTLS configuration");
#endif

    /* ESP32's libc allocator may only guarantee word alignment, whereas
     * this SecY context contains 64-bit counters. Explicitly align the
     * entire object to avoid UBSan type_mismatch on strict-alignment builds. */
    esp_eth_macsec_driver_ctx_t *ctx =
        heap_caps_aligned_calloc(16, 1, sizeof(esp_eth_macsec_driver_ctx_t), MALLOC_CAP_8BIT);
    ESP_RETURN_ON_FALSE(ctx, ESP_ERR_NO_MEM, TAG, "failed to allocate context");

    for (int i = 0; i < MACSEC_MAX_SA_SLOTS; i++) {
        ctx->keys[i].crypto_lock = xSemaphoreCreateMutex();
        if (!ctx->keys[i].crypto_lock) {
            for (int j = 0; j < i; j++) {
                vSemaphoreDelete(ctx->keys[j].crypto_lock);
            }
            free(ctx);
            return ESP_ERR_NO_MEM;
        }
        free_key_slot(&ctx->keys[i]);
    }

    /* Initialize key slot 0 for testing */
    esp_eth_macsec_key_t *key = &ctx->keys[0];

    /* Install key using helper */
    esp_err_t err = install_key_to_slot(key, sak, sak_len);
    if (err != ESP_OK) {
        for (int i = 0; i < MACSEC_MAX_SA_SLOTS; i++) {
            if (ctx->keys[i].crypto_lock) {
                vSemaphoreDelete(ctx->keys[i].crypto_lock);
            }
        }
        free(ctx);
        return err;
    }

    atomic_store(&key->tx_an, 0);
    atomic_store(&key->rx_an, 0);
    memcpy(key->tx_sci, sci, MACSEC_SCI_LEN);
    memcpy(key->rx_sci, sci, MACSEC_SCI_LEN);
    key->tx_conf_offset = ESP_ETH_MACSEC_CONF_OFFSET_0;
    key->rx_conf_offset = ESP_ETH_MACSEC_CONF_OFFSET_0;
    atomic_store(&key->tx_next_pn, 1);
    key->rx_lowest_pn = 1;
    key->rx_highest_pn = 0;
    key->rx_replay_bitmap = 0;
    atomic_store(&key->tx_enabled, true);
    atomic_store(&key->rx_enabled, true);
    key->valid = true;
    atomic_store(&key->state, MACSEC_SLOT_ACTIVE);
    atomic_store(&ctx->active_key_slot, 0);

    ctx->cipher = (sak_len == MACSEC_SAK_256_LEN) ?
                  ESP_ETH_MACSEC_CIPHER_GCM_AES_256 :
                  ESP_ETH_MACSEC_CIPHER_GCM_AES_128;
    atomic_init(&ctx->shutting_down, false);
    atomic_init(&ctx->api_state, 0);
    ctx->driver = &s_sw_driver;
    ctx->replay_protect = false;  /* Disable for testing */

    ctx->stats_lock = xSemaphoreCreateMutex();
    if (ctx->stats_lock == NULL) {
        free_key_slot(key);
        for (int i = 0; i < MACSEC_MAX_SA_SLOTS; i++) {
            if (ctx->keys[i].crypto_lock) {
                vSemaphoreDelete(ctx->keys[i].crypto_lock);
                ctx->keys[i].crypto_lock = NULL;
            }
        }
        free(ctx);
        ESP_LOGE(TAG, "failed to create stats_lock mutex");
        return ESP_ERR_NO_MEM;
    }

    /* Initialize thread safety mutex */
    ctx->key_lock = xSemaphoreCreateMutex();
    if (ctx->key_lock == NULL) {
        vSemaphoreDelete(ctx->stats_lock);
        ctx->stats_lock = NULL;
        free_key_slot(key);
        for (int i = 0; i < MACSEC_MAX_SA_SLOTS; i++) {
            if (ctx->keys[i].crypto_lock) {
                vSemaphoreDelete(ctx->keys[i].crypto_lock);
                ctx->keys[i].crypto_lock = NULL;
            }
        }
        free(ctx);
        ESP_LOGE(TAG, "failed to create key_lock mutex");
        return ESP_ERR_NO_MEM;
    }

    *out_ctx = (esp_eth_macsec_ctx_t *)ctx;
    MACSEC_LOGI(TAG, "Test MACsec context initialized");
    return ESP_OK;
}

void esp_eth_macsec_test_deinit(esp_eth_macsec_ctx_t *ctx)
{
    if (!ctx) {
        return;
    }
    (void)sw_macsec_deinit((esp_eth_macsec_driver_ctx_t *)ctx);
}

#endif /* CONFIG_ETH_MACSEC_TEST_ENABLE */

#endif /* CONFIG_ETH_MACSEC_ENABLE */
