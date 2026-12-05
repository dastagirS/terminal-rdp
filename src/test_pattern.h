#ifndef TERMINAL_RDP_TEST_PATTERN_H
#define TERMINAL_RDP_TEST_PATTERN_H

#include <stdbool.h>
#include <stddef.h>

typedef struct {
  const unsigned char *data;
  size_t size;
  bool keyframe;
} test_pattern_frame_t;

int test_pattern_width(void);

int test_pattern_height(void);

int test_pattern_fps(void);

int test_pattern_frame_count(void);

const test_pattern_frame_t *test_pattern_frames(void);

const unsigned char *test_pattern_sps(size_t *size);

const unsigned char *test_pattern_pps(size_t *size);

#endif
