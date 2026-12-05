// Sends the canned H.264 loop to the client's video port, packed the way
// moonlight-common-c reassembles frames.
//
// Pacing is deadline based: each frame is due at a fixed interval from the start of
// the session, so scheduling jitter does not accumulate into a drifting stream.

#ifndef TERMINAL_RDP_VIDEO_SENDER_H
#define TERMINAL_RDP_VIDEO_SENDER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct video_sender video_sender_t;

enum { VIDEO_SENDER_ADDRESS_MAX = 64 };

typedef struct {
  // The port the client pings. Moonlight binds its video socket to an ephemeral port
  // and announces it by sending pings here, so the peer address is learned from the
  // first packet that arrives rather than configured.
  unsigned short listen_port;
  int fps;
  // Datagram size the client expects, from its packetSize attribute.
  size_t packet_size;
} video_sender_config_t;

video_sender_t *video_sender_create(const video_sender_config_t *config, char *error,
                                    size_t error_size);

bool video_sender_start(video_sender_t *sender, char *error, size_t error_size);

// Asks the thread to stop and waits for it, so nothing writes to a closed socket.
void video_sender_stop(video_sender_t *sender);

void video_sender_destroy(video_sender_t *sender);

bool video_sender_running(const video_sender_t *sender);

uint64_t video_sender_frames_sent(const video_sender_t *sender);

uint64_t video_sender_bytes_sent(const video_sender_t *sender);

#endif
