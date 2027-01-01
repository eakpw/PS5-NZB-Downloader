#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../log/log.h"
#include "write_cache.h"

#define WC_BURST_SIZE    (4 * 1024 * 1024) /* 4 MiB coalescing bounce buffer */
#define WC_MIN_COALESCE  (1 * 1024 * 1024) /* coalesce contiguous runs to >=1 MiB while active */
#define WC_MIN_BUDGET    (4 * 1024 * 1024) /* floor so a single burst always fits */
#define WC_WRITER_STACK  (512 * 1024)      /* explicit PS5 thread stack size */

typedef struct wc_seg {
  off_t           offset;
  unsigned char  *data;
  size_t          len;
  void           *completion_ctx;
  struct wc_seg  *prev;
  struct wc_seg  *next;
} wc_seg_t;

typedef struct {
  char      *path;
  int        fd;
  off_t      next_off;       /* sequential frontier (starts at existing file size for resume) */
  int        opened;
  int        done_enqueuing;
  int        failed;
  size_t     queued_bytes;
  wc_seg_t  *head;
  wc_seg_t  *tail;
} wc_file_t;

struct write_cache {
  pthread_mutex_t      mu;
  pthread_cond_t       work_cond;
  pthread_cond_t       space_cond;
  pthread_t            thread;
  int                  thread_started;

  wc_file_t           *files;
  size_t               file_count;

  size_t               max_bytes;
  size_t               high_water;
  size_t               used_bytes;
  size_t               queued_count;
  int                  waiters;
  int                  stopping;
  int                  any_error;

  unsigned char       *bounce;
  write_cache_bytes_cb on_written;
  write_cache_complete_cb on_complete;
};

static int
pwrite_all(int fd, const unsigned char *buf, size_t len, off_t off) {
  size_t done = 0;

  while (done < len) {
    ssize_t n = pwrite(fd, buf + done, len - done, off + (off_t)done);
    if (n < 0) {
      if (errno == EINTR) continue;
      return -1;
    }
    if (n == 0) {
      errno = EIO;
      return -1;
    }
    done += (size_t)n;
  }
  return 0;
}

static void
drop_file_queue_locked(write_cache_t *wc, wc_file_t *f) {
  wc_seg_t *s = f->head;

  while (s) {
    wc_seg_t *next = s->next;
    wc->used_bytes -= s->len;
    wc->queued_count--;
    free(s->data);
    free(s);
    s = next;
  }
  f->head = NULL;
  f->tail = NULL;
  f->queued_bytes = 0;
  if (wc->waiters > 0) pthread_cond_broadcast(&wc->space_cond);
}

/* Computes contiguous bytes available starting at f->head (capped at
 * WC_BURST_SIZE). Caller holds wc->mu. */
static size_t
file_contiguous_bytes_locked(const wc_file_t *f) {
  const wc_seg_t *s = f->head;
  off_t cur;
  size_t total = 0;

  if (!s) return 0;
  cur = s->offset;
  while (s && s->offset == cur) {
    if (total > 0 && total + s->len > WC_BURST_SIZE) break;
    total += s->len;
    cur += (off_t)s->len;
    if (total >= WC_BURST_SIZE) break;
    s = s->next;
  }
  return total;
}

/* Picks the next file to flush. Caller holds wc->mu.
 *
 * Priority 1: a file with sequential data ready at/before next_off whose
 *             contiguous run is >= WC_MIN_COALESCE (or the file/cache is
 *             draining / under memory pressure).
 * Priority 2: if no file is sequentially ready, and either a file has
 *             finished enqueuing (missing article left a permanent gap),
 *             stopping is set, waiters > 0, or used_bytes >= high_water,
 *             pick a file to advance past the gap so we never deadlock. */
static ssize_t
pick_file_locked(write_cache_t *wc) {
  size_t i;
  ssize_t best_seq = -1;
  size_t best_seq_run = 0;
  int pressure = wc->stopping || wc->waiters > 0 || wc->used_bytes >= wc->high_water;

  /* First close any finished files whose queue is already empty. */
  for (i = 0; i < wc->file_count; i++) {
    wc_file_t *f = &wc->files[i];
    if (f->failed && f->head) drop_file_queue_locked(wc, f);
    if ((f->done_enqueuing || f->failed) && !f->head && f->fd >= 0) {
      close(f->fd);
      f->fd = -1;
    }
  }

  /* Pass 1: sequentially ready files (head->offset <= next_off). */
  for (i = 0; i < wc->file_count; i++) {
    wc_file_t *f = &wc->files[i];
    size_t run;

    if (!f->head || f->failed) continue;
    if (f->head->offset > f->next_off) continue;

    run = file_contiguous_bytes_locked(f);
    if (run >= WC_MIN_COALESCE || f->done_enqueuing || pressure) {
      if (run > best_seq_run) {
        best_seq = (ssize_t)i;
        best_seq_run = run;
      }
    }
  }
  if (best_seq >= 0) return best_seq;

  /* Pass 2: a file that finished enqueuing with post-gap segments left. */
  for (i = 0; i < wc->file_count; i++) {
    wc_file_t *f = &wc->files[i];
    if (f->head && !f->failed && (f->done_enqueuing || wc->stopping)) {
      return (ssize_t)i;
    }
  }

  /* Pass 3: high-water / blocked producer escape hatch (e.g. missing 430
   * article early in a large file). Pick the file holding the most buffered
   * bytes and flush its lowest-offset contiguous run. */
  if (pressure) {
    ssize_t best_gap = -1;
    size_t best_q = 0;
    for (i = 0; i < wc->file_count; i++) {
      wc_file_t *f = &wc->files[i];
      if (f->head && !f->failed && f->queued_bytes > best_q) {
        best_gap = (ssize_t)i;
        best_q = f->queued_bytes;
      }
    }
    return best_gap;
  }

  return -1;
}

static void *
writer_main(void *arg) {
  write_cache_t *wc = arg;

  for (;;) {
    ssize_t idx;
    wc_file_t *f;
    wc_seg_t *batch, *last;
    off_t write_off;
    size_t write_len = 0;
    unsigned char *direct_buf = NULL;
    size_t direct_len = 0;
    int fd, write_failed;

    pthread_mutex_lock(&wc->mu);
    for (;;) {
      idx = pick_file_locked(wc);
      if (idx >= 0) break;
      if (wc->stopping && wc->queued_count == 0) {
        /* Close any remaining open fds cleanly before exit. */
        for (size_t i = 0; i < wc->file_count; i++) {
          if (wc->files[i].fd >= 0) {
            close(wc->files[i].fd);
            wc->files[i].fd = -1;
          }
        }
        pthread_mutex_unlock(&wc->mu);
        return NULL;
      }
      pthread_cond_wait(&wc->work_cond, &wc->mu);
    }

    f = &wc->files[idx];

    /* Open lazily with wc->mu unlocked so filesystem metadata calls never
     * stall NNTP producers; assign f->fd and f->failed only while locked. */
    if (f->fd < 0) {
      const char *path = f->path;
      int new_fd;
      int saved_errno = 0;

      pthread_mutex_unlock(&wc->mu);
      if (!path) {
        new_fd = -1;
        saved_errno = EINVAL;
      } else {
        new_fd = open(path, O_RDWR | O_CREAT, 0644);
        if (new_fd < 0) saved_errno = errno;
      }
      pthread_mutex_lock(&wc->mu);

      if (new_fd < 0) {
        log_error("write_cache: open(%s): %s", path ? path : "?", strerror(saved_errno));
        f->failed = 1;
        wc->any_error = 1;
        drop_file_queue_locked(wc, f);
        pthread_mutex_unlock(&wc->mu);
        continue;
      }
      f->fd = new_fd;
      f->opened = 1;
      if (!f->head || f->failed) {
        pthread_mutex_unlock(&wc->mu);
        continue;
      }
    }

    fd = f->fd;
    batch = last = f->head;
    write_off = batch->offset;

    /* Decide between zero-copy single-segment pwrite and multi-segment
     * coalescing into the 4 MiB bounce buffer. */
    if (f->head->len >= WC_BURST_SIZE ||
        !f->head->next ||
        f->head->next->offset != f->head->offset + (off_t)f->head->len) {
      wc_seg_t *s = f->head;
      f->head = s->next;
      if (f->head) f->head->prev = NULL;
      else f->tail = NULL;
      f->queued_bytes -= s->len;
      wc->queued_count--;
      direct_buf = s->data;
      direct_len = s->len;
      write_len = s->len;
    } else {
      /* Coalesce contiguous segments up to WC_BURST_SIZE into wc->bounce,
       * freeing their heap buffers immediately so producers can refill RAM
       * while pwrite() runs (double-buffering). */
      off_t cur = write_off;
      size_t popped = 0;

      while (f->head && f->head->offset == cur &&
             write_len + f->head->len <= WC_BURST_SIZE) {
        wc_seg_t *s = f->head;
        f->head = s->next;
        if (f->head) f->head->prev = NULL;
        else f->tail = NULL;

        memcpy(wc->bounce + write_len, s->data, s->len);
        write_len += s->len;
        cur += (off_t)s->len;
        popped += s->len;
        f->queued_bytes -= s->len;
        wc->queued_count--;
        last = s;
        free(s->data);
      }

      wc->used_bytes -= popped;
      if (wc->waiters > 0 && wc->used_bytes < wc->max_bytes) {
        pthread_cond_broadcast(&wc->space_cond);
      }
    }

    last->next = NULL;
    if (write_off + (off_t)write_len > f->next_off) {
      f->next_off = write_off + (off_t)write_len;
    }

    pthread_mutex_unlock(&wc->mu);

    /* Publish completion only after the entire batch has been written. */
    write_failed = pwrite_all(fd, direct_buf ? direct_buf : wc->bounce,
                             write_len, write_off) < 0;
    if (write_failed) {
      log_error("write_cache: pwrite(%s, %zu @ %lld): %s",
                f->path ? f->path : "?", write_len, (long long)write_off, strerror(errno));
    }
    free(direct_buf);

    if (direct_len > 0 || write_failed) {
      pthread_mutex_lock(&wc->mu);
      wc->used_bytes -= direct_len;
      if (direct_len > 0 && wc->waiters > 0 && wc->used_bytes < wc->max_bytes) {
        pthread_cond_broadcast(&wc->space_cond);
      }
      if (write_failed) {
        f->failed = 1;
        wc->any_error = 1;
        drop_file_queue_locked(wc, f);
        close(f->fd);
        f->fd = -1;
      }
      pthread_mutex_unlock(&wc->mu);
    }

    while (batch) {
      wc_seg_t *next = batch->next;
      if (!write_failed && wc->on_complete && batch->completion_ctx) {
        wc->on_complete(batch->completion_ctx);
      }
      free(batch);
      batch = next;
    }
    if (!write_failed && wc->on_written) wc->on_written(write_len);
  }
}

write_cache_t *
write_cache_create(size_t file_count, size_t max_bytes,
                   write_cache_bytes_cb on_written,
                   write_cache_complete_cb on_complete) {
  write_cache_t *wc;
  pthread_attr_t attr;
  size_t i;

  if (max_bytes < WC_MIN_BUDGET) max_bytes = WC_MIN_BUDGET;

  if (!(wc = calloc(1, sizeof *wc))) return NULL;
  if (!(wc->bounce = malloc(WC_BURST_SIZE))) {
    free(wc);
    return NULL;
  }
  if (file_count > 0) {
    if (!(wc->files = calloc(file_count, sizeof *wc->files))) {
      free(wc->bounce);
      free(wc);
      return NULL;
    }
    for (i = 0; i < file_count; i++) wc->files[i].fd = -1;
  }

  wc->file_count = file_count;
  wc->max_bytes = max_bytes;
  wc->high_water = max_bytes - (max_bytes / 8);
  if (wc->high_water < WC_BURST_SIZE) wc->high_water = max_bytes / 2;
  wc->on_written = on_written;
  wc->on_complete = on_complete;

  pthread_mutex_init(&wc->mu, NULL);
  pthread_cond_init(&wc->work_cond, NULL);
  pthread_cond_init(&wc->space_cond, NULL);

  pthread_attr_init(&attr);
  pthread_attr_setstacksize(&attr, WC_WRITER_STACK);
  if (pthread_create(&wc->thread, &attr, writer_main, wc) != 0) {
    pthread_attr_destroy(&attr);
    pthread_cond_destroy(&wc->space_cond);
    pthread_cond_destroy(&wc->work_cond);
    pthread_mutex_destroy(&wc->mu);
    free(wc->files);
    free(wc->bounce);
    free(wc);
    return NULL;
  }
  pthread_attr_destroy(&attr);
  wc->thread_started = 1;
  return wc;
}

void
write_cache_register_file(write_cache_t *wc, size_t file_idx, const char *path) {
  struct stat st;

  if (!wc || file_idx >= wc->file_count || !path) return;
  free(wc->files[file_idx].path);
  wc->files[file_idx].path = strdup(path);
  if (stat(path, &st) == 0 && st.st_size > 0) {
    wc->files[file_idx].next_off = st.st_size;
  } else {
    wc->files[file_idx].next_off = 0;
  }
}

int
write_cache_submit(write_cache_t *wc, size_t file_idx, off_t offset,
                   unsigned char *data, size_t len, void *completion_ctx) {
  wc_file_t *f;
  wc_seg_t *node, *cur;

  if (!wc || file_idx >= wc->file_count) {
    free(data);
    return -1;
  }
  if (len == 0 || !data) {
    free(data);
    return 0;
  }

  if (!(node = malloc(sizeof *node))) {
    free(data);
    return -1;
  }
  node->offset = offset;
  node->data = data;
  node->len = len;
  node->completion_ctx = completion_ctx;
  node->prev = NULL;
  node->next = NULL;

  pthread_mutex_lock(&wc->mu);
  f = &wc->files[file_idx];

  while (wc->used_bytes >= wc->max_bytes && !f->failed && !wc->stopping) {
    wc->waiters++;
    pthread_cond_signal(&wc->work_cond);
    pthread_cond_wait(&wc->space_cond, &wc->mu);
    wc->waiters--;
  }

  if (f->failed) {
    pthread_mutex_unlock(&wc->mu);
    free(node->data);
    free(node);
    return -1;
  }

  /* Insert sorted by offset ascending. Segments usually arrive near the tail,
   * so walk backward from tail for O(1) common-case insertion. */
  if (!f->tail) {
    f->head = f->tail = node;
  } else if (offset >= f->tail->offset) {
    node->prev = f->tail;
    f->tail->next = node;
    f->tail = node;
  } else {
    cur = f->tail->prev;
    while (cur && cur->offset > offset) cur = cur->prev;
    if (!cur) {
      node->next = f->head;
      f->head->prev = node;
      f->head = node;
    } else {
      node->prev = cur;
      node->next = cur->next;
      cur->next->prev = node;
      cur->next = node;
    }
  }

  f->queued_bytes += len;
  wc->used_bytes += len;
  wc->queued_count++;

  if (wc->used_bytes >= wc->high_water ||
      wc->waiters > 0 ||
      f->done_enqueuing ||
      (f->head->offset <= f->next_off && file_contiguous_bytes_locked(f) >= WC_MIN_COALESCE)) {
    pthread_cond_signal(&wc->work_cond);
  }

  pthread_mutex_unlock(&wc->mu);
  return 0;
}

void
write_cache_file_done(write_cache_t *wc, size_t file_idx) {
  if (!wc || file_idx >= wc->file_count) return;

  pthread_mutex_lock(&wc->mu);
  wc->files[file_idx].done_enqueuing = 1;
  pthread_cond_signal(&wc->work_cond);
  pthread_mutex_unlock(&wc->mu);
}

int
write_cache_file_failed(write_cache_t *wc, size_t file_idx) {
  int failed;

  if (!wc) return 0;
  pthread_mutex_lock(&wc->mu);
  if (file_idx < wc->file_count) failed = wc->files[file_idx].failed;
  else failed = wc->any_error;
  pthread_mutex_unlock(&wc->mu);
  return failed;
}

int
write_cache_finish(write_cache_t *wc) {
  int err;
  size_t i;

  if (!wc) return 0;

  pthread_mutex_lock(&wc->mu);
  wc->stopping = 1;
  pthread_cond_broadcast(&wc->work_cond);
  pthread_cond_broadcast(&wc->space_cond);
  pthread_mutex_unlock(&wc->mu);

  if (wc->thread_started) {
    pthread_join(wc->thread, NULL);
    wc->thread_started = 0;
  }

  err = wc->any_error ? -1 : 0;

  for (i = 0; i < wc->file_count; i++) {
    wc_seg_t *s = wc->files[i].head;
    while (s) {
      wc_seg_t *next = s->next;
      free(s->data);
      free(s);
      s = next;
    }
    if (wc->files[i].fd >= 0) close(wc->files[i].fd);
    free(wc->files[i].path);
  }

  pthread_cond_destroy(&wc->space_cond);
  pthread_cond_destroy(&wc->work_cond);
  pthread_mutex_destroy(&wc->mu);
  free(wc->files);
  free(wc->bounce);
  free(wc);

  return err;
}
