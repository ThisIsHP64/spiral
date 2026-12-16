#include <stdlib.h>

#include "internal.h"

#if defined(__APPLE__)

#include <CommonCrypto/CommonCryptor.h>
#include <CommonCrypto/CommonDigest.h>
#include <CommonCrypto/CommonHMAC.h>

sp_err sp_aes128_cbc_decrypt(const uint8_t key[16], const uint8_t iv[16], const uint8_t *in, uint8_t *out, size_t len)
{
    size_t moved = 0;
    if (len % 16) {
        return SP_ERR_CRYPTO;
    }
    /* filevault chunks are whole aes blocks, so padding is disabled */
    CCCryptorStatus st = CCCrypt(kCCDecrypt, kCCAlgorithmAES128, 0, key, 16, iv, in, len, out, len, &moved);
    return (st == kCCSuccess && moved == len) ? SP_OK : SP_ERR_CRYPTO;
}

sp_err sp_hmac_sha1(const uint8_t *key, size_t key_len, const uint8_t *data, size_t len, uint8_t out[20])
{
    CCHmac(kCCHmacAlgSHA1, key, key_len, data, len, out);
    return SP_OK;
}

struct sp_sha256 {
    CC_SHA256_CTX ctx;
};

sp_err sp_sha256_new(sp_sha256 **out)
{
    sp_sha256 *h = malloc(sizeof(*h));
    if (!h) {
        return SP_ERR_NOMEM;
    }
    CC_SHA256_Init(&h->ctx);
    *out = h;
    return SP_OK;
}

void sp_sha256_update(sp_sha256 *h, const uint8_t *data, size_t len)
{
    /* the commoncrypto length argument is 32 bit, so large buffers go in pieces */
    while (len) {
        CC_LONG n = len > 0x40000000u ? 0x40000000u : (CC_LONG)len;
        CC_SHA256_Update(&h->ctx, data, n);
        data += n;
        len -= n;
    }
}

void sp_sha256_final(sp_sha256 *h, uint8_t out[32])
{
    CC_SHA256_Final(out, &h->ctx);
}

void sp_sha256_free(sp_sha256 *h)
{
    free(h);
}

#else

#include <openssl/evp.h>
#include <openssl/hmac.h>

sp_err sp_aes128_cbc_decrypt(const uint8_t key[16], const uint8_t iv[16], const uint8_t *in, uint8_t *out, size_t len)
{
    int n1 = 0, n2 = 0;
    sp_err err = SP_ERR_CRYPTO;
    if (len % 16 || len > 0x7fffffffu) {
        return SP_ERR_CRYPTO;
    }
    EVP_CIPHER_CTX *ctx = EVP_CIPHER_CTX_new();
    if (!ctx) {
        return SP_ERR_NOMEM;
    }
    if (EVP_DecryptInit_ex(ctx, EVP_aes_128_cbc(), NULL, key, iv) == 1 && EVP_CIPHER_CTX_set_padding(ctx, 0) == 1 &&
        EVP_DecryptUpdate(ctx, out, &n1, in, (int)len) == 1 && EVP_DecryptFinal_ex(ctx, out + n1, &n2) == 1 &&
        (size_t)(n1 + n2) == len) {
        err = SP_OK;
    }
    EVP_CIPHER_CTX_free(ctx);
    return err;
}

sp_err sp_hmac_sha1(const uint8_t *key, size_t key_len, const uint8_t *data, size_t len, uint8_t out[20])
{
    unsigned int out_len = 0;
    if (!HMAC(EVP_sha1(), key, (int)key_len, data, len, out, &out_len) || out_len != 20) {
        return SP_ERR_CRYPTO;
    }
    return SP_OK;
}

struct sp_sha256 {
    EVP_MD_CTX *ctx;
};

sp_err sp_sha256_new(sp_sha256 **out)
{
    sp_sha256 *h = malloc(sizeof(*h));
    if (!h) {
        return SP_ERR_NOMEM;
    }
    h->ctx = EVP_MD_CTX_new();
    if (!h->ctx || EVP_DigestInit_ex(h->ctx, EVP_sha256(), NULL) != 1) {
        EVP_MD_CTX_free(h->ctx);
        free(h);
        return SP_ERR_CRYPTO;
    }
    *out = h;
    return SP_OK;
}

void sp_sha256_update(sp_sha256 *h, const uint8_t *data, size_t len)
{
    EVP_DigestUpdate(h->ctx, data, len);
}

void sp_sha256_final(sp_sha256 *h, uint8_t out[32])
{
    unsigned int n = 0;
    EVP_DigestFinal_ex(h->ctx, out, &n);
}

void sp_sha256_free(sp_sha256 *h)
{
    if (h) {
        EVP_MD_CTX_free(h->ctx);
        free(h);
    }
}

#endif
