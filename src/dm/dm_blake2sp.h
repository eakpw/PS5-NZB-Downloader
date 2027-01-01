#ifndef DM_BLAKE2SP_H
#define DM_BLAKE2SP_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
  uint32_t h[8];
  uint32_t t[2];
  uint32_t f[2];
  uint8_t  buf[64];
  size_t   buflen;
  size_t   outlen;
  uint8_t  last_node;
} dm_blake2s_state;

typedef struct {
  dm_blake2s_state S[8][1];
  dm_blake2s_state R[1];
  uint8_t          buf[8 * 64];
  size_t           buflen;
  size_t           outlen;
} dm_blake2sp_state;

int dm_blake2sp_init(dm_blake2sp_state *S, size_t outlen);
int dm_blake2sp_update(dm_blake2sp_state *S, const void *in, size_t inlen);
int dm_blake2sp_final(dm_blake2sp_state *S, void *out, size_t outlen);

#endif /* DM_BLAKE2SP_H */
