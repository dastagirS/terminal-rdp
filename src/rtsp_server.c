#include "rtsp_server.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>

#include "log.h"
#include "rtsp.h"
#include "test_pattern.h"
#include "transport.h"
#include "video_sender.h"

enum {
  kRequestBufferBytes = 16384,
  kResponseBufferBytes = 16384,
  kSdpBufferBytes = 4096,
  kSessionIdBytes = 32,

  kReceiveTimeoutSeconds = 10,
  kStatusOk = 200,
  kStatusNotFound = 404,
};

struct rtsp_server {
  rtsp_server_config_t config;
  transport_t *transport;
  video_sender_t *sender;
  capture_t *capture;
  encoder_t *encoder;
  uint64_t sessions;
  char session_id[kSessionIdBytes];
  char sps_base64[256];
  char pps_base64[256];
};

static void release_session_devices(rtsp_server_t *server) {
  if (server->sender != NULL) {
    video_sender_stop(server->sender);
    video_sender_destroy(server->sender);
    server->sender = NULL;
  }
  if (server->encoder != NULL) {
    encoder_destroy(server->encoder);
    server->encoder = NULL;
  }
  if (server->capture != NULL) {
    capture_close(server->capture);
    server->capture = NULL;
  }
}


static unsigned int g_session_counter;

static void build_session_id(char *output, size_t capacity)
{
  g_session_counter++;
  struct timeval now;
  gettimeofday(&now, NULL);
  snprintf(output, capacity, "%08X%08X", (unsigned int)now.tv_sec,
           (unsigned int)(now.tv_usec & 0xFFFFFFFFu) ^ (g_session_counter * 2654435761u));
}

static bool read_request(const byte_stream_t *stream, char *buffer, size_t capacity, int *used,
                         char *error, size_t error_size)
{
  while (*used < (int)capacity - 1) {
    ssize_t count = stream->read(stream->context, buffer + *used, capacity - 1 - (size_t)*used);
    if (count <= 0) {
      if (*used == 0) {
        snprintf(error, error_size, "rtsp: the client closed the connection");
      } else {
        snprintf(error, error_size, "rtsp: the client stopped mid-request");
      }
      return false;
    }
    *used += (int)count;
    buffer[*used] = '\0';

    rtsp_request_t request;
    int consumed = rtsp_request_parse(buffer, (size_t)*used, &request);
    if (consumed < 0) {
      snprintf(error, error_size, "rtsp: malformed request");
      return false;
    }
    if (consumed > 0) {

      *used = consumed;
      return true;
    }
  }
  snprintf(error, error_size, "rtsp: request does not fit in %d bytes", (int)capacity);
  return false;
}

static int handle_options(rtsp_server_t *server, const rtsp_request_t *request, char *response,
                          size_t capacity)
{
  (void)server;
  const char *headers =
      "Public: OPTIONS, DESCRIBE, SETUP, ANNOUNCE, PLAY, TEARDOWN\r\n";
  return (int)rtsp_response_build(kStatusOk, "OK", request->cseq, headers, NULL, response,
                                  capacity);
}

static int handle_describe(rtsp_server_t *server, const rtsp_request_t *request, char *response,
                           size_t capacity)
{
  char sdp[kSdpBufferBytes];
  size_t sdp_length = rtsp_sdp_build(server->sps_base64, server->pps_base64, server->config.width,
                                     server->config.height, server->config.fps,
                                     server->config.video_port, server->config.audio_port,
                                     server->config.control_port, sdp, sizeof(sdp));
  if (sdp_length == 0) {
    return (int)rtsp_response_build(500, "Internal Server Error", request->cseq, NULL, NULL,
                                    response, capacity);
  }
  char headers[256];
  int written = snprintf(headers, sizeof(headers),
                         "Content-type: application/sdp\r\nContent-Length: %zu\r\n",
                         sdp_length);
  if (written < 0 || (size_t)written >= sizeof(headers)) {
    return 0;
  }
  return (int)rtsp_response_build(kStatusOk, "OK", request->cseq, headers, sdp, response,
                                  capacity);
}

static int handle_setup(rtsp_server_t *server, const rtsp_request_t *request, char *response,
                        size_t capacity)
{
  unsigned short port;
  if (strstr(request->target, "streamid=audio") != NULL) {
    port = server->config.audio_port;
  } else if (strstr(request->target, "streamid=control") != NULL) {
    port = server->config.control_port;
  } else if (strstr(request->target, "streamid=video") != NULL) {
    port = server->config.video_port;
  } else {
    return (int)rtsp_response_build(kStatusNotFound, "Not Found", request->cseq, NULL, NULL,
                                    response, capacity);
  }

  char headers[320];
  int written = snprintf(headers, sizeof(headers),
                         "Session: %s\r\n"
                         "Transport: RTP/AVP/UDP;unicast;server_port=%u;client_port=%u\r\n",
                         server->session_id, port, port);
  if (written < 0 || (size_t)written >= sizeof(headers)) {
    return 0;
  }
  return (int)rtsp_response_build(kStatusOk, "OK", request->cseq, headers, NULL, response,
                                  capacity);
}

static int handle_announce(rtsp_server_t *server, const rtsp_request_t *request, char *response,
                           size_t capacity)
{
  (void)server;
  return (int)rtsp_response_build(kStatusOk, "OK", request->cseq, NULL, NULL, response, capacity);
}

static int handle_play(rtsp_server_t *server, const rtsp_request_t *request, char *response,
                       size_t capacity, char *error, size_t error_size)
{
  release_session_devices(server);

  capture_t *capture = NULL;
  encoder_t *encoder = NULL;
  if (server->config.capture_screen) {
    capture_config_t capture_config;
    memset(&capture_config, 0, sizeof(capture_config));
    capture_config.include_cursor = true;
    capture = capture_open(&capture_config, error, error_size);
    if (capture == NULL) {
      log_error("capture: %s", error);
      return (int)rtsp_response_build(500, "Internal Server Error", request->cseq, NULL, NULL,
                                      response, capacity);
    }
    encoder_config_t encoder_config;
    memset(&encoder_config, 0, sizeof(encoder_config));
    encoder_config.width = (uint32_t)server->config.width;
    encoder_config.height = (uint32_t)server->config.height;
    encoder_config.fps = (uint32_t)server->config.fps;
    encoder_config.bitrate_kbps = server->config.bitrate_kbps;
    if (server->config.encoder_name != NULL) {
      encoder = encoder_create_named(server->config.encoder_name, encoder_config, error,
                                     error_size);
    } else {
      encoder = encoder_create(encoder_config, error, error_size);
    }
    if (encoder == NULL) {
      log_error("encoder: %s", error);
      capture_close(capture);
      return (int)rtsp_response_build(500, "Internal Server Error", request->cseq, NULL, NULL,
                                      response, capacity);
    }
    log_info("session: capturing %dx%d at %d fps with %s", server->config.width,
             server->config.height, server->config.fps, encoder_name(encoder));
  }

  video_sender_config_t config;
  memset(&config, 0, sizeof(config));
  config.listen_port = server->config.video_port;
  config.fps = server->config.fps;
  config.frame_width = server->config.width;
  config.frame_height = server->config.height;
  config.packet_size = 1024;
  config.capture = capture;
  config.encoder = encoder;

  server->capture = capture;
  server->encoder = encoder;
  server->sender = video_sender_create(&config, error, error_size);
  if (server->sender == NULL) {
    log_error("video: %s", error);
    release_session_devices(server);
    return (int)rtsp_response_build(500, "Internal Server Error", request->cseq, NULL, NULL,
                                    response, capacity);
  }
  if (!video_sender_start(server->sender, error, error_size)) {
    log_error("video: %s", error);
    video_sender_destroy(server->sender);
    server->sender = NULL;
    release_session_devices(server);
    return (int)rtsp_response_build(500, "Internal Server Error", request->cseq, NULL, NULL,
                                    response, capacity);
  }

  server->sessions++;
  log_info("rtsp: session %s playing %dx%d at %d fps, listening for pings on udp %u",
           server->session_id, server->config.width, server->config.height, server->config.fps,
           server->config.video_port);

  char headers[128];
  int written = snprintf(headers, sizeof(headers), "Session: %s\r\n", server->session_id);
  if (written < 0 || (size_t)written >= sizeof(headers)) {
    return 0;
  }
  return (int)rtsp_response_build(kStatusOk, "OK", request->cseq, headers, NULL, response,
                                  capacity);
}

static bool serve_one_request(rtsp_server_t *server, const byte_stream_t *stream, char *error,
                              size_t error_size)
{
  char request_buffer[kRequestBufferBytes];
  char response[kResponseBufferBytes];

  int used = 0;
  if (!read_request(stream, request_buffer, sizeof(request_buffer), &used, error, error_size)) {
    return false;
  }
  rtsp_request_t request;
  if (rtsp_request_parse(request_buffer, (size_t)used, &request) <= 0) {
    snprintf(error, error_size, "rtsp: request did not parse");
    return false;
  }
  log_debug("rtsp: %s %s", request.method, request.target);

  if (server->session_id[0] == '\0') {
    build_session_id(server->session_id, sizeof(server->session_id));
  }

  int response_length;
  if (strcmp(request.method, "OPTIONS") == 0) {
    response_length = handle_options(server, &request, response, sizeof(response));
  } else if (strcmp(request.method, "DESCRIBE") == 0) {
    response_length = handle_describe(server, &request, response, sizeof(response));
  } else if (strcmp(request.method, "SETUP") == 0) {
    response_length = handle_setup(server, &request, response, sizeof(response));
  } else if (strcmp(request.method, "ANNOUNCE") == 0) {
    response_length = handle_announce(server, &request, response, sizeof(response));
  } else if (strcmp(request.method, "PLAY") == 0) {
    response_length = handle_play(server, &request, response, sizeof(response), error,
                                  error_size);
  } else if (strcmp(request.method, "TEARDOWN") == 0) {
    rtsp_server_stop_session(server);
    response_length = (int)rtsp_response_build(kStatusOk, "OK", request.cseq, NULL, NULL,
                                               response, sizeof(response));
  } else {
    response_length = (int)rtsp_response_build(501, "Not Implemented", request.cseq, NULL, NULL,
                                               response, sizeof(response));
  }

  if (response_length <= 0) {
    snprintf(error, error_size, "rtsp: cannot build a reply to %s", request.method);
    return false;
  }
  if (stream->write(stream->context, response, (size_t)response_length) != response_length) {
    snprintf(error, error_size, "rtsp: cannot write the reply to %s", request.method);
    return false;
  }
  return true;
}

rtsp_server_t *rtsp_server_create(const rtsp_server_config_t *config, char *error,
                                  size_t error_size)
{
  if (config == NULL) {
    snprintf(error, error_size, "rtsp server needs a configuration");
    return NULL;
  }
  rtsp_server_t *server = calloc(1, sizeof(*server));
  if (server == NULL) {
    snprintf(error, error_size, "out of memory for the rtsp server");
    return NULL;
  }
  server->config = *config;

  size_t sps_size = 0;
  size_t pps_size = 0;
  const unsigned char *sps = test_pattern_sps(&sps_size);
  const unsigned char *pps = test_pattern_pps(&pps_size);
  if (rtsp_base64_encode(sps, sps_size, server->sps_base64, sizeof(server->sps_base64)) == 0 ||
      rtsp_base64_encode(pps, pps_size, server->pps_base64, sizeof(server->pps_base64)) == 0) {
    snprintf(error, error_size, "rtsp: cannot encode the parameter sets for the SDP");
    free(server);
    return NULL;
  }

  transport_config_t transport_config;
  memset(&transport_config, 0, sizeof(transport_config));
  transport_config.port = config->port;
  transport_config.plain = true;

  transport_config.quiet_plain_warning = true;

  server->transport = transport_create(&transport_config, error, error_size);
  if (server->transport == NULL) {
    free(server);
    return NULL;
  }
  log_info("rtsp: listener on port %u", config->port);
  return server;
}

int rtsp_server_native_fd(rtsp_server_t *server)
{
  return server == NULL ? -1 : transport_native_fd(server->transport);
}

int rtsp_server_service(rtsp_server_t *server, char *error, size_t error_size)
{
  if (server == NULL || server->transport == NULL) {
    snprintf(error, error_size, "rtsp server is not open");
    return -1;
  }

  byte_stream_t stream;
  void *connection = NULL;
  transport_accept_result_t accepted =
      transport_accept_ready(server->transport, &stream, &connection, error, error_size);
  if (accepted != TRANSPORT_ACCEPTED) {
    return accepted == TRANSPORT_TIMEOUT ? 0 : -1;
  }

  struct timeval timeout;
  timeout.tv_sec = kReceiveTimeoutSeconds;
  timeout.tv_usec = 0;
  int fd = transport_connection_fd(server->transport, connection);
  if (fd >= 0) {
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
  }
  char handshake_error[256];
  bool completed =
      serve_one_request(server, &stream, handshake_error, sizeof(handshake_error));
  if (!completed) {
    log_warn("%s", handshake_error);
  }
  transport_connection_close(server->transport, connection);
  return completed ? 1 : 0;
}

void rtsp_server_stop_session(rtsp_server_t *server)
{
  if (server == NULL) {
    return;
  }
  release_session_devices(server);

  server->session_id[0] = '\0';
}

bool rtsp_server_streaming(const rtsp_server_t *server)
{
  return server != NULL && server->sender != NULL && video_sender_running(server->sender);
}

uint64_t rtsp_server_sessions(const rtsp_server_t *server)
{
  return server == NULL ? 0 : server->sessions;
}

uint64_t rtsp_server_frames_sent(const rtsp_server_t *server)
{
  return server == NULL ? 0 : video_sender_frames_sent(server->sender);
}

void rtsp_server_destroy(rtsp_server_t *server)
{
  if (server == NULL) {
    return;
  }
  rtsp_server_stop_session(server);
  if (server->transport != NULL) {
    transport_destroy(server->transport);
    server->transport = NULL;
  }
  free(server);
}
