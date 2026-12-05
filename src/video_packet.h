#ifndef TERMINAL_RDP_VIDEO_PACKET_H
#define TERMINAL_RDP_VIDEO_PACKET_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum {
  VIDEO_RTP_HEADER_SIZE = 16,
  VIDEO_NV_HEADER_SIZE = 16,
  VIDEO_FRAME_HEADER_SIZE = 8,
  VIDEO_PACKET_OVERHEAD = VIDEO_RTP_HEADER_SIZE + VIDEO_NV_HEADER_SIZE,

  VIDEO_MAX_PACKETS_PER_FRAME = 1023,
};

typedef struct {

  size_t packet_size;
  uint16_t sequence_number;
  uint32_t timestamp;
  uint32_t ssrc;
  uint32_t stream_packet_index;
  uint32_t frame_index;
  uint8_t frame_type;
} video_packet_state_t;

typedef struct {
  size_t length;
  bool last_of_frame;
} video_packet_result_t;

size_t video_packet_count(size_t frame_size, size_t packet_size);

bool video_packet_build(const video_packet_state_t *state, const unsigned char *frame_data,
                        size_t frame_size, size_t packet_index, size_t packet_count,
                        unsigned char *output, size_t output_capacity,
                        video_packet_result_t *result);

#endif
