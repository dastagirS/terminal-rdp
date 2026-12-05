#ifndef TERMINAL_RDP_TRANSPORT_H
#define TERMINAL_RDP_TRANSPORT_H

#include <stdbool.h>
#include <stddef.h>

#include "http_server.h"

typedef struct transport transport_t;

typedef struct {
  unsigned short port;

  bool plain;
  const char *certificate_path;
  const char *key_path;

  bool quiet_plain_warning;
} transport_config_t;

typedef enum {
  TRANSPORT_ACCEPTED = 0,
  TRANSPORT_TIMEOUT = 1,
  TRANSPORT_FAILED = 2,
} transport_accept_result_t;

transport_t *transport_create(const transport_config_t *config, char *error, size_t error_size);

int transport_native_fd(transport_t *transport);

transport_accept_result_t transport_accept_ready(transport_t *transport, byte_stream_t *stream,
                                                void **connection, char *error, size_t error_size);

const char *transport_local_address(transport_t *transport, void *connection);

const char *transport_peer_address(transport_t *transport, void *connection);

int transport_connection_fd(transport_t *transport, void *connection);

void transport_connection_close(transport_t *transport, void *connection);

void transport_destroy(transport_t *transport);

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
