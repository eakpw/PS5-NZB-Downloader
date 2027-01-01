#include <zlib.h>

#include "crc32.h"

unsigned long
crc32_init(void) {
  return (unsigned long)crc32_z(0L, Z_NULL, 0);
}

unsigned long
crc32_update(unsigned long crc, const unsigned char *data, size_t len) {
  if (!data || len == 0) return crc;
  return (unsigned long)crc32_z((uLong)crc, (const Bytef *)data, (z_size_t)len);
}

unsigned long
crc32_final(unsigned long crc) {
  return crc;
}
