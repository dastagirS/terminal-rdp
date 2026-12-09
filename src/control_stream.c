#include "control_stream.h"

#include <arpa/inet.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <enet/enet.h>

#include "log.h"

enum { kChannelCount = 0x30, kPeerCount = 1, kMaxServiceWaitMs = 1 };

struct control_stream {
  ENetHost *host;
  unsigned short port;
  uint64_t packets_received;
  control_stream_input_fn on_input;
  void *context;
};

static bool g_initialized;

control_stream_t *control_stream_create(const control_stream_config_t *config, char *error,
                                        size_t error_size)
{
  if (config == NULL) {
    snprintf(error, error_size, "control stream needs a configuration");
    return NULL;
  }
  if (!g_initialized) {
    if (enet_initialize() != 0) {
      snprintf(error, error_size, "cannot initialize ENet");
      return NULL;
    }
    g_initialized = true;
  }

  control_stream_t *stream = calloc(1, sizeof(*stream));
  if (stream == NULL) {
    snprintf(error, error_size, "out of memory for the control stream");
    return NULL;
  }

  struct sockaddr_in any;
  memset(&any, 0, sizeof(any));
  any.sin_family = AF_INET;
  any.sin_addr.s_addr = htonl(INADDR_ANY);

  stream->on_input = config->on_input;
  stream->context = config->context;

  ENetAddress address;
  memset(&address, 0, sizeof(address));
  if (enet_address_set_address(&address, (struct sockaddr *)&any, sizeof(any)) != 0) {
    snprintf(error, error_size, "cannot build the control listen address");
    free(stream);
    return NULL;
  }

  enet_address_set_port(&address, config->port);

  stream->host = enet_host_create(AF_INET, &address, kPeerCount, kChannelCount, 0, 0);
  if (stream->host == NULL) {

    snprintf(error, error_size, "cannot listen for control on udp port %u", config->port);
    free(stream);
    return NULL;
  }
  stream->port = config->port;
  log_info("control: ENet listener on udp port %u", config->port);
  return stream;
}

int control_stream_service(control_stream_t *stream, int timeout_ms)
{
  if (stream == NULL || stream->host == NULL) {
    return -1;
  }
  if (timeout_ms > kMaxServiceWaitMs) {

    timeout_ms = kMaxServiceWaitMs;
  }

  ENetEvent event;
  int count = 0;
  while (enet_host_service(stream->host, &event, count == 0 ? (enet_uint32)timeout_ms : 0) > 0) {
    count++;
    switch (event.type) {
      case ENET_EVENT_TYPE_CONNECT:
        log_info("control: client connected");
        break;
      case ENET_EVENT_TYPE_RECEIVE:
        stream->packets_received++;
        if (stream->on_input != NULL && event.packet->dataLength > 0) {
          stream->on_input(stream->context, event.packet->data, event.packet->dataLength);
        }
        enet_packet_destroy(event.packet);
        break;
      case ENET_EVENT_TYPE_DISCONNECT:
        log_info("control: client disconnected after %llu packets",
                 (unsigned long long)stream->packets_received);
        break;
      case ENET_EVENT_TYPE_NONE:
        break;
    }
  }
  return count;
}

bool control_stream_has_peer(const control_stream_t *stream)
{
  if (stream == NULL || stream->host == NULL) {
    return false;
  }
  for (size_t index = 0; index < stream->host->peerCount; index++) {
    if (stream->host->peers[index].state == ENET_PEER_STATE_CONNECTED) {
      return true;
    }
  }
  return false;
}

uint64_t control_stream_packets_received(const control_stream_t *stream)
{
  return stream == NULL ? 0 : stream->packets_received;
}

void control_stream_destroy(control_stream_t *stream)
{
  if (stream == NULL) {
    return;
  }
  if (stream->host != NULL) {
    enet_host_destroy(stream->host);
    stream->host = NULL;
  }
  free(stream);
}
