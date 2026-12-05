// Unencrypted listener over POSIX sockets.
//
// Moonlight clients require TLS on the control ports, so this exists for local
// testing of the HTTP and session layers only. It logs a warning for that reason,
// and the serve command reaches it only through an explicit flag.

#include <errno.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>

#include "log.h"
#include "transport.h"

static const int kListenBacklog = 4;

typedef struct {
  int listen_fd;
  unsigned short port;
} plain_listener_t;

typedef struct {
  int fd;
  // The local address the client reached us on, and the client's own address, both
  // captured at accept time.
  char local_address[INET_ADDRSTRLEN];
  char peer_address[INET_ADDRSTRLEN];
} plain_connection_t;

static transport_accept_result_t plain_accept(void *implementation, byte_stream_t *stream,
                                              void **connection, char *error, size_t error_size);

static int plain_native_fd(void *implementation);

static const char *plain_local_address(void *implementation, void *connection);

static const char *plain_peer_address(void *implementation, void *connection);

static int plain_connection_fd(void *implementation, void *connection);

static void plain_close_connection(void *implementation, void *connection);

static void plain_destroy(void *implementation);

static ssize_t stream_read(void *context, void *buffer, size_t capacity)
{
  plain_connection_t *connection = context;
  for (;;) {
    ssize_t count = recv(connection->fd, buffer, capacity, 0);
    if (count < 0 && errno == EINTR) {
      continue;
    }
    return count;
  }
}

static ssize_t stream_write(void *context, const void *buffer, size_t length)
{
  plain_connection_t *connection = context;
  size_t sent = 0;
  while (sent < length) {
    ssize_t count = send(connection->fd, (const unsigned char *)buffer + sent, length - sent, 0);
    if (count < 0) {
      if (errno == EINTR) {
        continue;
      }
      return -1;
    }
    sent += (size_t)count;
  }
  return (ssize_t)sent;
}

bool plain_transport_open(const transport_config_t *config, transport_backend_t *backend, char *error,
                          size_t error_size)
{
  plain_listener_t *listener = calloc(1, sizeof(*listener));
  if (listener == NULL) {
    snprintf(error, error_size, "out of memory creating the listener");
    return false;
  }
  listener->port = config->port;
  listener->listen_fd = -1;

  listener->listen_fd = socket(AF_INET, SOCK_STREAM, 0);
  if (listener->listen_fd < 0) {
    snprintf(error, error_size, "cannot create a socket: %s", strerror(errno));
    free(listener);
    return false;
  }

  int reuse = 1;
  setsockopt(listener->listen_fd, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));

  struct sockaddr_in address;
  memset(&address, 0, sizeof(address));
  address.sin_family = AF_INET;
  address.sin_addr.s_addr = htonl(INADDR_ANY);
  address.sin_port = htons(config->port);

  if (bind(listener->listen_fd, (struct sockaddr *)&address, sizeof(address)) != 0) {
    snprintf(error, error_size, "cannot bind port %u: %s", config->port, strerror(errno));
    plain_destroy(listener);
    return false;
  }
  if (listen(listener->listen_fd, kListenBacklog) != 0) {
    snprintf(error, error_size, "cannot listen on port %u: %s", config->port, strerror(errno));
    plain_destroy(listener);
    return false;
  }

  if (!config->quiet_plain_warning) {
    log_warn("transport: port %u is unencrypted; for loopback testing only", config->port);
  }
  backend->accept = plain_accept;
  backend->native_fd = plain_native_fd;
  backend->local_address = plain_local_address;
  backend->peer_address = plain_peer_address;
  backend->connection_fd = plain_connection_fd;
  backend->close_connection = plain_close_connection;
  backend->destroy = plain_destroy;
  backend->implementation = listener;
  return true;
}

static transport_accept_result_t plain_accept(void *implementation, byte_stream_t *stream,
                                              void **connection, char *error, size_t error_size)
{
  plain_listener_t *listener = implementation;

  int fd = accept(listener->listen_fd, NULL, NULL);
  if (fd < 0) {
    snprintf(error, error_size, "cannot accept a connection: %s", strerror(errno));
    return TRANSPORT_FAILED;
  }
  int no_delay = 1;
  setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &no_delay, sizeof(no_delay));

  plain_connection_t *plain = calloc(1, sizeof(*plain));
  if (plain == NULL) {
    snprintf(error, error_size, "out of memory tracking a connection");
    close(fd);
    return TRANSPORT_FAILED;
  }
  plain->fd = fd;

  // getsockname on the accepted socket reports the address the client dialed,
  // which is the address it can reach again for the rest of the session.
  struct sockaddr_in local;
  socklen_t local_length = sizeof(local);
  if (getsockname(fd, (struct sockaddr *)&local, &local_length) == 0) {
    if (inet_ntop(AF_INET, &local.sin_addr, plain->local_address,
                  sizeof(plain->local_address)) == NULL) {
      plain->local_address[0] = '\0';
    }
  }

  struct sockaddr_in peer;
  socklen_t peer_length = sizeof(peer);
  if (getpeername(fd, (struct sockaddr *)&peer, &peer_length) == 0) {
    if (inet_ntop(AF_INET, &peer.sin_addr, plain->peer_address, sizeof(plain->peer_address)) ==
        NULL) {
      plain->peer_address[0] = '\0';
    }
  }

  stream->read = stream_read;
  stream->write = stream_write;
  stream->context = plain;
  *connection = plain;
  return TRANSPORT_ACCEPTED;
}

static int plain_native_fd(void *implementation)
{
  plain_listener_t *listener = implementation;
  return listener->listen_fd;
}

static const char *plain_local_address(void *implementation, void *connection)
{
  (void)implementation;
  const plain_connection_t *plain = connection;
  return plain == NULL ? "" : plain->local_address;
}

static const char *plain_peer_address(void *implementation, void *connection)
{
  (void)implementation;
  const plain_connection_t *plain = connection;
  return plain == NULL ? "" : plain->peer_address;
}

static int plain_connection_fd(void *implementation, void *connection)
{
  (void)implementation;
  const plain_connection_t *plain = connection;
  return plain == NULL ? -1 : plain->fd;
}

static void plain_close_connection(void *implementation, void *connection)
{
  (void)implementation;
  plain_connection_t *plain = connection;
  if (plain == NULL) {
    return;
  }
  close(plain->fd);
  free(plain);
}

static void plain_destroy(void *implementation)
{
  plain_listener_t *listener = implementation;
  if (listener == NULL) {
    return;
  }
  if (listener->listen_fd >= 0) {
    close(listener->listen_fd);
  }
  free(listener);
}
