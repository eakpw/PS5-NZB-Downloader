/* Registers a completed job's output with shadowmount's manual mount
 * list (/data/shadowmount/manual.lst). Recursively searches dest_dir for
 * a PS5 game folder (sce_sys/param.json) or mountable image
 * (.ffpkg/.exfat/.ffpfs/.ffpfsc), deduplicates against existing lines in
 * manual.lst, appends if new, and sends a PS5 notification.
 *
 * Returns 1 if registered (or already present), 0 if no mountable target
 * was found under dest_dir, -1 on I/O error.
 */
#pragma once

#include <stddef.h>

int shadowmount_register(const char *job_id, const char *dest_dir,
                         char *out_match, size_t out_match_size);
