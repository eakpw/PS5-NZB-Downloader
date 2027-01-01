#include <stdio.h>
#include <string.h>

#include "../log/log.h"
#include "../nntp/nntp_conn.h"
#include "api.h"
#include "app_state.h"
#include "json_util.h"

static cJSON *
config_to_json(const app_config_t *cfg, int has_password) {
  cJSON *root = cJSON_CreateObject();
  cJSON *nntp = cJSON_CreateObject();
  cJSON *storage = cJSON_CreateObject();
  cJSON *queue = cJSON_CreateObject();

  cJSON_AddStringToObject(nntp, "host", cfg->nntp.host);
  cJSON_AddStringToObject(nntp, "port", cfg->nntp.port);
  cJSON_AddBoolToObject(nntp, "tls", cfg->nntp.tls);
  cJSON_AddStringToObject(nntp, "user", cfg->nntp.user);
  /* password value is never echoed back -- expose has_password so the UI can
   * clearly indicate whether credentials are stored on disk. */
  cJSON_AddBoolToObject(nntp, "has_password", has_password);
  cJSON_AddNumberToObject(nntp, "max_connections", cfg->nntp.max_connections);
  /* connect_timeout_sec/read_timeout_sec/retry_count are fixed constants
   * (see app_config_set_defaults()), not part of the Settings page --
   * intentionally not exposed here. */

  cJSON_AddStringToObject(storage, "output_dir", cfg->storage.output_dir);
  cJSON_AddStringToObject(storage, "temp_dir", cfg->storage.temp_dir);
  cJSON_AddNumberToObject(storage, "write_cache_mb", cfg->storage.write_cache_mb);

  cJSON_AddNumberToObject(queue, "max_retries", cfg->queue.max_retries);

  cJSON_AddItemToObject(root, "nntp", nntp);
  cJSON_AddItemToObject(root, "storage", storage);
  cJSON_AddItemToObject(root, "queue", queue);

  return root;
}

enum MHD_Result
api_config_get(struct MHD_Connection *conn) {
  app_config_t redacted;
  int has_password;

  config_lock();
  has_password = g_app.config.nntp.pass[0] != 0;
  redacted = app_config_redacted(&g_app.config);
  config_unlock();

  return json_respond(conn, MHD_HTTP_OK, config_to_json(&redacted, has_password));
}

static void
apply_string(cJSON *obj, const char *key, char *dest, size_t dest_size) {
  cJSON *v = cJSON_GetObjectItemCaseSensitive(obj, key);
  if (cJSON_IsString(v)) snprintf(dest, dest_size, "%s", v->valuestring);
}

static void
apply_int(cJSON *obj, const char *key, int *dest) {
  cJSON *v = cJSON_GetObjectItemCaseSensitive(obj, key);
  if (cJSON_IsNumber(v)) *dest = v->valueint;
  else if (cJSON_IsBool(v)) *dest = cJSON_IsTrue(v);
}

static void
apply_nntp_password(cJSON *nntp, char *dest, size_t dest_size) {
  cJSON *clear = cJSON_GetObjectItemCaseSensitive(nntp, "clear_password");
  cJSON *password = cJSON_GetObjectItemCaseSensitive(nntp, "password");

  if (!password) password = cJSON_GetObjectItemCaseSensitive(nntp, "pass");

  if (cJSON_IsBool(clear) && cJSON_IsTrue(clear)) {
    dest[0] = 0;
  }
  /* Only overwrite the password if the client sent a non-empty one --
   * config_to_json() never returns the real value, so the form field
   * round-trips empty unless the user is deliberately changing it. */
  if (cJSON_IsString(password) && password->valuestring[0]) {
    snprintf(dest, dest_size, "%s", password->valuestring);
  }
}

enum MHD_Result
api_config_post(struct MHD_Connection *conn, const char *body, size_t body_len) {
  cJSON *root, *nntp, *storage, *queue;
  app_config_t updated, redacted;
  int nntp_changed, has_password, save_rc;

  if (!body || body_len == 0) {
    return json_respond_error(conn, MHD_HTTP_BAD_REQUEST, "empty request body");
  }

  if (!(root = cJSON_ParseWithLength(body, body_len))) {
    return json_respond_error(conn, MHD_HTTP_BAD_REQUEST, "invalid JSON");
  }

  config_lock();
  updated = g_app.config;
  config_unlock();

  if ((nntp = cJSON_GetObjectItemCaseSensitive(root, "nntp"))) {
    apply_string(nntp, "host", updated.nntp.host, sizeof updated.nntp.host);
    apply_string(nntp, "port", updated.nntp.port, sizeof updated.nntp.port);
    apply_int(nntp, "tls", &updated.nntp.tls);
    updated.nntp.tls = updated.nntp.tls ? 1 : 0;
    apply_string(nntp, "user", updated.nntp.user, sizeof updated.nntp.user);
    apply_int(nntp, "max_connections", &updated.nntp.max_connections);
    apply_nntp_password(nntp, updated.nntp.pass, sizeof updated.nntp.pass);
  }

  if ((storage = cJSON_GetObjectItemCaseSensitive(root, "storage"))) {
    apply_string(storage, "output_dir", updated.storage.output_dir, sizeof updated.storage.output_dir);
    apply_string(storage, "temp_dir", updated.storage.temp_dir, sizeof updated.storage.temp_dir);
    apply_int(storage, "write_cache_mb", &updated.storage.write_cache_mb);
  }

  if ((queue = cJSON_GetObjectItemCaseSensitive(root, "queue"))) {
    apply_int(queue, "max_retries", &updated.queue.max_retries);
  }

  cJSON_Delete(root);

  if (updated.nntp.port[0] == 0) {
    snprintf(updated.nntp.port, sizeof updated.nntp.port, "%s", updated.nntp.tls ? "563" : "119");
  }
  if (updated.nntp.max_connections < 1) updated.nntp.max_connections = 1;
  if (updated.nntp.max_connections > 100) updated.nntp.max_connections = 100;
  if (updated.storage.write_cache_mb < 0) updated.storage.write_cache_mb = 0;
  if (updated.storage.write_cache_mb > 256) updated.storage.write_cache_mb = 256;
  if (updated.queue.max_retries < 0) updated.queue.max_retries = 0;
  if (updated.queue.max_retries > 10) updated.queue.max_retries = 10;

  config_lock();
  /* memcmp is safe: nntp_config_t is plain fixed-size fields, no pointers.
   * Avoids rebuilding the pool when only storage/queue settings changed. */
  nntp_changed = memcmp(&g_app.config.nntp, &updated.nntp, sizeof updated.nntp) != 0;
  save_rc = app_config_save(g_app.config_path, &updated);
  if (save_rc == 0) {
    g_app.config = updated;
    if (nntp_changed) g_app.pool_reload_needed = 1;
  }
  has_password = g_app.config.nntp.pass[0] != 0;
  redacted = app_config_redacted(&g_app.config);
  config_unlock();

  if (save_rc < 0) {
    return json_respond_error(conn, MHD_HTTP_INTERNAL_SERVER_ERROR,
                              "could not save configuration file to disk");
  }

  /* Applied by app_reload_pool_if_needed(), called between jobs (never
   * mid-download, see app_state.h). */
  if (nntp_changed) {
    log_info("api_config: NNTP settings saved (%s:%s, tls=%d, user=%s, pass=%s, conns=%d) - pool will rebuild",
             updated.nntp.host, updated.nntp.port, updated.nntp.tls,
             updated.nntp.user[0] ? updated.nntp.user : "(none)",
             has_password ? "set" : "empty",
             updated.nntp.max_connections);
  }

  return json_respond(conn, MHD_HTTP_OK, config_to_json(&redacted, has_password));
}

enum MHD_Result
api_config_test(struct MHD_Connection *conn, const char *body, size_t body_len) {
  nntp_config_t nntp;
  nntp_conn_opts_t opts = {0};
  nntp_conn_t *c;
  char greeting[256] = "";
  cJSON *root = NULL, *resp;

  config_lock();
  nntp = g_app.config.nntp;
  config_unlock();

  if (body && body_len > 0 && (root = cJSON_ParseWithLength(body, body_len))) {
    cJSON *obj = cJSON_GetObjectItemCaseSensitive(root, "nntp");
    if (!obj) obj = root;
    apply_string(obj, "host", nntp.host, sizeof nntp.host);
    apply_string(obj, "port", nntp.port, sizeof nntp.port);
    apply_int(obj, "tls", &nntp.tls);
    nntp.tls = nntp.tls ? 1 : 0;
    apply_string(obj, "user", nntp.user, sizeof nntp.user);
    apply_nntp_password(obj, nntp.pass, sizeof nntp.pass);
    cJSON_Delete(root);
  }

  if (!nntp.host[0]) {
    return json_respond_error(conn, MHD_HTTP_BAD_REQUEST, "NNTP server host is empty");
  }
  if (!nntp.port[0]) {
    snprintf(nntp.port, sizeof nntp.port, "%s", nntp.tls ? "563" : "119");
  }

  opts.host = nntp.host;
  opts.port = nntp.port;
  opts.tls = nntp.tls;
  opts.connect_timeout_sec = 10;
  opts.read_timeout_sec = 10;

  if (!(c = nntp_conn_open(&opts, greeting, sizeof greeting))) {
    char msg[320];
    if (!nntp.tls && (!strcmp(nntp.port, "563") || !strcmp(nntp.port, "443"))) {
      snprintf(msg, sizeof msg,
               "could not connect to %s:%s (TLS is OFF — enable TLS/SSL for port %s)",
               nntp.host, nntp.port, nntp.port);
    } else {
      snprintf(msg, sizeof msg,
               "could not connect to %s:%s (TLS %s)",
               nntp.host, nntp.port, nntp.tls ? "ON" : "OFF");
    }
    return json_respond_error(conn, MHD_HTTP_BAD_GATEWAY, msg);
  }

  if (nntp.user[0]) {
    if (nntp_conn_authenticate(c, nntp.user, nntp.pass) < 0) {
      char msg[320];
      nntp_conn_close(c);
      if (!nntp.pass[0]) {
        snprintf(msg, sizeof msg,
                 "authentication failed for '%s' (no password entered or saved)",
                 nntp.user);
      } else {
        snprintf(msg, sizeof msg,
                 "authentication failed for '%s' (check username and password)",
                 nntp.user);
      }
      return json_respond_error(conn, MHD_HTTP_UNAUTHORIZED, msg);
    }
  }

  nntp_conn_close(c);

  resp = cJSON_CreateObject();
  cJSON_AddBoolToObject(resp, "ok", 1);
  cJSON_AddStringToObject(resp, "host", nntp.host);
  cJSON_AddStringToObject(resp, "port", nntp.port);
  cJSON_AddBoolToObject(resp, "tls", nntp.tls);
  cJSON_AddBoolToObject(resp, "authenticated", nntp.user[0] != 0);
  cJSON_AddStringToObject(resp, "greeting", greeting);
  return json_respond(conn, MHD_HTTP_OK, resp);
}
