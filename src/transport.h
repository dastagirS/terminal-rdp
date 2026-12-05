#ifndef TERMINAL_RDP_TRANSPORT_H
#define TERMINAL_RDP_TRANSPORT_H

#include <stdbool.h>
#include <stddef.h>

#include "http_server.h"

// A listener that hands back byte streams. The HTTP layer above knows nothing
// about who carries the bytes: an unencrypted socket for loopback testing, or
// OpenSSL TLS on the Linux host that actually serves streams.
typedef struct transport transport_t;

typedef struct {
  unsigned short port;
  // Unencrypted listener, used only for loopback testing of the HTTP layer.
  bool plain;
  const char *certificate_path;
  const char *key_path;
  // RTSP is plain TCP by protocol, so its listener must not warn about that.
  bool quiet_plain_warning;
} transport_config_t;

typedef enum {
  TRANSPORT_ACCEPTED = 0,
  TRANSPORT_TIMEOUT = 1,
  TRANSPORT_FAILED = 2,
} transport_accept_result_t;

transport_t *transport_create(const transport_config_t *config, char *error, size_t error_size);

// The listening socket, so one loop can wait on several transports at once with
// select. The serve command runs two: plain for /serverinfo, TLS for the rest.
int transport_native_fd(transport_t *transport);

// Accepts one connection that select already reported as readable. On ACCEPTED,
// connection must be released with transport_connection_close.
transport_accept_result_t transport_accept_ready(transport_t *transport, byte_stream_t *stream,
                                                void **connection, char *error, size_t error_size);

// The address the peer reached this listener on, which is the address it must dial
// back for the rest of the session. On a host with both a LAN and a Tailscale
// address, this is the only way to know which one the client used.
const char *transport_local_address(transport_t *transport, void *connection);

// The peer that opened the connection: its address, and the socket for socket options
// such as a receive timeout.
const char *transport_peer_address(transport_t *transport, void *connection);

int transport_connection_fd(transport_t *transport, void *connection);

void transport_connection_close(transport_t *transport, void *connection);

void transport_destroy(transport_t *transport);

// Backends. Only one is selected per listener, so each keeps its own state and the
// dispatcher in transport.c holds the vtable.
typedef struct {
  transport_accept_result_t (*accept)(void *implementation, byte_stream_t *stream,
                                      void **connection, char *error, size_t error_size);
  int (*native_fd)(void *implementation);
  const char *(*local_address)(void *implementation, void *connection);
  const char *(*peer_address)(void *implementation, void *connection);
  int (*connection_fd)(void *implementation, void *connection);
  void (*close_connection)(void *implementation, void *connection);
  void (*destroy)(void *implementation);
  void *implementation;
} transport_backend_t;

bool plain_transport_open(const transport_config_t *config, transport_backend_t *backend,
                          char *error, size_t error_size);
bool tls_transport_open(const transport_config_t *config, transport_backend_t *backend,
                        char *error, size_t error_size);

#endif
