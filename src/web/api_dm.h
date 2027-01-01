#pragma once

#include <stddef.h>
#include <microhttpd.h>

enum MHD_Result api_dm_state(struct MHD_Connection *conn);
enum MHD_Result api_dm_favorites_post(struct MHD_Connection *conn, const char *body, size_t body_len);

enum MHD_Result api_dm_fs_get(struct MHD_Connection *conn, const char *rest);
enum MHD_Result api_dm_fs_post(struct MHD_Connection *conn, const char *rest, const char *body, size_t body_len);

enum MHD_Result api_dm_extractions_get(struct MHD_Connection *conn);
enum MHD_Result api_dm_extractions_delete(struct MHD_Connection *conn, const char *id_str);

enum MHD_Result api_dm_pkg_get(struct MHD_Connection *conn, const char *rest);
enum MHD_Result api_dm_pkg_post(struct MHD_Connection *conn, const char *rest, const char *body, size_t body_len);
enum MHD_Result api_dm_pkg_delete(struct MHD_Connection *conn, const char *id_str);
