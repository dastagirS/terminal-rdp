#include "scale.h"

#include <stdlib.h>
#include <string.h>

enum {
  kBytesPerPixel = 4,
  kFixedShift = 12,
  kFixedOne = 1 << kFixedShift,
  kOpaque = 0xFF,
};

static uint32_t step_fixed(uint32_t source, uint32_t target) {
  if (target <= 1) {
    return 0;
  }
  return (uint32_t)(((uint64_t)source << kFixedShift) / target);
}

static uint8_t blend(uint8_t left, uint8_t right, uint32_t weight) {
  uint32_t mixed = (uint32_t)left * (kFixedOne - weight) + (uint32_t)right * weight;
  return (uint8_t)((mixed + (kFixedOne / 2)) >> kFixedShift);
}

static uint32_t clamp_row(uint32_t row, uint32_t height) {
  return row < height ? row : height - 1;
}

static void sample_row(const uint8_t *source, size_t source_stride, uint32_t source_width,
                       uint32_t source_height, uint32_t row, uint32_t target_width,
                       uint8_t *target) {
  const uint8_t *line = source + (size_t)clamp_row(row, source_height) * source_stride;
  uint32_t step = step_fixed(source_width, target_width);
  for (uint32_t column = 0; column < target_width; column++) {
    uint32_t fixed = column * step;
    uint32_t left = fixed >> kFixedShift;
    uint32_t weight = fixed & (kFixedOne - 1);
    uint32_t right = clamp_row(left + 1, source_width);
    const uint8_t *first = line + (size_t)left * kBytesPerPixel;
    const uint8_t *second = line + (size_t)right * kBytesPerPixel;
    uint8_t *pixel = target + (size_t)column * kBytesPerPixel;
    pixel[0] = blend(first[0], second[0], weight);
    pixel[1] = blend(first[1], second[1], weight);
    pixel[2] = blend(first[2], second[2], weight);
    pixel[3] = kOpaque;
  }
}

void scale_bgra_to(const uint8_t *source, uint32_t source_width, uint32_t source_height,
                   size_t source_stride, uint8_t *target, uint32_t target_width,
                   uint32_t target_height) {
  if (source == NULL || target == NULL || source_width == 0 || source_height == 0 ||
      target_width == 0 || target_height == 0) {
    return;
  }

  size_t target_stride = (size_t)target_width * kBytesPerPixel;
  if (source_width == target_width && source_height == target_height) {
    for (uint32_t row = 0; row < target_height; row++) {
      memcpy(target + (size_t)row * target_stride, source + (size_t)row * source_stride,
             target_stride);
    }
    return;
  }

  uint8_t *upper_row = malloc(target_stride);
  uint8_t *lower_row = malloc(target_stride);
  if (upper_row == NULL || lower_row == NULL) {
    for (uint32_t row = 0; row < target_height; row++) {
      uint32_t source_row = (uint32_t)(((uint64_t)row * source_height) / target_height);
      sample_row(source, source_stride, source_width, source_height, source_row, target_width,
                 target + (size_t)row * target_stride);
    }
    free(upper_row);
    free(lower_row);
    return;
  }

  uint32_t row_step = step_fixed(source_height, target_height);
  for (uint32_t row = 0; row < target_height; row++) {
    uint32_t fixed = row * row_step;
    uint32_t upper = fixed >> kFixedShift;
    uint32_t weight = fixed & (kFixedOne - 1);
    uint8_t *output = target + (size_t)row * target_stride;

    sample_row(source, source_stride, source_width, source_height, upper, target_width, upper_row);
    if (weight == 0) {
      memcpy(output, upper_row, target_stride);
      continue;
    }
    sample_row(source, source_stride, source_width, source_height, upper + 1, target_width,
               lower_row);
    for (size_t index = 0; index < target_stride; index += kBytesPerPixel) {
      output[index] = blend(upper_row[index], lower_row[index], weight);
      output[index + 1] = blend(upper_row[index + 1], lower_row[index + 1], weight);
      output[index + 2] = blend(upper_row[index + 2], lower_row[index + 2], weight);
      output[index + 3] = kOpaque;
    }
  }

  free(upper_row);
  free(lower_row);
}
