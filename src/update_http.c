#include "update_http.h"

#include <curl/curl.h>
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
  kRedirectMax = 5,
  kTimeoutSeconds = 60,
  kSuccessStatus = 200,
  kBodyMax = 2 * 1024 * 1024,
};

typedef struct {
  void *library;
  CURLcode (*global_init)(long flags);
  void (*global_cleanup)(void);
  CURL *(*easy_init)(void);
  void (*easy_cleanup)(CURL *handle);
  CURLcode (*easy_setopt)(CURL *handle, CURLoption option, ...);
  CURLcode (*easy_perform)(CURL *handle);
  CURLcode (*easy_getinfo)(CURL *handle, CURLINFO info, ...);
  const char *(*easy_strerror)(CURLcode code);
} curl_api_t;

static curl_api_t g_curl;

typedef struct {
  char *data;
  size_t length;
  size_t capacity;
  bool overflow;
} text_buffer_t;

typedef struct {
  FILE *file;
  bool failed;
  update_progress_fn progress;
  void *context;
} file_sink_t;

static const char *const kLibraryNames[] = {
    "libcurl.so.4", "libcurl.so", "libcurl.4.dylib", "libcurl.dylib",
    "/usr/lib/libcurl.4.dylib",
};

static bool load_curl(char *error, size_t error_size) {
  if (g_curl.library != NULL) {
    return true;
  }
  for (size_t index = 0; index < sizeof kLibraryNames / sizeof kLibraryNames[0]; index++) {
    void *library = dlopen(kLibraryNames[index], RTLD_NOW);
    if (library == NULL) {
      continue;
    }
    g_curl.library = library;
    g_curl.global_init = dlsym(library, "curl_global_init");
    g_curl.global_cleanup = dlsym(library, "curl_global_cleanup");
    g_curl.easy_init = dlsym(library, "curl_easy_init");
    g_curl.easy_cleanup = dlsym(library, "curl_easy_cleanup");
    g_curl.easy_setopt = dlsym(library, "curl_easy_setopt");
    g_curl.easy_perform = dlsym(library, "curl_easy_perform");
    g_curl.easy_getinfo = dlsym(library, "curl_easy_getinfo");
    g_curl.easy_strerror = dlsym(library, "curl_easy_strerror");
    if (g_curl.global_init == NULL || g_curl.global_cleanup == NULL ||
        g_curl.easy_init == NULL || g_curl.easy_cleanup == NULL ||
        g_curl.easy_setopt == NULL || g_curl.easy_perform == NULL ||
        g_curl.easy_getinfo == NULL || g_curl.easy_strerror == NULL) {
      dlclose(library);
      memset(&g_curl, 0, sizeof g_curl);
      snprintf(error, error_size, "%s does not export the curl API", kLibraryNames[index]);
      return false;
    }
    if (g_curl.global_init(CURL_GLOBAL_DEFAULT) != CURLE_OK) {
      snprintf(error, error_size, "curl failed to start");
      return false;
    }
    return true;
  }
  snprintf(error, error_size, "no libcurl found, so updating is unavailable");
  return false;
}

static size_t on_text_chunk(char *data, size_t size, size_t count, void *user) {
  text_buffer_t *buffer = user;
  size_t bytes = size * count;
  if (buffer->length + bytes + 1 > sizeof(char) * kBodyMax) {
    buffer->overflow = true;
    return 0;
  }
  if (buffer->length + bytes + 1 > buffer->capacity) {
    size_t capacity = buffer->capacity == 0 ? 4096 : buffer->capacity;
    while (capacity < buffer->length + bytes + 1) {
      capacity *= 2;
    }
    char *grown = realloc(buffer->data, capacity);
    if (grown == NULL) {
      return 0;
    }
    buffer->data = grown;
    buffer->capacity = capacity;
  }
  memcpy(buffer->data + buffer->length, data, bytes);
  buffer->length += bytes;
  buffer->data[buffer->length] = '\0';
  return bytes;
}

static size_t on_file_chunk(char *data, size_t size, size_t count, void *user) {
  file_sink_t *sink = user;
  size_t bytes = size * count;
  if (fwrite(data, 1, bytes, sink->file) != bytes) {
    sink->failed = true;
    return 0;
  }
  return bytes;
}

static int on_progress(void *user, curl_off_t download_total, curl_off_t download_now,
                       curl_off_t upload_total, curl_off_t upload_now) {
  file_sink_t *sink = user;
  (void)upload_total;
  (void)upload_now;
  if (sink->progress == NULL) {
    return 0;
  }
  return sink->progress(sink->context, (long long)download_now, (long long)download_total) ? 0 : 1;
}

static bool perform(const char *url, char *error, size_t error_size, void *write_function,
                    void *sink, bool with_progress) {
  char curl_error[CURL_ERROR_SIZE];
  curl_error[0] = '\0';
  CURL *handle = g_curl.easy_init();
  if (handle == NULL) {
    snprintf(error, error_size, "curl could not create a handle");
    return false;
  }
  g_curl.easy_setopt(handle, CURLOPT_URL, url);
  g_curl.easy_setopt(handle, CURLOPT_WRITEFUNCTION, (curl_write_callback)write_function);
  g_curl.easy_setopt(handle, CURLOPT_WRITEDATA, sink);
  g_curl.easy_setopt(handle, CURLOPT_USERAGENT, "terminal-rdp");
  g_curl.easy_setopt(handle, CURLOPT_FOLLOWLOCATION, 1L);
  g_curl.easy_setopt(handle, CURLOPT_MAXREDIRS, (long)kRedirectMax);
  g_curl.easy_setopt(handle, CURLOPT_NOSIGNAL, 1L);
  g_curl.easy_setopt(handle, CURLOPT_TIMEOUT, (long)kTimeoutSeconds);
  g_curl.easy_setopt(handle, CURLOPT_ERRORBUFFER, curl_error);
  if (with_progress) {
    g_curl.easy_setopt(handle, CURLOPT_XFERINFOFUNCTION, (curl_xferinfo_callback)on_progress);
    g_curl.easy_setopt(handle, CURLOPT_XFERINFODATA, sink);
    g_curl.easy_setopt(handle, CURLOPT_NOPROGRESS, 0L);
  }

  CURLcode result = g_curl.easy_perform(handle);
  long status = 0;
  g_curl.easy_getinfo(handle, CURLINFO_RESPONSE_CODE, &status);
  g_curl.easy_cleanup(handle);

  if (result != CURLE_OK) {
    snprintf(error, error_size, "%s", curl_error[0] != '\0' ? curl_error : g_curl.easy_strerror(result));
    return false;
  }
  if (status != kSuccessStatus) {
    snprintf(error, error_size, "server replied %ld to %s", status, url);
    return false;
  }
  return true;
}

bool update_http_get_text(const char *url, char **body, size_t *length, char *error,
                          size_t error_size) {
  if (!load_curl(error, error_size)) {
    return false;
  }
  text_buffer_t buffer;
  memset(&buffer, 0, sizeof buffer);
  if (!perform(url, error, error_size, on_text_chunk, &buffer, false)) {
    free(buffer.data);
    return false;
  }
  if (buffer.overflow) {
    free(buffer.data);
    snprintf(error, error_size, "response from %s is too large", url);
    return false;
  }
  if (buffer.data == NULL) {
    buffer.data = calloc(1, 1);
    if (buffer.data == NULL) {
      snprintf(error, error_size, "out of memory");
      return false;
    }
  }
  *body = buffer.data;
  *length = buffer.length;
  return true;
}

bool update_http_get_file(const char *url, const char *path, update_progress_fn progress,
                          void *context, char *error, size_t error_size) {
  if (!load_curl(error, error_size)) {
    return false;
  }
  FILE *file = fopen(path, "wb");
  if (file == NULL) {
    snprintf(error, error_size, "cannot write %s", path);
    return false;
  }
  file_sink_t sink;
  memset(&sink, 0, sizeof sink);
  sink.file = file;
  sink.progress = progress;
  sink.context = context;

  bool ok = perform(url, error, error_size, on_file_chunk, &sink, progress != NULL);
  if (fflush(file) != 0 || sink.failed) {
    ok = false;
    snprintf(error, error_size, "cannot write the download to %s", path);
  }
  fclose(file);
  if (!ok) {
    remove(path);
  }
  return ok;
}
