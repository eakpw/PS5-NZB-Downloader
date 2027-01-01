#ifndef DM_CRYPTO_H
#define DM_CRYPTO_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/sha.h>

/* Thin OpenSSL 3.5.x wrapper implementing the exact primitives needed by
 * arc.c, arc_rar.c, arc_7z.c, and dm_extract.c without adding mbedtls. */

typedef struct {
  uint8_t key[32];
  int bits;
} dm_aes_ctx_t;

static inline void dm_aes_init(dm_aes_ctx_t *ctx) {
  memset(ctx, 0, sizeof(*ctx));
}

static inline void dm_aes_setkey_dec(dm_aes_ctx_t *ctx, const uint8_t *key, unsigned bits) {
  size_t n = bits == 256 ? 32 : 16;
  memcpy(ctx->key, key, n);
  ctx->bits = (int)bits;
}

static inline void dm_aes_free(dm_aes_ctx_t *ctx) {
  memset(ctx, 0, sizeof(*ctx));
}

/* Decrypts len (multiple of 16) bytes of AES-CBC in place or out-of-place,
 * updating iv to the last 16 bytes of ciphertext (matching mbedtls_aes_crypt_cbc). */
static inline int dm_aes_cbc_decrypt(dm_aes_ctx_t *ctx, size_t len, uint8_t iv[16],
                                     const uint8_t *in, uint8_t *out) {
  if (len == 0) return 0;
  uint8_t next_iv[16];
  memcpy(next_iv, in + len - 16, 16);

  EVP_CIPHER_CTX *c = EVP_CIPHER_CTX_new();
  if (!c) return -1;
  const EVP_CIPHER *cipher = (ctx->bits == 256) ? EVP_aes_256_cbc() : EVP_aes_128_cbc();
  int ok = EVP_DecryptInit_ex(c, cipher, NULL, ctx->key, iv) == 1;
  if (ok) EVP_CIPHER_CTX_set_padding(c, 0);
  int outl = 0;
  if (ok) ok = EVP_DecryptUpdate(c, out, &outl, in, (int)len) == 1;
  EVP_CIPHER_CTX_free(c);

  if (!ok) return -1;
  memcpy(iv, next_iv, 16);
  return 0;
}

static inline void dm_sha256(const uint8_t *in, size_t len, uint8_t out[32]) {
  SHA256(in, len, out);
}

static inline void dm_hmac_sha256(const uint8_t *key, size_t key_len,
                                  const uint8_t *in, size_t in_len, uint8_t out[32]) {
  unsigned int out_len = 32;
  HMAC(EVP_sha256(), key, (int)key_len, in, in_len, out, &out_len);
}

static inline void dm_pbkdf2_hmac_sha256(const uint8_t *pw, size_t pw_len,
                                         const uint8_t *salt, size_t salt_len,
                                         unsigned int iters, size_t key_len, uint8_t *out) {
  PKCS5_PBKDF2_HMAC((const char *)pw, (int)pw_len, salt, (int)salt_len,
                    (int)iters, EVP_sha256(), (int)key_len, out);
}

typedef struct {
  EVP_MD_CTX *ctx;
} dm_sha256_ctx_t;

static inline void dm_sha256_init(dm_sha256_ctx_t *c) {
  c->ctx = EVP_MD_CTX_new();
  if (c->ctx) EVP_DigestInit_ex(c->ctx, EVP_sha256(), NULL);
}

static inline void dm_sha256_update(dm_sha256_ctx_t *c, const void *data, size_t len) {
  if (c->ctx) EVP_DigestUpdate(c->ctx, data, len);
}

static inline void dm_sha256_final(dm_sha256_ctx_t *c, uint8_t out[32]) {
  unsigned int l = 32;
  if (c->ctx) EVP_DigestFinal_ex(c->ctx, out, &l);
}

static inline void dm_sha256_free(dm_sha256_ctx_t *c) {
  if (c->ctx) EVP_MD_CTX_free(c->ctx);
  c->ctx = NULL;
}

typedef struct {
  EVP_MD_CTX *ctx;
} dm_sha1_ctx_t;

static inline void dm_sha1_init(dm_sha1_ctx_t *c) {
  c->ctx = EVP_MD_CTX_new();
  if (c->ctx) EVP_DigestInit_ex(c->ctx, EVP_sha1(), NULL);
}

static inline void dm_sha1_update(dm_sha1_ctx_t *c, const void *data, size_t len) {
  if (c->ctx) EVP_DigestUpdate(c->ctx, data, len);
}

static inline void dm_sha1_clone(dm_sha1_ctx_t *dst, const dm_sha1_ctx_t *src) {
  dst->ctx = EVP_MD_CTX_new();
  if (dst->ctx && src->ctx) EVP_MD_CTX_copy_ex(dst->ctx, src->ctx);
}

static inline void dm_sha1_final(dm_sha1_ctx_t *c, uint8_t out[20]) {
  unsigned int l = 20;
  if (c->ctx) EVP_DigestFinal_ex(c->ctx, out, &l);
}

static inline void dm_sha1_free(dm_sha1_ctx_t *c) {
  if (c->ctx) EVP_MD_CTX_free(c->ctx);
  c->ctx = NULL;
}

#endif /* DM_CRYPTO_H */
