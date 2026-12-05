// Checks the datagram layout against the field definitions the client parses with.
//
// The client is the authority here: RtpVideoQueue.c decodes these bytes and asserts
// several invariants. A server that gets one byte wrong produces a session that
// connects, reports stats, and shows nothing.

#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "video_packet.h"

enum {
  kStatusOk = 200,
  kPacketSize = 1024,
  kFrameBytes = 5000,
  kOutputCapacity = 2048,
};

static int g_failures;

static void check(bool condition, const char *description)
{
  if (!condition) {
    printf("FAIL: %s\n", description);
    g_failures++;
  }
}

static unsigned int get_u32_le(const unsigned char *input)
{
  return (unsigned int)input[0] | ((unsigned int)input[1] << 8) | ((unsigned int)input[2] << 16) |
         ((unsigned int)input[3] << 24);
}

static unsigned int get_u32_be(const unsigned char *input)
{
  return ((unsigned int)input[0] << 24) | ((unsigned int)input[1] << 16) |
         ((unsigned int)input[2] << 8) | (unsigned int)input[3];
}

static unsigned int get_u16_be(const unsigned char *input)
{
  return ((unsigned int)input[0] << 8) | (unsigned int)input[1];
}

static void test_packet_count(void)
{
  // One packet has to hold the 8-byte frame header as well.
  size_t first_capacity = kPacketSize - VIDEO_NV_HEADER_SIZE - VIDEO_FRAME_HEADER_SIZE;
  size_t rest_capacity = kPacketSize - VIDEO_NV_HEADER_SIZE;
  check(video_packet_count(1, kPacketSize) == 1, "a tiny frame needs one packet");
  check(video_packet_count(first_capacity, kPacketSize) == 1,
        "a frame that exactly fills the first packet needs one");
  check(video_packet_count(first_capacity + 1, kPacketSize) == 2,
        "one byte over the first capacity needs two");
  check(video_packet_count(first_capacity + rest_capacity, kPacketSize) == 2,
        "a frame that exactly fills both needs two");
  check(video_packet_count(kFrameBytes, kPacketSize) ==
            (kFrameBytes - first_capacity + rest_capacity - 1) / rest_capacity + 1,
        "the count follows the payload capacities");
  check(video_packet_count(0, kPacketSize) == 1, "an empty frame still needs one packet");
  // A datagram with no room for a payload must be refused rather than looped over.
  check(video_packet_count(100, VIDEO_NV_HEADER_SIZE + VIDEO_FRAME_HEADER_SIZE) == 0,
        "a packet size with no payload room is refused");
}

static void test_single_packet_frame(void)
{
  unsigned char frame[64];
  for (size_t index = 0; index < sizeof(frame); index++) {
    frame[index] = (unsigned char)index;
  }

  video_packet_state_t state;
  memset(&state, 0, sizeof(state));
  state.packet_size = kPacketSize;
  state.sequence_number = 100;
  state.timestamp = 9000;
  state.ssrc = 0x11223344;
  state.stream_packet_index = 7;
  state.frame_index = 42;
  state.frame_type = 2;

  unsigned char output[kOutputCapacity];
  video_packet_result_t result;
  check(video_packet_build(&state, frame, sizeof(frame), 0, 1, output, sizeof(output), &result),
        "a single packet frame builds");
  check(result.last_of_frame, "the only packet ends the frame");

  check(output[0] == 0x90, "RTP byte 0 asks for version 2 and an extension");
  check(output[1] == 0, "packet type 0 marks video data");
  check(get_u16_be(output + 2) == 100, "sequence number is big-endian");
  check(get_u32_be(output + 4) == 9000, "timestamp is big-endian");
  check(get_u32_be(output + 8) == 0x11223344, "ssrc is big-endian");
  check(get_u32_be(output + 12) == 0, "extension bytes are zero");

  const unsigned char *nv = output + VIDEO_RTP_HEADER_SIZE;
  // The client shifts the field right by 8, so index 7 arrives as 7 << 8.
  check(get_u32_le(nv) == (7u << 8), "stream packet index sits in the top 24 bits");
  check(get_u32_le(nv + 4) == 42, "frame index is little-endian");
  check((nv[8] & 0x1) != 0, "the packet carries picture data");
  check((nv[8] & 0x4) != 0, "the first packet is a start of frame");
  check((nv[8] & 0x2) != 0, "the last packet is an end of frame");
  check(nv[9] == 0, "extra flags are clear, so no LTR marker");
  check(nv[10] == 0x10, "a single FEC block, as the client's legacy path expects");
  check(nv[11] == 0, "block 0 of 0");

  unsigned int fec_info = get_u32_le(nv + 12);
  check(((fec_info & 0xFFC00000) >> 22) == 1, "FEC info declares one data packet");
  check(((fec_info & 0x3FF000) >> 12) == 0, "FEC info marks this as packet index 0");
  check(((fec_info & 0xFF0) >> 4) == 0, "FEC info declares no parity packets");

  const unsigned char *frame_header = nv + VIDEO_NV_HEADER_SIZE;
  check(frame_header[0] == 0x01, "frame header starts with 0x01, the short form");
  check(frame_header[3] == 2, "frame header reports an IDR frame");
  check(memcmp(frame_header + VIDEO_FRAME_HEADER_SIZE, frame, sizeof(frame)) == 0,
        "payload follows the frame header unchanged");
  check(result.length == VIDEO_PACKET_OVERHEAD + VIDEO_FRAME_HEADER_SIZE + sizeof(frame),
        "reported length covers the headers and the payload");
}

static void test_multi_packet_frame(void)
{
  unsigned char frame[kFrameBytes];
  for (size_t index = 0; index < sizeof(frame); index++) {
    frame[index] = (unsigned char)(index * 7);
  }

  const size_t first_capacity = kPacketSize - VIDEO_NV_HEADER_SIZE - VIDEO_FRAME_HEADER_SIZE;
  const size_t rest_capacity = kPacketSize - VIDEO_NV_HEADER_SIZE;
  size_t count = video_packet_count(sizeof(frame), kPacketSize);
  check(count > 1, "the frame spans several packets");

  video_packet_state_t state;
  memset(&state, 0, sizeof(state));
  state.packet_size = kPacketSize;
  state.frame_index = 1;
  state.frame_type = 1;

  unsigned char output[kOutputCapacity];
  size_t frame_offset = 0;
  for (size_t index = 0; index < count; index++) {
    video_packet_result_t result;
    check(video_packet_build(&state, frame, sizeof(frame), index, count, output, sizeof(output),
                             &result),
          "each packet builds");
    check(result.last_of_frame == (index + 1 == count), "only the final packet ends the frame");

    const unsigned char *nv = output + VIDEO_RTP_HEADER_SIZE;
    bool start = (nv[8] & 0x4) != 0;
    check(start == (index == 0), "only the first packet is a start of frame");
    check(((get_u32_le(nv + 12) & 0xFFC00000) >> 22) == (unsigned int)count,
          "every packet declares the frame's packet count");
    check(((get_u32_le(nv + 12) & 0x3FF000) >> 12) == (unsigned int)index,
          "each packet declares its own FEC index");

    size_t payload_start = VIDEO_PACKET_OVERHEAD + (index == 0 ? VIDEO_FRAME_HEADER_SIZE : 0);
    size_t payload = result.length - payload_start;
    size_t expected = index == 0 ? first_capacity : rest_capacity;
    if (index + 1 == count) {
      expected = sizeof(frame) - frame_offset;
      check(payload == expected, "the final packet carries the remainder");
    } else {
      check(payload == expected, "a non-final packet fills a whole datagram");
      check(result.length == kPacketSize + VIDEO_RTP_HEADER_SIZE,
            "a non-final packet is the RTP header plus the negotiated packet size");
    }
    check(memcmp(output + payload_start, frame + frame_offset, payload) == 0,
          "payload continues the frame without gaps");
    frame_offset += payload;
  }
  check(frame_offset == sizeof(frame), "the packets cover the whole frame");
}

int main(void)
{
  test_packet_count();
  test_single_packet_frame();
  test_multi_packet_frame();

  if (g_failures == 0) {
    printf("video_packet: ALL OK\n");
    return 0;
  }
  printf("video_packet: %d failure(s)\n", g_failures);
  return 1;
}
