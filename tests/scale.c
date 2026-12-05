#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "scale.h"

enum {
  kSourceWidth = 8,
  kSourceHeight = 4,
  kTargetWidth = 4,
  kTargetHeight = 2,
  kBytesPerPixel = 4,
};

static int failures = 0;

static void expect(bool condition, const char *message) {
  if (!condition) {
    printf("FAIL: %s\n", message);
    failures++;
  }
}

static void fill(uint8_t *image, uint32_t width, uint32_t height, uint8_t blue, uint8_t green,
                 uint8_t red) {
  for (uint32_t pixel = 0; pixel < width * height; pixel++) {
    image[pixel * 4] = blue;
    image[pixel * 4 + 1] = green;
    image[pixel * 4 + 2] = red;
    image[pixel * 4 + 3] = 0xFF;
  }
}

static void test_identity_copy(void) {
  uint8_t source[kTargetWidth * kTargetHeight * kBytesPerPixel];
  uint8_t target[sizeof source];
  memset(target, 0, sizeof target);
  fill(source, kTargetWidth, kTargetHeight, 10, 20, 30);
  scale_bgra_to(source, kTargetWidth, kTargetHeight, kTargetWidth * kBytesPerPixel, target,
                kTargetWidth, kTargetHeight);
  expect(memcmp(source, target, sizeof source) == 0, "equal sizes copy byte for byte");
}

static void test_solid_colour_survives_scaling(void) {
  uint8_t source[kSourceWidth * kSourceHeight * kBytesPerPixel];
  uint8_t target[kTargetWidth * kTargetHeight * kBytesPerPixel];
  memset(target, 0, sizeof target);
  fill(source, kSourceWidth, kSourceHeight, 200, 100, 50);
  scale_bgra_to(source, kSourceWidth, kSourceHeight, kSourceWidth * kBytesPerPixel, target,
                kTargetWidth, kTargetHeight);
  for (uint32_t pixel = 0; pixel < kTargetWidth * kTargetHeight; pixel++) {
    if (target[pixel * 4] != 200 || target[pixel * 4 + 1] != 100 || target[pixel * 4 + 2] != 50) {
      printf("FAIL: a solid colour changed while scaling\n");
      failures++;
      return;
    }
  }
}

static void test_stride_is_respected(void) {
  uint8_t padded[(kSourceWidth + 2) * kSourceHeight * kBytesPerPixel];
  memset(padded, 0xFF, sizeof padded);
  size_t stride = (kSourceWidth + 2) * kBytesPerPixel;
  for (uint32_t row = 0; row < kSourceHeight; row++) {
    for (uint32_t column = 0; column < kSourceWidth; column++) {
      uint8_t *pixel = padded + row * stride + column * kBytesPerPixel;
      pixel[0] = 7;
      pixel[1] = 7;
      pixel[2] = 7;
      pixel[3] = 0xFF;
    }
  }
  uint8_t target[kTargetWidth * kTargetHeight * kBytesPerPixel];
  memset(target, 0, sizeof target);
  scale_bgra_to(padded, kSourceWidth, kSourceHeight, stride, target, kTargetWidth, kTargetHeight);
  for (uint32_t pixel = 0; pixel < kTargetWidth * kTargetHeight; pixel++) {
    if (target[pixel * 4] != 7 || target[pixel * 4 + 2] != 7) {
      printf("FAIL: the padding leaked into the scaled image\n");
      failures++;
      return;
    }
  }
}

static void test_half_and_double(void) {
  uint8_t source[kSourceWidth * kSourceHeight * kBytesPerPixel];
  fill(source, kSourceWidth, kSourceHeight, 1, 2, 3);
  uint8_t small[kTargetWidth * kTargetHeight * kBytesPerPixel];
  scale_bgra_to(source, kSourceWidth, kSourceHeight, kSourceWidth * kBytesPerPixel, small,
                kTargetWidth, kTargetHeight);

  uint8_t restored[kSourceWidth * kSourceHeight * kBytesPerPixel];
  memset(restored, 0, sizeof restored);
  scale_bgra_to(small, kTargetWidth, kTargetHeight, kTargetWidth * kBytesPerPixel, restored,
                kSourceWidth, kSourceHeight);
  for (uint32_t pixel = 0; pixel < kSourceWidth * kSourceHeight; pixel++) {
    if (restored[pixel * 4] != 1 || restored[pixel * 4 + 2] != 3) {
      printf("FAIL: scaling down and up changed a solid colour\n");
      failures++;
      return;
    }
  }
}

static void test_degenerate_input(void) {
  uint8_t source[kSourceWidth * kBytesPerPixel];
  uint8_t target[kSourceWidth * kBytesPerPixel];
  memset(target, 0xAB, sizeof target);
  fill(source, kSourceWidth, 1, 9, 9, 9);
  scale_bgra_to(source, kSourceWidth, 1, kSourceWidth * kBytesPerPixel, target, kSourceWidth, 1);
  expect(target[0] == 9, "a single row scales");
  scale_bgra_to(source, 1, 1, kBytesPerPixel, target, kTargetWidth, kTargetHeight);
  expect(target[0] == 9, "a single pixel scales up");
  scale_bgra_to(NULL, kSourceWidth, 1, 0, target, kTargetWidth, kTargetHeight);
  scale_bgra_to(source, 0, 0, 0, target, kTargetWidth, kTargetHeight);
  expect(target[0] == 9, "an empty source leaves the target alone");
}

int main(void) {
  test_identity_copy();
  test_solid_colour_survives_scaling();
  test_stride_is_respected();
  test_half_and_double();
  test_degenerate_input();
  if (failures != 0) {
    printf("scale: %d failure(s)\n", failures);
    return 1;
  }
  printf("scale: ALL OK\n");
  return 0;
}
