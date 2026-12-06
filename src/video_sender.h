#ifndef TERMINAL_RDP_VIDEO_SENDER_H
#define TERMINAL_RDP_VIDEO_SENDER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "capture.h"
#include "encoder.h"

typedef struct video_sender video_sender_t;

enum { VIDEO_SENDER_ADDRESS_MAX = 64 };

typedef struct {

  unsigned short listen_port;
  int fps;
  int frame_width;
  int frame_height;

  size_t packet_size;

  capture_t *capture;
  encoder_t *encoder;
} video_sender_config_t;

video_sender_t *video_sender_create(const video_sender_config_t *config, char *error,
                                    size_t error_size);

bool video_sender_start(video_sender_t *sender, char *error, size_t error_size);

void video_sender_stop(video_sender_t *sender);

void video_sender_destroy(video_sender_t *sender);

bool video_sender_running(const video_sender_t *sender);

bool video_sender_is_live(const video_sender_t *sender);

uint64_t video_sender_frames_sent(const video_sender_t *sender);

uint64_t video_sender_bytes_sent(const video_sender_t *sender);

#endif
