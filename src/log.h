#ifndef TERMINAL_RDP_LOG_H
#define TERMINAL_RDP_LOG_H

#include <stdbool.h>
#include <stddef.h>

typedef enum {
  LOG_LEVEL_ERROR = 0,
  LOG_LEVEL_WARN = 1,
  LOG_LEVEL_INFO = 2,
  LOG_LEVEL_DEBUG = 3,
} log_level_t;

bool log_open(const char *path, log_level_t level, char *error, size_t error_size);
void log_close(void);

log_level_t log_level_from_name(const char *name);
const char *log_level_name(log_level_t level);

void log_set_echo(bool echo);

void log_message(log_level_t level, const char *format, ...)
    __attribute__((format(printf, 2, 3)));

#define log_error(...) log_message(LOG_LEVEL_ERROR, __VA_ARGS__)
#define log_warn(...) log_message(LOG_LEVEL_WARN, __VA_ARGS__)
#define log_info(...) log_message(LOG_LEVEL_INFO, __VA_ARGS__)
#define log_debug(...) log_message(LOG_LEVEL_DEBUG, __VA_ARGS__)

#endif
