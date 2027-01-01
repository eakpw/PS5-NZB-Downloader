#include "dm_compat.h"

#include <arpa/inet.h>
#include <dlfcn.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#ifdef __PROSPERO__
#include <ps5/kernel.h>
#endif

static const char *const k_en[UI_COUNT] = {
  [UI_EXTRACT_DONE]   = "Extracted %s",
  [UI_EXTRACT_FAILED] = "Extraction failed: %s",
  [UI_PKG_DONE]       = "Installed %s",
  [UI_PKG_FAILED]     = "Install failed: %s",
};

const char *ui_text(ui_msg_t msg) {
  if (msg < 0 || msg >= UI_COUNT) return "%s";
  return k_en[msg];
}

const char *ui_lang_code(void) {
#ifdef __PROSPERO__
  static const char *cached = NULL;
  if (!cached) {
    typedef int (*param_get_int_fn)(int, int *);
    param_get_int_fn fn = (param_get_int_fn)dlsym(RTLD_DEFAULT, "sceSystemServiceParamGetInt");
    int lang = -1;
    if (fn && fn(1 /* SYSTEM_PARAM_LANG */, &lang) == 0) {
      switch (lang) {
        case 0:  cached = "ja"; break;
        case 2:  cached = "fr"; break;
        case 3:  cached = "es"; break;
        case 4:  cached = "de"; break;
        case 7:
        case 17: cached = "pt"; break;
        case 8:  cached = "ru"; break;
        case 20: cached = "tr"; break;
        case 21: cached = "es"; break;
        default: cached = "en"; break;
      }
    } else {
      cached = "en";
    }
  }
  return cached;
#else
  return "en";
#endif
}

long long now_ms(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

void sleep_ms(int ms) {
  if (ms > 0) usleep((useconds_t)ms * 1000);
}

void console_firmware(char *out, size_t n) {
#ifdef __PROSPERO__
  uint32_t fw = kernel_get_fw_version();
  snprintf(out, n, "%x.%02x", (fw >> 24) & 0xFF, (fw >> 16) & 0xFF);
#else
  if (n) out[0] = 0;
#endif
}

int local_ipv4(char *out, size_t n) {
  struct ifaddrs *list, *ifa;
  int found = 0;
  if (getifaddrs(&list) != 0) return 0;
  for (ifa = list; ifa && !found; ifa = ifa->ifa_next) {
    if (!ifa->ifa_addr || ifa->ifa_addr->sa_family != AF_INET) continue;
    if (!(ifa->ifa_flags & IFF_UP) || (ifa->ifa_flags & IFF_LOOPBACK)) continue;
    found = inet_ntop(AF_INET, &((struct sockaddr_in *)ifa->ifa_addr)->sin_addr, out, (socklen_t)n) != NULL;
  }
  freeifaddrs(list);
  return found;
}

#define DM_THREAD_STACK (512 * 1024)

typedef struct {
  void *(*fn)(void *);
  void *arg;
} dm_thread_boot_t;

static void *dm_thread_boot(void *p) {
  dm_thread_boot_t b = *(dm_thread_boot_t *)p;
  free(p);
  return b.fn(b.arg);
}

int thread_start(pthread_t *t, void *(*fn)(void *), void *arg, const char *name) {
  dm_thread_boot_t *b = malloc(sizeof(*b));
  if (!b) return 0;
  b->fn = fn;
  b->arg = arg;
  pthread_attr_t attr;
  pthread_attr_init(&attr);
  pthread_attr_setstacksize(&attr, DM_THREAD_STACK);
  int err = pthread_create(t, &attr, dm_thread_boot, b);
  pthread_attr_destroy(&attr);
  if (err != 0) {
    free(b);
    log_line("thread: %s not started (error %d)", name ? name : "dm", err);
    return 0;
  }
  return 1;
}
