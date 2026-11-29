#include "log.h"

#include <errno.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

// Enough history to diagnose a session without letting a long-running stream
// fill the disk.
static const off_t kMaxLogBytes = 4 * 1024 * 1024;
static const int kTimestampSize = 32;
static const int kMessageSize = 2048;

static FILE *g_log_file;
static log_level_t g_level = LOG_LEVEL_INFO;
static bool g_echo = true;
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;

// mkdir only creates one level, and the default log path is several levels deep on
// a fresh machine, so each component is created in turn.
static bool make_directories(const char *path, char *error, size_t error_size)
{
  char partial[4096];
  size_t length = strlen(path);
  if (length == 0 || length >= sizeof(partial)) {
    snprintf(error, error_size, "log directory path is too long");
    return false;
  }
  memcpy(partial, path, length + 1);

  for (size_t index = 1; index < length; index++) {
    if (partial[index] != '/') {
      continue;
    }
    partial[index] = '\0';
    if (mkdir(partial, 0700) != 0 && errno != EEXIST) {
      snprintf(error, error_size, "cannot create log directory %s: %s", partial, strerror(errno));
      return false;
    }
    partial[index] = '/';
  }
  if (mkdir(partial, 0700) != 0 && errno != EEXIST) {
    snprintf(error, error_size, "cannot create log directory %s: %s", partial, strerror(errno));
    return false;
  }
  return true;
}

static void rotate_if_large(const char *path)
{
  struct stat info;
  if (stat(path, &info) != 0 || info.st_size < kMaxLogBytes) {
    return;
  }

  char previous[4096];
  int written = snprintf(previous, sizeof(previous), "%s.1", path);
  if (written <= 0 || (size_t)written >= sizeof(previous)) {
    return;
  }
  // A failed rotation is not fatal: the log keeps growing, which is better than
  // losing messages.
  if (rename(path, previous) != 0) {
    fprintf(stderr, "log: cannot rotate %s: %s\n", path, strerror(errno));
  }
}

bool log_open(const char *path, log_level_t level, char *error, size_t error_size)
{
  g_level = level;

  const char *target = path;
  char *allocated = NULL;
  if (target == NULL || target[0] == '\0') {
    const char *home = getenv("HOME");
    size_t size = strlen(home != NULL ? home : ".") + 64;
    allocated = malloc(size);
    if (allocated == NULL) {
      snprintf(error, error_size, "out of memory allocating the log path");
      return false;
    }
#if defined(__APPLE__)
    snprintf(allocated, size, "%s/Library/Logs/terminal-rdp/session.log",
             home != NULL ? home : ".");
#else
    const char *state = getenv("XDG_STATE_HOME");
    if (state != NULL && state[0] != '\0') {
      snprintf(allocated, size, "%s/terminal-rdp/session.log", state);
    } else {
      snprintf(allocated, size, "%s/.local/state/terminal-rdp/session.log",
               home != NULL ? home : ".");
    }
#endif
    target = allocated;
  }

  char directory[4096];
  snprintf(directory, sizeof(directory), "%s", target);
  char *slash = strrchr(directory, '/');
  if (slash != NULL) {
    *slash = '\0';
    if (!make_directories(directory, error, error_size)) {
      free(allocated);
      return false;
    }
  }

  rotate_if_large(target);

  g_log_file = fopen(target, "a");
  if (g_log_file == NULL) {
    snprintf(error, error_size, "cannot open %s: %s", target, strerror(errno));
    free(allocated);
    return false;
  }
  free(allocated);

  log_message(LOG_LEVEL_INFO, "log opened (%s level)", log_level_name(g_level));
  return true;
}

void log_close(void)
{
  pthread_mutex_lock(&g_lock);
  if (g_log_file != NULL) {
    fclose(g_log_file);
    g_log_file = NULL;
  }
  pthread_mutex_unlock(&g_lock);
}

void log_set_echo(bool echo) { g_echo = echo; }

log_level_t log_level_from_name(const char *name)
{
  if (name == NULL) {
    return LOG_LEVEL_INFO;
  }
  if (strcmp(name, "debug") == 0) {
    return LOG_LEVEL_DEBUG;
  }
  if (strcmp(name, "info") == 0) {
    return LOG_LEVEL_INFO;
  }
  if (strcmp(name, "warn") == 0) {
    return LOG_LEVEL_WARN;
  }
  return LOG_LEVEL_ERROR;
}

const char *log_level_name(log_level_t level)
{
  switch (level) {
    case LOG_LEVEL_DEBUG:
      return "debug";
    case LOG_LEVEL_INFO:
      return "info";
    case LOG_LEVEL_WARN:
      return "warn";
    case LOG_LEVEL_ERROR:
      return "error";
    default:
      return "?";
  }
}

void log_message(log_level_t level, const char *format, ...)
{
  if (level > g_level) {
    return;
  }

  char message[kMessageSize];
  va_list arguments;
  va_start(arguments, format);
  vsnprintf(message, sizeof(message), format, arguments);
  va_end(arguments);

  char timestamp[kTimestampSize];
  time_t now = time(NULL);
  struct tm local;
  localtime_r(&now, &local);
  strftime(timestamp, sizeof(timestamp), "%H:%M:%S", &local);

  pthread_mutex_lock(&g_lock);
  if (g_log_file != NULL) {
    fprintf(g_log_file, "%s %-5s %s\n", timestamp, log_level_name(level), message);
    fflush(g_log_file);
  }
  // Errors and warnings must be visible in the pane even while a frame is on
  // screen; anything chattier belongs in the file so it cannot scribble over the
  // stream.
  if (g_echo || g_log_file == NULL || level <= LOG_LEVEL_WARN) {
    fprintf(stderr, "%s %-5s %s\n", timestamp, log_level_name(level), message);
  }
  pthread_mutex_unlock(&g_lock);
}
