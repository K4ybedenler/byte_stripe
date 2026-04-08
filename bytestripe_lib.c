#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <nbdkit-plugin.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

static const char *file_a_path = NULL;
static const char *file_b_path = NULL;

static FILE *fa = NULL;
static FILE *fb = NULL;
static uint64_t file_size = 0;

struct conn {
  int readonly;
};

static int bytestripe_config(const char *key, const char *value) {
  if (strcmp(key, "file_a") == 0)
    file_a_path = value;
  else if (strcmp(key, "file_b") == 0)
    file_b_path = value;
  else {
    nbdkit_error("unknown parameter: %s", key);
    return -1;
  }
  return 0;
}

static int bytestripe_config_complete(void) {
  if (!file_a_path || !file_b_path) {
    nbdkit_error("You must specify file_a= and file_b=");
    errno = EINVAL;
    return -1;
  }

  fa = fopen(file_a_path, "r+b");
  fb = fopen(file_b_path, "r+b");
  if (!fa || !fb) {
    nbdkit_error("Could not open backing files: %m");
    errno = errno ? errno : EIO;
    return -1;
  }

  if (fseeko(fa, 0, SEEK_END) != 0 || fseeko(fb, 0, SEEK_END) != 0) {
    nbdkit_error("fseeko failed: %m");
    errno = EIO;
    return -1;
  }
  off_t sa = ftello(fa);
  off_t sb = ftello(fb);
  if (sa < 0 || sb < 0) {
    nbdkit_error("ftello failed: %m");
    errno = EIO;
    return -1;
  }
  if (sa != sb) {
    nbdkit_error("Backing files must be identical size (%jd != %jd)",
                 (intmax_t)sa, (intmax_t)sb);
    errno = EINVAL;
    return -1;
  }

  file_size = (uint64_t)sa;
  nbdkit_debug("Using %s and %s (each %" PRIu64
               " bytes); virtual size = %" PRIu64 " bytes",
               file_a_path, file_b_path, file_size, file_size * 2ULL);

  (void)fseeko(fa, 0, SEEK_SET);
  (void)fseeko(fb, 0, SEEK_SET);

  return 0;
}

static void bytestripe_unload(void) {
  if (fa) {
    fclose(fa);
    fa = NULL;
  }
  if (fb) {
    fclose(fb);
    fb = NULL;
  }
}

static void *bytestripe_open(int readonly) {
  struct conn *c = malloc(sizeof *c);
  if (!c) {
    nbdkit_error("malloc failed");
    errno = ENOMEM;
    return NULL;
  }
  c->readonly = readonly ? 1 : 0;
  nbdkit_debug("open: readonly=%d", c->readonly);
  return c;
}

static void bytestripe_close(void *handle) {
  struct conn *c = (struct conn *)handle;
  free(c);
  nbdkit_debug("close()");
}

static int bytestripe_can_write(void *handle) {
  struct conn *c = (struct conn *)handle;
  return c->readonly ? 0 : 1;
}

static int64_t bytestripe_get_size(void *handle) {
  (void)handle;
  return (int64_t)(file_size * 2ULL);
}

static inline int check_bounds(uint64_t offset, uint32_t count) {
  uint64_t end = offset + (uint64_t)count;
  if (end < offset) {
    errno = EOVERFLOW;
    return -1;
  }
  if (end > file_size * 2ULL) {
    errno = EIO;
    return -1;
  }
  return 0;
}

static int bytestripe_pread(void *handle, void *buf, uint32_t count,
                            uint64_t offset) {
  (void)handle;
  unsigned char *out = buf;

  if (check_bounds(offset, count) < 0)
    return -1;

  for (uint32_t i = 0; i < count; i++) {
    uint64_t v = offset + i;
    FILE *f = (v & 1) ? fb : fa;
    uint64_t off = v / 2ULL;

    if (off >= file_size) {
      errno = EIO;
      return -1;
    }
    if (fseeko(f, (off_t)off, SEEK_SET) != 0) {
      return -1;
    }

    int c = fgetc(f);
    if (c == EOF) {
      if (feof(f))
        errno = EIO;
      return -1;
    }
    out[i] = (unsigned char)c;
  }
  return 0;
}

static int bytestripe_pwrite(void *handle, const void *buf, uint32_t count,
                             uint64_t offset) {
  struct conn *c = (struct conn *)handle;
  const unsigned char *in = buf;

  if (c->readonly) {
    errno = EPERM;
    return -1;
  }

  if (check_bounds(offset, count) < 0)
    return -1;

  for (uint32_t i = 0; i < count; i++) {
    uint64_t v = offset + i;
    FILE *f = (v & 1) ? fb : fa;
    uint64_t off = v / 2ULL;

    if (off >= file_size) {
      errno = EIO;
      return -1;
    }
    if (fseeko(f, (off_t)off, SEEK_SET) != 0) {
      return -1;
    }
    if (fputc(in[i], f) == EOF) {
      return -1;
    }
  }
  return 0;
}

static int bytestripe_flush(void *handle) {
  (void)handle;
  if (fflush(fa) != 0)
    return -1;
  if (fflush(fb) != 0)
    return -1;

  int r = 0;
#ifdef __linux__
  if (fdatasync(fileno(fa)) != 0)
    r = -1;
  if (fdatasync(fileno(fb)) != 0)
    r = -1;
#else
  if (fsync(fileno(fa)) != 0)
    r = -1;
  if (fsync(fileno(fb)) != 0)
    r = -1;
#endif
  return r;
}

static const char *bytestripe_default_export(int readonly, int is_tls) {
  (void)readonly;
  (void)is_tls;
  return "bytestripe";
}

#define THREAD_MODEL NBDKIT_THREAD_MODEL_SERIALIZE_ALL_REQUESTS

static struct nbdkit_plugin plugin = {
    .name = "bytestripe",
    .version = "1.0",
    .config = bytestripe_config,
    .config_complete = bytestripe_config_complete,
    .open = bytestripe_open,
    .close = bytestripe_close,
    .can_write = bytestripe_can_write,
    .get_size = bytestripe_get_size,
    .pread = bytestripe_pread,
    .pwrite = bytestripe_pwrite,
    .flush = bytestripe_flush,
    .default_export = bytestripe_default_export,
    .unload = bytestripe_unload,
    .errno_is_preserved = 1,
};

#define THREAD_MODEL NBDKIT_THREAD_MODEL_SERIALIZE_ALL_REQUESTS
NBDKIT_REGISTER_PLUGIN(plugin)
