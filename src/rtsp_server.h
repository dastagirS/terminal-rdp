// Serves the RTSP handshake on the port /launch advertises, and starts the video
// sender when the client says PLAY.
//
// One session at a time, matching the control plane: /launch already refuses a second
// client, so this layer only has to track the session it was given.

#ifndef TERMINAL_RDP_RTSP_SERVER_H
#define TERMINAL_RDP_RTSP_SERVER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct rtsp_server rtsp_server_t;

typedef struct {
  unsigned short port;
  // The RTSP socket is always plain TCP: rtspenc:// does not mean TLS, it means the
  // RTSP messages themselves are encrypted with the session key. Advertising rtsp://
  // tells the client to send them as plain text instead.
  int width;
  int height;
  int fps;
  // Port numbers advertised to the client, which it then binds locally.
  unsigned short video_port;
  unsigned short audio_port;
  unsigned short control_port;
} rtsp_server_config_t;

rtsp_server_t *rtsp_server_create(const rtsp_server_config_t *config, char *error,
                                  size_t error_size);

// The listening socket, so the serve loop can wait on it with select.
int rtsp_server_native_fd(rtsp_server_t *server);

// Accepts one connection and runs the whole handshake on it, blocking for as long as
// the client takes. Returns the number of requests answered, or -1 on failure.
int rtsp_server_service(rtsp_server_t *server, char *error, size_t error_size);

// Stops any running video, for example when the control plane reports /cancel.
void rtsp_server_stop_session(rtsp_server_t *server);

bool rtsp_server_streaming(const rtsp_server_t *server);

uint64_t rtsp_server_sessions(const rtsp_server_t *server);

uint64_t rtsp_server_frames_sent(const rtsp_server_t *server);

void rtsp_server_destroy(rtsp_server_t *server);

#endif
