/* Async sequential coalescing RAM write cache for high-throughput NZB
 * downloads (inspired by PS5-Download-Manager's large sequential disk
 * bursts).
 *
 * NNTP worker threads hand off decoded yEnc segment buffers zero-copy via
 * write_cache_submit(). A single dedicated writer thread orders segments per
 * file by byte offset, coalesces contiguous runs into 1-4 MiB sequential
 * pwrite() bursts, and closes each file descriptor as soon as its segments
 * finish. This avoids both 100-thread vnode contention and PS5 exFAT
 * synchronous zero-fill stalls caused by out-of-order writes past EOF.
 */
#pragma once

#include <stddef.h>
#include <sys/types.h>

typedef struct write_cache write_cache_t;
typedef void (*write_cache_bytes_cb)(size_t written_bytes);
typedef void (*write_cache_complete_cb)(void *context);

/* Creates a write cache covering file_count files with a RAM budget of
 * max_bytes (minimum 4 MiB enforced internally) and starts its writer thread.
 * on_written (may be NULL) is called after each successful write.
 * on_complete is called for each successfully written buffer with a non-NULL context.
 * Returns NULL on OOM or thread creation failure. */
write_cache_t *write_cache_create(size_t file_count, size_t max_bytes,
                                  write_cache_bytes_cb on_written,
                                  write_cache_complete_cb on_complete);

/* Registers the on-disk path for file_idx (0 <= file_idx < file_count).
 * Must be called before submitting segments for file_idx. */
void write_cache_register_file(write_cache_t *wc, size_t file_idx, const char *path);

/* Submits a heap-allocated decoded segment buffer [offset, offset+len) for
 * file_idx. Always takes ownership of data (frees it on len==0 or error).
 * Blocks on backpressure if the cache has reached max_bytes.
 * completion_ctx is borrowed until write_cache_finish() returns.
 * Returns 0 on success, -1 if file_idx already hit a fatal I/O error or OOM. */
int write_cache_submit(write_cache_t *wc, size_t file_idx, off_t offset,
                       unsigned char *data, size_t len, void *completion_ctx);

/* Signals that no further segments will be submitted for file_idx, letting
 * the writer flush any remaining post-gap segments and close the file. */
void write_cache_file_done(write_cache_t *wc, size_t file_idx);

/* Returns non-zero if file_idx (or any file if file_idx >= file_count) has
 * encountered a fatal open/write error. */
int write_cache_file_failed(write_cache_t *wc, size_t file_idx);

/* Flushes all buffered segments, closes all open file descriptors, joins the
 * writer thread, and frees wc. Returns 0 if all writes succeeded, -1 if any
 * open/write error occurred. */
int write_cache_finish(write_cache_t *wc);
