#include "progress.h"

#include <stdio.h>
#include <string.h>

enum {
  kProgressPercentScale = 100,
  kProgressMinimumWidth = 24,
  kProgressMaximumBarWidth = 32,
  kProgressBytesPerUnit = 1024,
  kProgressGlyphBytes = 3,
  kProgressBarBufferBytes = kProgressMaximumBarWidth * kProgressGlyphBytes + 1,
};

static const char *const kUnits[] = {"B", "KiB", "MiB", "GiB", "TiB"};

void progress_human_bytes(long long bytes, char *out, size_t out_size) {
  if (bytes < 0) {
    snprintf(out, out_size, "?");
    return;
  }
  double value = (double)bytes;
  size_t unit = 0;
  while (value >= (double)kProgressBytesPerUnit && unit + 1 < sizeof kUnits / sizeof kUnits[0]) {
    value /= (double)kProgressBytesPerUnit;
    unit++;
  }
  if (unit == 0) {
    snprintf(out, out_size, "%lld %s", bytes, kUnits[unit]);
    return;
  }
  snprintf(out, out_size, "%.1f %s", value, kUnits[unit]);
}

static void format_duration(double seconds, char *out, size_t out_size) {
  if (seconds <= 0 || seconds > 3600) {
    snprintf(out, out_size, "--");
    return;
  }
  long total = (long)seconds;
  if (total < 60) {
    snprintf(out, out_size, "%lds", total);
    return;
  }
  snprintf(out, out_size, "%ldm%02lds", total / 60, total % 60);
}

void progress_render(const progress_state_t *state, char *out, size_t out_size) {
  unsigned width = state->width < kProgressMinimumWidth ? kProgressMinimumWidth : state->width;
  unsigned cells = width / 2;
  if (cells > kProgressMaximumBarWidth) {
    cells = kProgressMaximumBarWidth;
  }

  unsigned percent = 0;
  if (state->total > 0 && state->transferred >= 0) {
    long long scaled = state->transferred * kProgressPercentScale / state->total;
    percent = scaled < 0 ? 0 : (unsigned)(scaled > kProgressPercentScale ? kProgressPercentScale
                                                                        : scaled);
  }

  char filled[kProgressBarBufferBytes];
  char empty[kProgressBarBufferBytes];
  unsigned filled_cells = percent * cells / kProgressPercentScale;
  memset(filled, 0, sizeof filled);
  memset(empty, 0, sizeof empty);
  for (unsigned index = 0; index < cells; index++) {
    if (index < filled_cells) {
      strncat(filled, "\xe2\x96\x88", sizeof filled - strlen(filled) - 1);
    } else {
      strncat(empty, "\xe2\x96\x91", sizeof empty - strlen(empty) - 1);
    }
  }

  char transferred[24];
  char transferred_text[56];
  progress_human_bytes(state->transferred, transferred, sizeof transferred);
  if (state->total > 0) {
    char total[24];
    progress_human_bytes(state->total, total, sizeof total);
    snprintf(transferred_text, sizeof transferred_text, "%s/%s", transferred, total);
  } else {
    snprintf(transferred_text, sizeof transferred_text, "%s", transferred);
  }

  char speed_text[32] = "";
  char eta_text[48] = "";
  if (state->elapsed_ms > 0) {
    double seconds = state->elapsed_ms / 1000.0;
    double per_second = (double)state->transferred / seconds;
    char speed_bytes[24];
    progress_human_bytes((long long)per_second, speed_bytes, sizeof speed_bytes);
    snprintf(speed_text, sizeof speed_text, "%s/s", speed_bytes);
    if (state->total > 0 && per_second > 0 && state->transferred < state->total) {
      char duration[32];
      format_duration((double)(state->total - state->transferred) / per_second, duration,
                      sizeof duration);
      snprintf(eta_text, sizeof eta_text, "eta %s", duration);
    }
  }

  snprintf(out, out_size, "%s%s %3u%%  %s  %s  %s", filled, empty, percent, transferred_text,
           speed_text, eta_text);
}
