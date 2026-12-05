// The control channel, over ENet on UDP 47999.
//
// Moonlight treats this channel as mandatory: with a server version at or above 5,
// the client establishes an ENet connection before it starts video and aborts the
// whole session if that fails. Nothing the server needs to do lives here yet, so
// this accepts the connection, keeps it serviced, and counts what arrives. ENet's
// own ping and acknowledgement machinery gives the client its round-trip estimate.

#ifndef TERMINAL_RDP_CONTROL_STREAM_H
#define TERMINAL_RDP_CONTROL_STREAM_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct control_stream control_stream_t;

typedef struct {
  unsigned short port;
} control_stream_config_t;

control_stream_t *control_stream_create(const control_stream_config_t *config, char *error,
                                        size_t error_size);

// Services the socket, waiting up to timeout_ms. Returns the number of events handled,
// or -1 on a fatal error.
int control_stream_service(control_stream_t *stream, int timeout_ms);

// True while a client is connected, which is what tells the caller a session is live.
bool control_stream_has_peer(const control_stream_t *stream);

uint64_t control_stream_packets_received(const control_stream_t *stream);

void control_stream_destroy(control_stream_t *stream);

#endif
