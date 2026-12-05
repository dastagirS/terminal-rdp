#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "encoder.h"
#include "encoder_internal.h"

enum {
  kFixtureWidth = 240,
  kFixtureHeight = 120,
  kLumaBlack = 16,
  kLumaWhite = 235,
  kChromaNeutral = 128,
  kTolerance = 2,
};

static int failures = 0;

static void expect_near(const char *label, int actual, int expected) {
  int difference = actual - expected;
  if (difference < 0) {
    difference = -difference;
  }
  if (difference > kTolerance) {
    printf("FAIL: %s: expected %d, got %d\n", label, expected, actual);
    failures++;
  }
}

static void convert_solid(uint8_t blue, uint8_t green, uint8_t red, uint8_t *nv12) {
  uint8_t *bgra = calloc((size_t)kFixtureWidth * kFixtureHeight, 4);
  if (bgra == NULL) {
    printf("FAIL: out of memory\n");
    failures++;
    return;
  }
  for (size_t pixel = 0; pixel < (size_t)kFixtureWidth * kFixtureHeight; pixel++) {
    bgra[pixel * 4] = blue;
    bgra[pixel * 4 + 1] = green;
    bgra[pixel * 4 + 2] = red;
    bgra[pixel * 4 + 3] = 255;
  }
  encoder_bgra_to_nv12(bgra, (size_t)kFixtureWidth * 4, nv12, kFixtureWidth, kFixtureHeight);
  free(bgra);
}

static void test_colour_conversion(void) {
  size_t nv12_bytes = (size_t)kFixtureWidth * kFixtureHeight * 3 / 2;
  uint8_t *nv12 = calloc(nv12_bytes, 1);
  if (nv12 == NULL) {
    printf("FAIL: out of memory\n");
    failures++;
    return;
  }
  const uint8_t *chroma = nv12 + (size_t)kFixtureWidth * kFixtureHeight;

  convert_solid(0, 0, 0, nv12);
  expect_near("black luma", nv12[0], kLumaBlack);
  expect_near("black blue difference", chroma[0], kChromaNeutral);
  expect_near("black red difference", chroma[1], kChromaNeutral);

  convert_solid(255, 255, 255, nv12);
  expect_near("white luma", nv12[0], kLumaWhite);
  expect_near("white blue difference", chroma[0], kChromaNeutral);
  expect_near("white red difference", chroma[1], kChromaNeutral);

  convert_solid(0, 0, 255, nv12);
  expect_near("red luma", nv12[0], 63);
  if (chroma[0] >= kChromaNeutral) {
    printf("FAIL: red blue difference should fall below neutral, got %u\n", chroma[0]);
    failures++;
  }
  if (chroma[1] <= kChromaNeutral) {
    printf("FAIL: red red difference should rise above neutral, got %u\n", chroma[1]);
    failures++;
  }

  convert_solid(255, 0, 0, nv12);
  if (chroma[0] <= kChromaNeutral) {
    printf("FAIL: blue blue difference should rise above neutral, got %u\n", chroma[0]);
    failures++;
  }
  if (chroma[1] >= kChromaNeutral) {
    printf("FAIL: blue red difference should fall below neutral, got %u\n", chroma[1]);
    failures++;
  }

  free(nv12);
}

static void test_odd_frame_is_ignored(void) {
  uint8_t frame[16];
  memset(frame, 0xAA, sizeof frame);
  uint8_t bgra[16];
  memset(bgra, 0x11, sizeof bgra);
  encoder_bgra_to_nv12(bgra, 4, frame, kFixtureWidth - 1, 2);
  for (size_t index = 0; index < sizeof frame; index++) {
    if (frame[index] != 0xAA) {
      printf("FAIL: an odd width still wrote to the output\n");
      failures++;
      return;
    }
  }
}

static void test_config_rejection(void) {
  char error[256];
  encoder_config_t config = {.width = kFixtureWidth - 1, .height = kFixtureHeight, .fps = 30,
                             .bitrate_kbps = 5000};
  encoder_t *encoder = encoder_create(config, error, sizeof error);
  if (encoder != NULL) {
    printf("FAIL: an odd width was accepted\n");
    encoder_destroy(encoder);
    failures++;
    return;
  }
  if (strstr(error, "even") == NULL) {
    printf("FAIL: odd width error does not explain itself: %s\n", error);
    failures++;
  }
}

static void test_outcome_is_explained(void) {
  char error[256];
  error[0] = '\0';
  encoder_config_t config = {.width = kFixtureWidth, .height = kFixtureHeight, .fps = 30,
                             .bitrate_kbps = 5000};
  encoder_t *encoder = encoder_create(config, error, sizeof error);
  if (encoder == NULL) {
    if (error[0] == '\0') {
      printf("FAIL: encoder_create failed without a reason\n");
      failures++;
    }
    return;
  }
  if (encoder_name(encoder) == NULL || encoder_name(encoder)[0] == '\0') {
    printf("FAIL: an open encoder has no name\n");
    failures++;
  }
  encoder_destroy(encoder);
}

static void test_describe(void) {
  char report[256];
  report[0] = '\0';
  encoder_describe(report, sizeof report);
  if (report[0] == '\0') {
    printf("FAIL: encoder_describe wrote nothing\n");
    failures++;
    return;
  }
  if (report[strlen(report) - 1] != '\n') {
    printf("FAIL: encoder_describe did not end its line: %s\n", report);
    failures++;
  }
}

int main(void) {
  test_colour_conversion();
  test_odd_frame_is_ignored();
  test_config_rejection();
  test_outcome_is_explained();
  test_describe();
  if (failures != 0) {
    printf("encoder: %d failure(s)\n", failures);
    return 1;
  }
  printf("encoder: ALL OK\n");
  return 0;
}
