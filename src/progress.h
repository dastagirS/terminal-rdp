#pragma once

#include <stdbool.h>
#include <stddef.h>

typedef struct {
  long long transferred;
  long long total;
  double elapsed_ms;
  unsigned width;
} progress_state_t;

void progress_render(const progress_state_t *state, char *out, size_t out_size);

void progress_human_bytes(long long bytes, char *out, size_t out_size);
