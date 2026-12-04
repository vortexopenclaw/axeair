/* Host implementation of the hb_crypto_* hooks with OpenSSL (tests only). */
#include <openssl/evp.h>
#include <openssl/hmac.h>

#include "hb_protocol.h"

int hb_crypto_aes128_cbc_encrypt(const uint8_t key[16], const uint8_t iv[16],
                                 const uint8_t *in, size_t len, uint8_t *out)
{
    if (len == 0 || len % 16 != 0) {
        return -1;
    }
    EVP_CIPHER_CTX *ctx = EVP_CIPHER_CTX_new();
    int ok = ctx != NULL && EVP_EncryptInit_ex(ctx, EVP_aes_128_cbc(), NULL, key, iv) == 1
             && EVP_CIPHER_CTX_set_padding(ctx, 0) == 1;
    int l1 = 0, l2 = 0;
    ok = ok && EVP_EncryptUpdate(ctx, out, &l1, in, (int)len) == 1 && EVP_EncryptFinal_ex(ctx, out + l1, &l2) == 1;
    EVP_CIPHER_CTX_free(ctx);
    return ok && (size_t)(l1 + l2) == len ? 0 : -1;
}

int hb_crypto_hmac_sha256(const uint8_t *key, size_t key_len,
                          const uint8_t *msg, size_t msg_len, uint8_t out[32])
{
    unsigned int olen = 0;
    return HMAC(EVP_sha256(), key, (int)key_len, msg, msg_len, out, &olen) != NULL && olen == 32 ? 0 : -1;
}
