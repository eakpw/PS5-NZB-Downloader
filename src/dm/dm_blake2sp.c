/* Pure-C RFC 7693 BLAKE2s / BLAKE2sp reference implementation (public domain /
 * CC0) for RAR5 encrypted file MAC verification on both PS5 and host builds. */
#include "dm_blake2sp.h"

#include <string.h>

#define B2S_BLOCKBYTES 64
#define B2S_OUTBYTES   32
#define B2SP_DEGREE    8

static const uint32_t b2s_IV[8] = {
  0x6A09E667UL, 0xBB67AE85UL, 0x3C6EF372UL, 0xA54FF53AUL,
  0x510E527FUL, 0x9B05688CUL, 0x1F83D9ABUL, 0x5BE0CD19UL
};

static const uint8_t b2s_sigma[10][16] = {
  {  0,  1,  2,  3,  4,  5,  6,  7,  8,  9, 10, 11, 12, 13, 14, 15 },
  { 14, 10,  4,  8,  9, 15, 13,  6,  1, 12,  0,  2, 11,  7,  5,  3 },
  { 11,  8, 12,  0,  5,  2, 15, 13, 10, 14,  3,  6,  7,  1,  9,  4 },
  {  7,  9,  3,  1, 13, 12, 11, 14,  2,  6,  5, 10,  4,  0, 15,  8 },
  {  9,  0,  5,  7,  2,  4, 10, 15, 14,  1, 11, 12,  6,  8,  3, 13 },
  {  2, 12,  6, 10,  0, 11,  8,  3,  4, 13,  7,  5, 15, 14,  1,  9 },
  { 12,  5,  1, 15, 14, 13,  4, 10,  0,  7,  6,  3,  9,  2,  8, 11 },
  { 13, 11,  7, 14, 12,  1,  3,  9,  5,  0, 15,  4,  8,  6,  2, 10 },
  {  6, 15, 14,  9, 11,  3,  0,  8, 12,  2, 13,  7,  1,  4, 10,  5 },
  { 10,  2,  8,  4,  7,  6,  1,  5, 15, 11,  9, 14,  3, 12, 13,  0 }
};

static inline uint32_t load32(const void *src) {
  const uint8_t *p = (const uint8_t *)src;
  return ((uint32_t)p[0]) | ((uint32_t)p[1] << 8) |
         ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static inline void store32(void *dst, uint32_t w) {
  uint8_t *p = (uint8_t *)dst;
  p[0] = (uint8_t)(w);
  p[1] = (uint8_t)(w >> 8);
  p[2] = (uint8_t)(w >> 16);
  p[3] = (uint8_t)(w >> 24);
}

static inline uint32_t rotr32(uint32_t w, unsigned c) {
  return (w >> c) | (w << (32 - c));
}

static void b2s_inc_counter(dm_blake2s_state *S, uint32_t inc) {
  S->t[0] += inc;
  S->t[1] += (S->t[0] < inc);
}

#define G(r, i, a, b, c, d) do { \
  a = a + b + m[b2s_sigma[r][2 * i + 0]]; \
  d = rotr32(d ^ a, 16); \
  c = c + d; \
  b = rotr32(b ^ c, 12); \
  a = a + b + m[b2s_sigma[r][2 * i + 1]]; \
  d = rotr32(d ^ a, 8); \
  c = c + d; \
  b = rotr32(b ^ c, 7); \
} while (0)

#define ROUND(r) do { \
  G(r, 0, v[0], v[4], v[8],  v[12]); \
  G(r, 1, v[1], v[5], v[9],  v[13]); \
  G(r, 2, v[2], v[6], v[10], v[14]); \
  G(r, 3, v[3], v[7], v[11], v[15]); \
  G(r, 4, v[0], v[5], v[10], v[15]); \
  G(r, 5, v[1], v[6], v[11], v[12]); \
  G(r, 6, v[2], v[7], v[8],  v[13]); \
  G(r, 7, v[3], v[4], v[9],  v[14]); \
} while (0)

static void b2s_compress(dm_blake2s_state *S, const uint8_t block[B2S_BLOCKBYTES]) {
  uint32_t m[16], v[16];
  for (int i = 0; i < 16; i++) m[i] = load32(block + i * 4);
  for (int i = 0; i < 8; i++) v[i] = S->h[i];
  v[8]  = b2s_IV[0];
  v[9]  = b2s_IV[1];
  v[10] = b2s_IV[2];
  v[11] = b2s_IV[3];
  v[12] = S->t[0] ^ b2s_IV[4];
  v[13] = S->t[1] ^ b2s_IV[5];
  v[14] = S->f[0] ^ b2s_IV[6];
  v[15] = S->f[1] ^ b2s_IV[7];
  ROUND(0); ROUND(1); ROUND(2); ROUND(3); ROUND(4);
  ROUND(5); ROUND(6); ROUND(7); ROUND(8); ROUND(9);
  for (int i = 0; i < 8; i++) S->h[i] ^= v[i] ^ v[i + 8];
}

static void b2s_init_param(dm_blake2s_state *S, size_t outlen, uint8_t depth,
                           uint8_t fanout, uint32_t node_offset, uint8_t node_depth,
                           uint8_t inner_len, int is_last) {
  uint8_t P[32] = {0};
  P[0] = (uint8_t)outlen;
  P[1] = 0;
  P[2] = fanout;
  P[3] = depth;
  store32(P + 8, node_offset);
  P[14] = node_depth;
  P[15] = inner_len;
  memset(S, 0, sizeof(*S));
  for (int i = 0; i < 8; i++) S->h[i] = b2s_IV[i] ^ load32(P + i * 4);
  S->outlen = outlen;
  S->last_node = (uint8_t)(is_last ? 1 : 0);
}

static void b2s_update(dm_blake2s_state *S, const uint8_t *in, size_t inlen) {
  if (inlen == 0) return;
  size_t left = S->buflen;
  size_t fill = B2S_BLOCKBYTES - left;
  if (inlen > fill) {
    S->buflen = 0;
    memcpy(S->buf + left, in, fill);
    b2s_inc_counter(S, B2S_BLOCKBYTES);
    b2s_compress(S, S->buf);
    in += fill;
    inlen -= fill;
    while (inlen > B2S_BLOCKBYTES) {
      b2s_inc_counter(S, B2S_BLOCKBYTES);
      b2s_compress(S, in);
      in += B2S_BLOCKBYTES;
      inlen -= B2S_BLOCKBYTES;
    }
  }
  memcpy(S->buf + S->buflen, in, inlen);
  S->buflen += inlen;
}

static void b2s_final(dm_blake2s_state *S, uint8_t *out, size_t outlen) {
  uint8_t buffer[B2S_OUTBYTES] = {0};
  b2s_inc_counter(S, (uint32_t)S->buflen);
  S->f[0] = 0xFFFFFFFFUL;
  if (S->last_node) S->f[1] = 0xFFFFFFFFUL;
  memset(S->buf + S->buflen, 0, B2S_BLOCKBYTES - S->buflen);
  b2s_compress(S, S->buf);
  for (int i = 0; i < 8; i++) store32(buffer + i * 4, S->h[i]);
  memcpy(out, buffer, outlen);
}

int dm_blake2sp_init(dm_blake2sp_state *S, size_t outlen) {
  if (!outlen || outlen > B2S_OUTBYTES) return -1;
  memset(S->buf, 0, sizeof(S->buf));
  S->buflen = 0;
  S->outlen = outlen;
  b2s_init_param(S->R, outlen, 2, B2SP_DEGREE, 0, 1, B2S_OUTBYTES, 1);
  for (int i = 0; i < B2SP_DEGREE; i++) {
    b2s_init_param(S->S[i], B2S_OUTBYTES, 2, B2SP_DEGREE, (uint32_t)i, 0,
                   B2S_OUTBYTES, i == B2SP_DEGREE - 1);
  }
  return 0;
}

int dm_blake2sp_update(dm_blake2sp_state *S, const void *pin, size_t inlen) {
  const uint8_t *in = (const uint8_t *)pin;
  size_t left = S->buflen;
  size_t fill = sizeof(S->buf) - left;
  if (left && inlen >= fill) {
    memcpy(S->buf + left, in, fill);
    for (int i = 0; i < B2SP_DEGREE; i++)
      b2s_update(S->S[i], S->buf + i * B2S_BLOCKBYTES, B2S_BLOCKBYTES);
    in += fill;
    inlen -= fill;
    left = 0;
  }
  while (inlen >= B2SP_DEGREE * B2S_BLOCKBYTES) {
    for (int i = 0; i < B2SP_DEGREE; i++)
      b2s_update(S->S[i], in + i * B2S_BLOCKBYTES, B2S_BLOCKBYTES);
    in += B2SP_DEGREE * B2S_BLOCKBYTES;
    inlen -= B2SP_DEGREE * B2S_BLOCKBYTES;
  }
  if (inlen > 0) {
    memcpy(S->buf + left, in, inlen);
    left += inlen;
  }
  S->buflen = left;
  return 0;
}

int dm_blake2sp_final(dm_blake2sp_state *S, void *out, size_t outlen) {
  uint8_t hash[B2SP_DEGREE][B2S_OUTBYTES];
  for (int i = 0; i < B2SP_DEGREE; i++) {
    if (S->buflen > (size_t)i * B2S_BLOCKBYTES) {
      size_t left = S->buflen - (size_t)i * B2S_BLOCKBYTES;
      if (left > B2S_BLOCKBYTES) left = B2S_BLOCKBYTES;
      b2s_update(S->S[i], S->buf + (size_t)i * B2S_BLOCKBYTES, left);
    }
    b2s_final(S->S[i], hash[i], B2S_OUTBYTES);
  }
  for (int i = 0; i < B2SP_DEGREE; i++) {
    b2s_update(S->R, hash[i], B2S_OUTBYTES);
  }
  b2s_final(S->R, (uint8_t *)out, outlen);
  return 0;
}
