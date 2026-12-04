/*
 * Heatbit app link: crypto hooks for hb_protocol.c on the ESP32 (PSA Crypto,
 * as shipped with ESP-IDF v6 / Mbed TLS 4). GPL-3.0, see LICENSE.
 */
#include <string.h>

#include "psa/crypto.h"

#include "hb_protocol.h"

static int ensure_init(void)
{
    return psa_crypto_init() == PSA_SUCCESS ? 0 : -1;
}

int hb_crypto_aes128_cbc_encrypt(const uint8_t key[16], const uint8_t iv[16],
                                 const uint8_t *in, size_t len, uint8_t *out)
{
    if (key == NULL || iv == NULL || in == NULL || out == NULL || len == 0 || (len % 16) != 0 || len > 256) {
        return -1;
    }
    if (ensure_init() != 0) {
        return -1;
    }
    psa_key_attributes_t attr = PSA_KEY_ATTRIBUTES_INIT;
    psa_set_key_usage_flags(&attr, PSA_KEY_USAGE_ENCRYPT);
    psa_set_key_algorithm(&attr, PSA_ALG_CBC_NO_PADDING);
    psa_set_key_type(&attr, PSA_KEY_TYPE_AES);
    psa_set_key_bits(&attr, 128);
    psa_key_id_t kid = 0;
    psa_status_t st = psa_import_key(&attr, key, 16, &kid);
    psa_reset_key_attributes(&attr);
    if (st != PSA_SUCCESS) {
        return -1;
    }

    uint8_t buf[256];
    psa_cipher_operation_t op = PSA_CIPHER_OPERATION_INIT;
    size_t a = 0, b = 0;
    st = psa_cipher_encrypt_setup(&op, kid, PSA_ALG_CBC_NO_PADDING);
    if (st == PSA_SUCCESS) st = psa_cipher_set_iv(&op, iv, 16);
    if (st == PSA_SUCCESS) st = psa_cipher_update(&op, in, len, buf, sizeof(buf), &a);
    if (st == PSA_SUCCESS) st = psa_cipher_finish(&op, buf + a, sizeof(buf) - a, &b);
    psa_cipher_abort(&op);
    psa_destroy_key(kid);
    if (st != PSA_SUCCESS || a + b != len) {
        memset(buf, 0, sizeof(buf));
        return -1;
    }
    memcpy(out, buf, len);
    memset(buf, 0, sizeof(buf));
    return 0;
}

int hb_crypto_hmac_sha256(const uint8_t *key, size_t key_len,
                          const uint8_t *msg, size_t msg_len, uint8_t out[32])
{
    if (key == NULL || msg == NULL || out == NULL) {
        return -1;
    }
    if (ensure_init() != 0) {
        return -1;
    }
    psa_key_attributes_t attr = PSA_KEY_ATTRIBUTES_INIT;
    psa_set_key_usage_flags(&attr, PSA_KEY_USAGE_SIGN_MESSAGE);
    psa_set_key_algorithm(&attr, PSA_ALG_HMAC(PSA_ALG_SHA_256));
    psa_set_key_type(&attr, PSA_KEY_TYPE_HMAC);
    psa_key_id_t kid = 0;
    psa_status_t st = psa_import_key(&attr, key, key_len, &kid);
    psa_reset_key_attributes(&attr);
    if (st != PSA_SUCCESS) {
        return -1;
    }
    size_t olen = 0;
    st = psa_mac_compute(kid, PSA_ALG_HMAC(PSA_ALG_SHA_256), msg, msg_len, out, 32, &olen);
    psa_destroy_key(kid);
    return (st == PSA_SUCCESS && olen == 32) ? 0 : -1;
}
