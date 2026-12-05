#include "control_stream.h"

#include <arpa/inet.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <enet/enet.h>

#include "log.h"

// The client opens this many channels; a host must offer at least as many or the
// connect is rejected.
enum { kChannelCount = 0x30, kPeerCount = 1, kMaxServiceWaitMs = 1 };

struct control_stream {
  ENetHost *host;
  unsigned short port;
  uint64_t packets_received;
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

  // This ENet carries a sockaddr, so the wildcard comes from an empty sockaddr_in
  // rather than from an address constant.
  struct sockaddr_in any;
  memset(&any, 0, sizeof(any));
  any.sin_family = AF_INET;
  any.sin_addr.s_addr = htonl(INADDR_ANY);

  ENetAddress address;
  memset(&address, 0, sizeof(address));
  if (enet_address_set_address(&address, (struct sockaddr *)&any, sizeof(any)) != 0) {
    snprintf(error, error_size, "cannot build the control listen address");
    free(stream);
    return NULL;
  }
  // enet_address_set_port takes the port in host order in this fork, matching how the
  // client calls it.
  enet_address_set_port(&address, config->port);

  stream->host = enet_host_create(AF_INET, &address, kPeerCount, kChannelCount, 0, 0);
  if (stream->host == NULL) {
    // The usual cause is another process already holding the port, which the caller
    // has to know about because the session cannot start without it.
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
    // Short waits only: the caller owns the pacing loop for video, and a long wait
    // here would delay the frames that actually matter.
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
        // Dropping the payload is deliberate: no control message changes what this
        // server sends yet, and ENet's own pings are handled below it.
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
