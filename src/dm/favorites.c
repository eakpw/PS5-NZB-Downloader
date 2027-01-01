#include "favorites.h"
#include "dm_compat.h"
#include "fs.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_FAVS 20

static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static char g_file[FS_PATH_MAX];
static char g_favs[MAX_FAVS][FS_PATH_MAX];
static int g_n = 0;

static void save_locked(void) {
  if (!g_file[0]) return;
  jb_t b;
  jb_init(&b);
  jb_printf(&b, "{\"favorites\":[");
  for (int i = 0; i < g_n; i++) {
    if (i) jb_printf(&b, ",");
    jb_str(&b, g_favs[i]);
  }
  jb_printf(&b, "]}\n");
  char tmp[FS_PATH_MAX + 8];
  snprintf(tmp, sizeof(tmp), "%s.tmp", g_file);
  FILE *f = fopen(tmp, "wb");
  int ok = f && !b.failed && fwrite(b.buf, 1, b.len, f) == b.len;
  if (f && fclose(f) != 0) ok = 0;
  if (!ok || rename(tmp, g_file) != 0) log_line("favorites: not saved");
  jb_free(&b);
}

void favorites_init(const char *state_dir) {
  pthread_mutex_lock(&g_mu);
  snprintf(g_file, sizeof(g_file), "%s/favorites.json", state_dir);
  g_n = 0;
  FILE *f = fopen(g_file, "rb");
  if (f) {
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz > 0 && sz < 65536) {
      char *buf = malloc((size_t)sz + 1);
      if (buf) {
        size_t got = fread(buf, 1, (size_t)sz, f);
        buf[got] = 0;
        const char *arr = json_get(buf, "favorites");
        const char *item = NULL;
        while (arr && g_n < MAX_FAVS && (arr = json_next(arr, &item)) != NULL) {
          char p[FS_PATH_MAX];
          if (json_str_at(item, p, sizeof(p)) && p[0] == '/') {
            snprintf(g_favs[g_n++], FS_PATH_MAX, "%s", p);
          }
        }
        free(buf);
      }
    }
    fclose(f);
  }
  pthread_mutex_unlock(&g_mu);
}

int favorites_set_json(const char *json_array, char *err, size_t errn) {
  if (!json_array || *json_array != '[') {
    snprintf(err, errn, "favorites array is required");
    return 0;
  }
  char next[MAX_FAVS][FS_PATH_MAX];
  int n = 0;
  const char *p = json_array, *item = NULL;
  while (n < MAX_FAVS && (p = json_next(p, &item)) != NULL) {
    char raw[FS_PATH_MAX], real[FS_PATH_MAX];
    if (!json_str_at(item, raw, sizeof(raw)) || !raw[0]) continue;
    if (!fs_resolve(raw, real, sizeof(real))) continue;
    int dup = 0;
    for (int i = 0; i < n; i++) {
      if (!strcmp(next[i], real)) { dup = 1; break; }
    }
    if (!dup) snprintf(next[n++], FS_PATH_MAX, "%s", real);
  }
  pthread_mutex_lock(&g_mu);
  g_n = n;
  for (int i = 0; i < n; i++) memcpy(g_favs[i], next[i], FS_PATH_MAX);
  save_locked();
  pthread_mutex_unlock(&g_mu);
  return 1;
}

void favorites_json_array(jb_t *b) {
  pthread_mutex_lock(&g_mu);
  jb_printf(b, "[");
  for (int i = 0; i < g_n; i++) {
    if (i) jb_printf(b, ",");
    jb_str(b, g_favs[i]);
  }
  jb_printf(b, "]");
  pthread_mutex_unlock(&g_mu);
}
