#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../log/log.h"
#include "../storage/paths.h"
#include "config.h"

static void
trim(char *s) {
  char *start = s;
  size_t len;

  while (*start && isspace((unsigned char)*start)) start++;
  len = strlen(start);
  while (len > 0 && isspace((unsigned char)start[len - 1])) len--;

  memmove(s, start, len);
  s[len] = 0;
}

static void
strip_eol(char *s) {
  size_t len = strlen(s);
  while (len > 0 && (s[len - 1] == '\n' || s[len - 1] == '\r')) {
    s[--len] = 0;
  }
}

void
app_config_set_defaults(app_config_t *cfg) {
  memset(cfg, 0, sizeof *cfg);

  snprintf(cfg->nntp.port, sizeof cfg->nntp.port, "%s", "563");
  cfg->nntp.tls               = 1;
  cfg->nntp.max_connections   = 4;

  /* Fixed, not user-configurable -- tuning these turned out to be a footgun. */
  cfg->nntp.connect_timeout_sec = 60;
  cfg->nntp.read_timeout_sec    = 15;
  cfg->nntp.retry_count         = 5;

  cfg->queue.max_retries        = 3;

  /* temp_dir lives on /data (internal, always present): in-progress downloads
   * are app working state, not the large final media output_dir holds, which
   * stays on external storage /mnt/usb0. */
  snprintf(cfg->storage.output_dir, sizeof cfg->storage.output_dir, "%s", "/data/games");
  snprintf(cfg->storage.temp_dir,   sizeof cfg->storage.temp_dir,   "%s", "/data/nzb-downloader/incomplete");
  cfg->storage.write_cache_mb = 128;
}

static void
apply_kv(app_config_t *cfg, const char *key, const char *val) {
  if      (!strcmp(key, "host")) snprintf(cfg->nntp.host, sizeof cfg->nntp.host, "%s", val);
  else if (!strcmp(key, "port")) snprintf(cfg->nntp.port, sizeof cfg->nntp.port, "%s", val);
  else if (!strcmp(key, "ssl") || !strcmp(key, "tls")) cfg->nntp.tls = atoi(val) ? 1 : 0;
  else if (!strcmp(key, "user")) snprintf(cfg->nntp.user, sizeof cfg->nntp.user, "%s", val);
  else if (!strcmp(key, "pass") || !strcmp(key, "password")) snprintf(cfg->nntp.pass, sizeof cfg->nntp.pass, "%s", val);
  else if (!strcmp(key, "max_connections")) cfg->nntp.max_connections = atoi(val);
  /* connect_timeout/read_timeout/retry_count are fixed in
   * app_config_set_defaults(), not settable here. */
  else if (!strcmp(key, "output_dir"))  snprintf(cfg->storage.output_dir,  sizeof cfg->storage.output_dir,  "%s", val);
  else if (!strcmp(key, "temp_dir"))    snprintf(cfg->storage.temp_dir,    sizeof cfg->storage.temp_dir,    "%s", val);
  else if (!strcmp(key, "write_cache_mb")) cfg->storage.write_cache_mb = atoi(val);
  else if (!strcmp(key, "max_retries")) cfg->queue.max_retries = atoi(val);
  else log_warn("config: ignoring unknown key '%s'", key);
}

int
app_config_load(const char *path, app_config_t *cfg) {
  char line[1024];
  FILE *f;

  app_config_set_defaults(cfg);

  if (!(f = fopen(path, "r"))) {
    log_error("config: fopen(%s): %s", path, strerror(errno));
    return -1;
  }

  while (fgets(line, sizeof line, f)) {
    char *key, *val, *eq;

    strip_eol(line);
    key = line;
    while (*key && isspace((unsigned char)*key)) key++;
    if (key[0] == 0 || key[0] == '#') continue;

    if (!(eq = strchr(key, '='))) continue;
    *eq = 0;
    val = eq + 1;
    trim(key);
    if (strcmp(key, "pass") != 0 && strcmp(key, "password") != 0) {
      trim(val);
    }

    apply_kv(cfg, key, val);
  }
  fclose(f);

  if (cfg->nntp.host[0] == 0) {
    log_error("config %s is missing 'host'", path);
    return -1;
  }
  if (cfg->nntp.port[0] == 0) {
    snprintf(cfg->nntp.port, sizeof cfg->nntp.port, "%s", cfg->nntp.tls ? "563" : "119");
  }
  if (cfg->nntp.max_connections < 1) cfg->nntp.max_connections = 1;
  if (cfg->nntp.max_connections > 100) cfg->nntp.max_connections = 100;
  if (cfg->storage.write_cache_mb < 0) cfg->storage.write_cache_mb = 0;
  if (cfg->storage.write_cache_mb > 256) cfg->storage.write_cache_mb = 256;
  if (cfg->queue.max_retries < 0) cfg->queue.max_retries = 0;
  if (cfg->queue.max_retries > 10) cfg->queue.max_retries = 10;

  return 0;
}

int
app_config_save(const char *path, const app_config_t *cfg) {
  char tmp_path[600], dir[512];
  const char *slash;
  FILE *f;

  if (!path || !path[0]) return -1;

  if ((slash = strrchr(path, '/')) && slash > path) {
    size_t dlen = (size_t)(slash - path);
    if (dlen >= sizeof dir) dlen = sizeof dir - 1;
    memcpy(dir, path, dlen);
    dir[dlen] = 0;
    mkdir_p(dir, 0755);
  }

  snprintf(tmp_path, sizeof tmp_path, "%s.tmp", path);
  if (!(f = fopen(tmp_path, "w"))) {
    log_error("config: fopen(%s) for write: %s", tmp_path, strerror(errno));
    return -1;
  }

  fprintf(f, "host=%s\n", cfg->nntp.host);
  fprintf(f, "port=%s\n", cfg->nntp.port);
  fprintf(f, "ssl=%d\n", cfg->nntp.tls ? 1 : 0);
  fprintf(f, "user=%s\n", cfg->nntp.user);
  fprintf(f, "pass=%s\n", cfg->nntp.pass);
  fprintf(f, "max_connections=%d\n", cfg->nntp.max_connections);
  fprintf(f, "output_dir=%s\n", cfg->storage.output_dir);
  fprintf(f, "temp_dir=%s\n", cfg->storage.temp_dir);
  fprintf(f, "write_cache_mb=%d\n", cfg->storage.write_cache_mb);
  fprintf(f, "max_retries=%d\n", cfg->queue.max_retries);

  if (ferror(f) || fflush(f) != 0) {
    log_error("config: write(%s): %s", tmp_path, strerror(errno));
    fclose(f);
    remove(tmp_path);
    return -1;
  }
  if (fclose(f) != 0) {
    log_error("config: fclose(%s): %s", tmp_path, strerror(errno));
    remove(tmp_path);
    return -1;
  }
  if (rename(tmp_path, path) != 0) {
    log_error("config: rename(%s -> %s): %s", tmp_path, path, strerror(errno));
    remove(tmp_path);
    return -1;
  }
  return 0;
}

app_config_t
app_config_redacted(const app_config_t *cfg) {
  app_config_t out = *cfg;
  out.nntp.pass[0] = 0;
  return out;
}
