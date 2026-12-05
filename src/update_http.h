#pragma once

#include <stdbool.h>
#include <stddef.h>

typedef bool (*update_progress_fn)(void *context, long long transferred, long long total);

bool update_http_get_text(const char *url, char **body, size_t *length, char *error,
                          size_t error_size);

bool update_http_get_file(const char *url, const char *path, update_progress_fn progress,
                          void *context, char *error, size_t error_size);
