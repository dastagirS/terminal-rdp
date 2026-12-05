// Chooses a listener implementation for one port.
//
// The choice lives in one place so the HTTP layer never learns whether its bytes
// arrived over a socket or a TLS session, and so both backends can be built on
// every platform.

#include "transport.h"

#include <stdio.h>
#include <stdlib.h>

struct transport {
  transport_backend_t backend;
};

transport_t *transport_create(const transport_config_t *config, char *error, size_t error_size)
{
  transport_t *transport = calloc(1, sizeof(*transport));
  if (transport == NULL) {
    snprintf(error, error_size, "out of memory creating the listener");
    return NULL;
  }

  bool opened = config->plain
                    ? plain_transport_open(config, &transport->backend, error, error_size)
                    : tls_transport_open(config, &transport->backend, error, error_size);
  if (!opened) {
    free(transport);
    return NULL;
  }
  return transport;
}

int transport_native_fd(transport_t *transport)
{
  return transport->backend.native_fd(transport->backend.implementation);
}

transport_accept_result_t transport_accept_ready(transport_t *transport, byte_stream_t *stream,
                                                void **connection, char *error, size_t error_size)
{
  return transport->backend.accept(transport->backend.implementation, stream, connection, error,
                                   error_size);
}

const char *transport_local_address(transport_t *transport, void *connection)
{
  if (transport == NULL || transport->backend.local_address == NULL || connection == NULL) {
    return "";
  }
  return transport->backend.local_address(transport->backend.implementation, connection);
}

const char *transport_peer_address(transport_t *transport, void *connection)
{
  if (transport == NULL || transport->backend.peer_address == NULL || connection == NULL) {
    return "";
  }
  return transport->backend.peer_address(transport->backend.implementation, connection);
}

int transport_connection_fd(transport_t *transport, void *connection)
{
  if (transport == NULL || transport->backend.connection_fd == NULL || connection == NULL) {
    return -1;
  }
  return transport->backend.connection_fd(transport->backend.implementation, connection);
}

void transport_connection_close(transport_t *transport, void *connection)
{
  transport->backend.close_connection(transport->backend.implementation, connection);
}

void transport_destroy(transport_t *transport)
{
  if (transport == NULL) {
    return;
  }
  transport->backend.destroy(transport->backend.implementation);
  free(transport);
}
