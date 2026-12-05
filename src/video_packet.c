#include "video_packet.h"

#include <string.h>

// From the vendored Video.h.
enum {
  kFlagContainsPicData = 0x1,
  kFlagEndOfFrame = 0x2,
  kFlagStartOfFrame = 0x4,
  kRtpVersionTwoWithExtension = 0x90,
};

// A single FEC block covering the whole frame: the client's legacy compatibility
// path sets the same value, so a server that sends no parity packets looks normal.
enum { kMultiFecFlagsSingleBlock = 0x10 };

// fecInfo bit layout, as decoded by RtpVideoQueue.c: data packet count in the top
// ten bits, this packet's FEC index next, parity percentage in the low byte.
static uint32_t pack_fec_info(size_t packet_count, size_t packet_index, int fec_percentage)
{
  uint32_t count = (uint32_t)packet_count & 0x3FF;
  uint32_t index = (uint32_t)packet_index & 0x3FF;
  return (count << 22) | (index << 12) | (((uint32_t)fec_percentage & 0xFF) << 4);
}

static void put_u16_be(unsigned char *output, unsigned short value)
{
  output[0] = (unsigned char)(value >> 8);
  output[1] = (unsigned char)(value & 0xFF);
}

static void put_u32_be(unsigned char *output, uint32_t value)
{
  output[0] = (unsigned char)(value >> 24);
  output[1] = (unsigned char)((value >> 16) & 0xFF);
  output[2] = (unsigned char)((value >> 8) & 0xFF);
  output[3] = (unsigned char)(value & 0xFF);
}

static void put_u32_le(unsigned char *output, uint32_t value)
{
  output[0] = (unsigned char)(value & 0xFF);
  output[1] = (unsigned char)((value >> 8) & 0xFF);
  output[2] = (unsigned char)((value >> 16) & 0xFF);
  output[3] = (unsigned char)((value >> 24) & 0xFF);
}

size_t video_packet_count(size_t frame_size, size_t packet_size)
{
  // packet_size counts the NV header and payload only; the RTP header is extra.
  if (packet_size <= VIDEO_NV_HEADER_SIZE + VIDEO_FRAME_HEADER_SIZE) {
    return 0;
  }
  // The frame header rides in the first packet, so the first chunk is shorter.
  size_t first_capacity = packet_size - VIDEO_NV_HEADER_SIZE - VIDEO_FRAME_HEADER_SIZE;
  size_t rest_capacity = packet_size - VIDEO_NV_HEADER_SIZE;
  if (frame_size <= first_capacity) {
    return 1;
  }
  size_t remaining = frame_size - first_capacity;
  size_t rest = (remaining + rest_capacity - 1) / rest_capacity;
  if (rest + 1 > VIDEO_MAX_PACKETS_PER_FRAME) {
    return 0;
  }
  return rest + 1;
}

bool video_packet_build(const video_packet_state_t *state, const unsigned char *frame_data,
                        size_t frame_size, size_t packet_index, size_t packet_count,
                        unsigned char *output, size_t output_capacity,
                        video_packet_result_t *result)
{
  if (state == NULL || frame_data == NULL || output == NULL || result == NULL) {
    return false;
  }
  // A datagram is the RTP header plus the negotiated packet size.
  size_t datagram_size = state->packet_size + VIDEO_RTP_HEADER_SIZE;
  if (packet_count == 0 || packet_index >= packet_count || output_capacity < datagram_size) {
    return false;
  }
  // A frame that fits in one packet still needs room for the frame header.
  if (state->packet_size <= VIDEO_NV_HEADER_SIZE + VIDEO_FRAME_HEADER_SIZE) {
    return false;
  }

  const size_t first_capacity = state->packet_size - VIDEO_NV_HEADER_SIZE - VIDEO_FRAME_HEADER_SIZE;
  const size_t rest_capacity = state->packet_size - VIDEO_NV_HEADER_SIZE;

  size_t offset;
  size_t capacity;
  if (packet_index == 0) {
    offset = 0;
    capacity = first_capacity;
  } else {
    offset = first_capacity + (packet_index - 1) * rest_capacity;
    capacity = rest_capacity;
  }
  if (offset > frame_size) {
    return false;
  }
  size_t available = frame_size - offset;
  size_t payload = available < capacity ? available : capacity;
  bool last = packet_index + 1 == packet_count;

  unsigned char *cursor = output;
  // RTP header. FLAG_EXTENSION is mandatory for every server the client supports.
  cursor[0] = kRtpVersionTwoWithExtension;
  cursor[1] = 0;
  put_u16_be(cursor + 2, state->sequence_number);
  put_u32_be(cursor + 4, state->timestamp);
  put_u32_be(cursor + 8, state->ssrc);
  // The four extension bytes the client skips unconditionally.
  put_u32_be(cursor + 12, 0);
  cursor += VIDEO_RTP_HEADER_SIZE;

  unsigned char flags = kFlagContainsPicData;
  if (packet_index == 0) {
    flags |= kFlagStartOfFrame;
  }
  if (last) {
    flags |= kFlagEndOfFrame;
  }

  // The client does `streamPacketIndex >>= 8; &= 0xFFFFFF` before comparing it with
  // the previous packet's index, so the index lives in the top 24 bits and the low
  // byte is unused. Writing it plainly makes every packet look like index 0, which
  // the client reports as a corrupt frame for every frame.
  put_u32_le(cursor + 0, (state->stream_packet_index & 0xFFFFFF) << 8);
  put_u32_le(cursor + 4, state->frame_index);
  cursor[8] = flags;
  cursor[9] = 0;  // extraFlags
  cursor[10] = kMultiFecFlagsSingleBlock;
  cursor[11] = 0;  // multiFecBlocks: block 0 of 0
  // No parity packets are sent, so the percentage is zero and the client needs only
  // the data packets it is told to expect.
  put_u32_le(cursor + 12, pack_fec_info(packet_count, packet_index, 0));
  cursor += VIDEO_NV_HEADER_SIZE;

  if (packet_index == 0) {
    memset(cursor, 0, VIDEO_FRAME_HEADER_SIZE);
    cursor[0] = 0x01;                // the client reads this as "8 byte header"
    cursor[3] = state->frame_type;   // 1 P-frame, 2 IDR
    cursor += VIDEO_FRAME_HEADER_SIZE;
  }

  memcpy(cursor, frame_data + offset, payload);
  cursor += payload;

  result->length = (size_t)(cursor - output);
  result->last_of_frame = last;

  // The client asserts that every non-final packet carries exactly packetSize bytes
  // after the RTP header, so a short one would be a protocol error rather than a
  // mistake it could recover from.
  if (!last && result->length != datagram_size) {
    return false;
  }
  return true;
}
