// Packs H.264 frames the way moonlight-common-c expects to receive them.
//
// Layout per datagram, from the vendored Video.h and RtpVideoQueue.c:
//   12-byte RTP header, then 4 extension bytes because FLAG_EXTENSION is required
//   16-byte NV_VIDEO_PACKET: packet index, frame index, flags, FEC fields
//   payload
// The first packet of a frame additionally starts with an 8-byte frame header whose
// first byte is 0x01 and whose fourth byte is the frame type.
//
// Every packet except the last of a frame must carry exactly packetSize - 16 payload
// bytes; the client asserts that while reassembling.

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
  // One frame cannot need more packets than this; the count travels in 10 bits.
  VIDEO_MAX_PACKETS_PER_FRAME = 1023,
};

typedef struct {
  // Declared size of a whole datagram, which is the client's packetSize.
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

// How many datagrams a frame needs, or 0 if it needs more than the format allows.
size_t video_packet_count(size_t frame_size, size_t packet_size);

// Writes one datagram for the given packet index. Returns false if the arguments do
// not fit the format, which is a programming error rather than a peer problem.
bool video_packet_build(const video_packet_state_t *state, const unsigned char *frame_data,
                        size_t frame_size, size_t packet_index, size_t packet_count,
                        unsigned char *output, size_t output_capacity,
                        video_packet_result_t *result);

#endif
