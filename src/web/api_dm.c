#include "api_dm.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../dm/dm_compat.h"
#include "../dm/dm_extract.h"
#include "../dm/exhistory.h"
#include "../dm/favorites.h"
#include "../dm/fs.h"
#include "../dm/json.h"
#include "../dm/pkg.h"
#include "app_state.h"
#include "httpd.h"
#include "json_util.h"

static enum MHD_Result
respond_jb(struct MHD_Connection *conn, unsigned int status, jb_t *b) {
  struct MHD_Response *resp;
  enum MHD_Result ret = MHD_NO;
  const char *body = (!b->failed && b->buf) ? b->buf : "{\"error\":\"out of memory\"}";
  size_t len = (!b->failed && b->buf) ? b->len : strlen(body);

  if (b->failed) status = MHD_HTTP_INTERNAL_SERVER_ERROR;

  resp = MHD_create_response_from_buffer(len, (void *)body, MHD_RESPMEM_MUST_COPY);
  if (resp) {
    MHD_add_response_header(resp, MHD_HTTP_HEADER_CONTENT_TYPE, "application/json; charset=utf-8");
    MHD_add_response_header(resp, "Cache-Control", "no-store");
    ret = httpd_queue_response(conn, status, resp);
    MHD_destroy_response(resp);
  }
  return ret;
}

static enum MHD_Result
respond_ok_err(struct MHD_Connection *conn, int ok, const char *err) {
  jb_t b;
  jb_init(&b);
  if (ok) {
    jb_printf(&b, "{\"ok\":true}");
  } else {
    jb_printf(&b, "{\"ok\":false,\"error\":");
    jb_str(&b, (err && err[0]) ? err : "request failed");
    jb_printf(&b, "}");
  }
  enum MHD_Result ret = respond_jb(conn, ok ? MHD_HTTP_OK : MHD_HTTP_BAD_REQUEST, &b);
  jb_free(&b);
  return ret;
}

static char *
copy_body_nul(const char *body, size_t len) {
  char *s = malloc(len + 1);
  if (!s) return NULL;
  if (len && body) memcpy(s, body, len);
  s[len] = 0;
  return s;
}

static int
parse_string_array(const char *arr, char ***out) {
  int cap = 16, n = 0;
  char **list = malloc((size_t)cap * sizeof(*list));
  const char *p = arr, *item = NULL;
  char buf[FS_PATH_MAX];

  if (!list || !arr || *arr != '[') {
    free(list);
    *out = NULL;
    return 0;
  }

  while ((p = json_next(p, &item)) != NULL) {
    if (!json_str_at(item, buf, sizeof(buf))) continue;
    if (n == cap) {
      char **grown = realloc(list, (size_t)(cap * 2) * sizeof(*list));
      if (!grown) break;
      list = grown;
      cap *= 2;
    }
    list[n] = strdup(buf);
    if (!list[n]) break;
    n++;
  }
  *out = list;
  return n;
}

static void
free_string_array(char **list, int n) {
  for (int i = 0; i < n; i++) free(list[i]);
  free(list);
}

enum MHD_Result
api_dm_state(struct MHD_Connection *conn) {
  char ip[64] = "", fw[32] = "", out_dir[512] = "";
  jb_t b;

  local_ipv4(ip, sizeof(ip));
  console_firmware(fw, sizeof(fw));
  config_lock();
  snprintf(out_dir, sizeof(out_dir), "%s", g_app.config.storage.output_dir);
  config_unlock();

  jb_init(&b);
  jb_printf(&b, "{\"version\":");
  jb_str(&b, PSDM_VERSION);
  jb_printf(&b, ",\"fw\":");
  jb_str(&b, fw);
  jb_printf(&b, ",\"lang\":");
  jb_str(&b, ui_lang_code());
  jb_printf(&b, ",\"ip\":");
  jb_str(&b, ip);
  jb_printf(&b, ",\"port\":4202,\"default_dir\":");
  jb_str(&b, out_dir[0] ? out_dir : "/data/nzb-downloader/downloads");
  jb_printf(&b, ",\"favorites\":");
  favorites_json_array(&b);
  jb_printf(&b, ",");
  fs_job_json(&b);
  jb_printf(&b, "}");

  enum MHD_Result ret = respond_jb(conn, MHD_HTTP_OK, &b);
  jb_free(&b);
  return ret;
}

enum MHD_Result
api_dm_favorites_post(struct MHD_Connection *conn, const char *body, size_t body_len) {
  char *s = copy_body_nul(body, body_len);
  char err[192] = "";
  int ok = 0;
  if (s) {
    ok = favorites_set_json(json_get(s, "favorites"), err, sizeof(err));
    free(s);
  }
  return respond_ok_err(conn, ok, err);
}

enum MHD_Result
api_dm_fs_get(struct MHD_Connection *conn, const char *rest) {
  jb_t b;
  char err[192] = "";
  enum MHD_Result ret;

  jb_init(&b);
  if (!strcmp(rest, "roots")) {
    fs_roots_json(&b);
    ret = respond_jb(conn, MHD_HTTP_OK, &b);
  } else if (!strcmp(rest, "list")) {
    const char *path = MHD_lookup_connection_value(conn, MHD_GET_ARGUMENT_KIND, "path");
    if (!path || !path[0] || !fs_list_json(path, &b, err, sizeof(err))) {
      ret = respond_ok_err(conn, 0, err[0] ? err : "path is required");
    } else {
      ret = respond_jb(conn, MHD_HTTP_OK, &b);
    }
  } else {
    ret = json_respond_error(conn, MHD_HTTP_NOT_FOUND, "unknown fs route");
  }
  jb_free(&b);
  return ret;
}

enum MHD_Result
api_dm_fs_post(struct MHD_Connection *conn, const char *rest, const char *body, size_t body_len) {
  char err[192] = "", path[FS_PATH_MAX], name[256], to[FS_PATH_MAX], op[16];
  char *s = copy_body_nul(body, body_len);
  int ok = 0;

  if (!s) return respond_ok_err(conn, 0, "out of memory");

  if (!strcmp(rest, "mkdir")) {
    ok = json_str(s, "path", path, sizeof(path)) && fs_mkdir(path, err, sizeof(err));
  } else if (!strcmp(rest, "rename")) {
    ok = json_str(s, "path", path, sizeof(path)) &&
         json_str(s, "name", name, sizeof(name)) &&
         fs_rename(path, name, err, sizeof(err));
  } else if (!strcmp(rest, "paste")) {
    char **list = NULL;
    int n = parse_string_array(json_get(s, "from"), &list);
    ok = json_str(s, "op", op, sizeof(op)) &&
         json_str(s, "to", to, sizeof(to)) &&
         (!strcmp(op, "copy") || !strcmp(op, "move")) &&
         fs_paste(!strcmp(op, "move"), (const char *const *)list, n, to, err, sizeof(err));
    free_string_array(list, n);
    if (!ok && !err[0]) snprintf(err, sizeof(err), "op, from and to are required");
  } else if (!strcmp(rest, "delete")) {
    char **list = NULL;
    int n = parse_string_array(json_get(s, "paths"), &list);
    ok = fs_delete((const char *const *)list, n, err, sizeof(err));
    free_string_array(list, n);
  } else if (!strcmp(rest, "extract")) {
    char pw[256] = "";
    json_str(s, "password", pw, sizeof(pw));
    ok = json_str(s, "path", path, sizeof(path)) &&
         json_str(s, "to", to, sizeof(to)) &&
         extract_start(path, to, pw, json_bool(s, "subfolder", 1),
                       json_bool(s, "delete", 0), err, sizeof(err));
    memset(pw, 0, sizeof(pw));
    if (!ok && !err[0]) snprintf(err, sizeof(err), "path and to are required");
  } else if (!strcmp(rest, "job/cancel")) {
    fs_job_cancel();
    ok = 1;
  } else {
    free(s);
    return json_respond_error(conn, MHD_HTTP_NOT_FOUND, "unknown fs action");
  }

  free(s);
  return respond_ok_err(conn, ok, err);
}

enum MHD_Result
api_dm_extractions_get(struct MHD_Connection *conn) {
  jb_t b;
  jb_init(&b);
  exhist_json(&b);
  enum MHD_Result ret = respond_jb(conn, MHD_HTTP_OK, &b);
  jb_free(&b);
  return ret;
}

enum MHD_Result
api_dm_extractions_delete(struct MHD_Connection *conn, const char *id_str) {
  return respond_ok_err(conn, exhist_remove(atoi(id_str)), "not found");
}

enum MHD_Result
api_dm_pkg_get(struct MHD_Connection *conn, const char *rest) {
  if (!rest || !rest[0]) {
    jb_t b;
    jb_init(&b);
    pkg_json(&b);
    enum MHD_Result ret = respond_jb(conn, MHD_HTTP_OK, &b);
    jb_free(&b);
    return ret;
  }

  if (!strcmp(rest, "icon")) {
    const char *path = MHD_lookup_connection_value(conn, MHD_GET_ARGUMENT_KIND, "path");
    size_t len = 0;
    unsigned char *png = (path && path[0]) ? pkg_icon(path, &len) : NULL;
    if (!png || len == 0) {
      free(png);
      return json_respond_error(conn, MHD_HTTP_NOT_FOUND, "no icon");
    }
    struct MHD_Response *resp = MHD_create_response_from_buffer(len, png, MHD_RESPMEM_MUST_FREE);
    if (!resp) {
      free(png);
      return MHD_NO;
    }
    MHD_add_response_header(resp, MHD_HTTP_HEADER_CONTENT_TYPE, "image/png");
    MHD_add_response_header(resp, "Cache-Control", "max-age=86400");
    enum MHD_Result ret = httpd_queue_response(conn, MHD_HTTP_OK, resp);
    MHD_destroy_response(resp);
    return ret;
  }

  if (!strcmp(rest, "games")) {
    const char *dir = MHD_lookup_connection_value(conn, MHD_GET_ARGUMENT_KIND, "dir");
    if (!dir || !dir[0]) dir = MHD_lookup_connection_value(conn, MHD_GET_ARGUMENT_KIND, "path");
    jb_t b;
    jb_init(&b);
    if (dir && dir[0]) pkg_games_json(dir, &b);
    else jb_printf(&b, "{\"games\":[]}");
    enum MHD_Result ret = respond_jb(conn, MHD_HTTP_OK, &b);
    jb_free(&b);
    return ret;
  }

  return json_respond_error(conn, MHD_HTTP_NOT_FOUND, "unknown pkg route");
}

enum MHD_Result
api_dm_pkg_post(struct MHD_Connection *conn, const char *rest, const char *body, size_t body_len) {
  char err[192] = "", path[FS_PATH_MAX];
  char *s = copy_body_nul(body, body_len);
  if (!s) return respond_ok_err(conn, 0, "out of memory");

  if (!strcmp(rest, "install")) {
    int ok = json_str(s, "path", path, sizeof(path)) && pkg_install(path, err, sizeof(err));
    free(s);
    return respond_ok_err(conn, ok, err[0] ? err : "path is required");
  }

  if (!strcmp(rest, "check")) {
    jb_t b;
    jb_init(&b);
    int ok = json_str(s, "path", path, sizeof(path)) && pkg_check(path, &b, err, sizeof(err));
    free(s);
    enum MHD_Result ret = ok ? respond_jb(conn, MHD_HTTP_OK, &b)
                             : respond_ok_err(conn, 0, err[0] ? err : "path is required");
    jb_free(&b);
    return ret;
  }

  if (!strcmp(rest, "scan")) {
    free(s);
    pkg_scan();
    return respond_ok_err(conn, 1, NULL);
  }

  free(s);
  return json_respond_error(conn, MHD_HTTP_NOT_FOUND, "unknown pkg action");
}

enum MHD_Result
api_dm_pkg_delete(struct MHD_Connection *conn, const char *id_str) {
  return respond_ok_err(conn, pkg_remove(atoi(id_str)), "the PS5 is installing it");
}
