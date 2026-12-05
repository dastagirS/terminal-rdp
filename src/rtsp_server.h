#ifndef TERMINAL_RDP_RTSP_SERVER_H
#define TERMINAL_RDP_RTSP_SERVER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct rtsp_server rtsp_server_t;

typedef struct {
  unsigned short port;

  int width;
  int height;
  int fps;

  bool capture_screen;
  const char *encoder_name;
  unsigned bitrate_kbps;

  unsigned short video_port;
  unsigned short audio_port;
  unsigned short control_port;
} rtsp_server_config_t;

rtsp_server_t *rtsp_server_create(const rtsp_server_config_t *config, char *error,
                                  size_t error_size);

int rtsp_server_native_fd(rtsp_server_t *server);

int rtsp_server_service(rtsp_server_t *server, char *error, size_t error_size);

void rtsp_server_stop_session(rtsp_server_t *server);

bool rtsp_server_streaming(const rtsp_server_t *server);

uint64_t rtsp_server_sessions(const rtsp_server_t *server);

uint64_t rtsp_server_frames_sent(const rtsp_server_t *server);

void rtsp_server_destroy(rtsp_server_t *server);

#endif
