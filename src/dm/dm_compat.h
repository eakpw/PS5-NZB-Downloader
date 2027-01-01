#ifndef DM_COMPAT_H
#define DM_COMPAT_H

#include <pthread.h>
#include <stddef.h>

#include "../log/log.h"
#include "../util/notify.h"

#define PSDM_VERSION "0.5.2-fix"

/* Bridge PS5-Download-Manager's log_line() / notify_ps5() onto our existing
 * logging and PS5 notification subsystems. */
#define log_line(fmt, ...) log_info(fmt, ##__VA_ARGS__)
#define notify_ps5(fmt, ...) notify(fmt, ##__VA_ARGS__)

typedef enum {
  UI_EXTRACT_DONE,
  UI_EXTRACT_FAILED,
  UI_PKG_DONE,
  UI_PKG_FAILED,
  UI_COUNT
} ui_msg_t;

const char *ui_text(ui_msg_t msg);
const char *ui_lang_code(void);

long long now_ms(void);
void sleep_ms(int ms);
int local_ipv4(char *out, size_t n);
void console_firmware(char *out, size_t n);
int thread_start(pthread_t *t, void *(*fn)(void *), void *arg, const char *name);

#endif /* DM_COMPAT_H */
