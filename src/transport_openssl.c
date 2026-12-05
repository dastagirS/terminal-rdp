// TLS listener on OpenSSL, for the Linux host that actually serves streams.
//
// Only the Linux build compiles the real implementation. The stub below keeps the
// dispatcher honest on macOS, where serve is not a target and TLS is not available
// without either OpenSSL or keychain-backed identities.

#include <stdio.h>

#include "transport.h"

#if defined(__linux__)

#include <errno.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <openssl/err.h>
#include <openssl/ssl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>

#include "log.h"

static const int kListenBacklog = 4;

typedef struct {
  int listen_fd;
  SSL_CTX *context;
} tls_listener_t;

typedef struct {
  int fd;
  // The local address the client reached us on, and the client's own address, both
  // captured at accept time.
  char local_address[INET_ADDRSTRLEN];
  char peer_address[INET_ADDRSTRLEN];
  SSL *session;
} tls_connection_t;

static transport_accept_result_t tls_accept(void *implementation, byte_stream_t *stream,
                                            void **connection, char *error, size_t error_size);

static int tls_native_fd(void *implementation);

static const char *tls_local_address(void *implementation, void *connection);

static const char *tls_peer_address(void *implementation, void *connection);

static int tls_connection_fd(void *implementation, void *connection);

static void tls_close_connection(void *implementation, void *connection);

static void tls_destroy(void *implementation);

static void log_ssl_error(const char *what)
{
  unsigned long code = ERR_get_error();
  char text[256] = "no detail";
  if (code != 0) {
    ERR_error_string_n(code, text, sizeof(text));
  }
  log_error("%s: %s", what, text);
}

static ssize_t stream_read(void *context, void *buffer, size_t capacity)
{
  tls_connection_t *connection = context;
  int count = SSL_read(connection->session, buffer, (int)capacity);
  if (count > 0) {
    return count;
  }
  int failure = SSL_get_error(connection->session, count);
  if (failure == SSL_ERROR_WANT_READ || failure == SSL_ERROR_WANT_WRITE) {
    return 0;
  }
  return -1;
}

static ssize_t stream_write(void *context, const void *buffer, size_t length)
{
  tls_connection_t *connection = context;
  size_t sent = 0;
  while (sent < length) {
    int count =
        SSL_write(connection->session, (const unsigned char *)buffer + sent, (int)(length - sent));
    if (count <= 0) {
      log_ssl_error("tls write failed");
      return -1;
    }
    sent += (size_t)count;
  }
  return (ssize_t)sent;
}

bool tls_transport_open(const transport_config_t *config, transport_backend_t *backend, char *error,
                        size_t error_size)
{
  tls_listener_t *listener = calloc(1, sizeof(*listener));
  if (listener == NULL) {
    snprintf(error, error_size, "out of memory creating the TLS listener");
    return false;
  }
  listener->listen_fd = -1;

  // OpenSSL 1.1 and later initialise themselves; the explicit init calls are
  // deprecated in 3.0 and the build treats deprecations as errors.
  ERR_clear_error();
  listener->context = SSL_CTX_new(TLS_server_method());
  if (listener->context == NULL) {
    log_ssl_error("cannot create a TLS context");
    snprintf(error, error_size, "cannot create a TLS context");
    tls_destroy(listener);
    return false;
  }
  // 1.2 is the floor Moonlight clients use and what Sunshine negotiates.
  SSL_CTX_set_min_proto_version(listener->context, TLS1_2_VERSION);
  if (SSL_CTX_use_certificate_chain_file(listener->context, config->certificate_path) != 1) {
    log_ssl_error("cannot load the certificate");
    snprintf(error, error_size, "cannot load %s", config->certificate_path);
    tls_destroy(listener);
    return false;
  }
  if (SSL_CTX_use_PrivateKey_file(listener->context, config->key_path, SSL_FILETYPE_PEM) != 1) {
    log_ssl_error("cannot load the private key");
    snprintf(error, error_size, "cannot load %s", config->key_path);
    tls_destroy(listener);
    return false;
  }
  if (SSL_CTX_check_private_key(listener->context) != 1) {
    snprintf(error, error_size, "the certificate and key do not match");
    tls_destroy(listener);
    return false;
  }

  listener->listen_fd = socket(AF_INET, SOCK_STREAM, 0);
  if (listener->listen_fd < 0) {
    snprintf(error, error_size, "cannot create a socket: %s", strerror(errno));
    tls_destroy(listener);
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
    tls_destroy(listener);
    return false;
  }
  if (listen(listener->listen_fd, kListenBacklog) != 0) {
    snprintf(error, error_size, "cannot listen on port %u: %s", config->port, strerror(errno));
    tls_destroy(listener);
    return false;
  }

  log_info("transport: TLS on port %u with %s", config->port, config->certificate_path);
  backend->accept = tls_accept;
  backend->native_fd = tls_native_fd;
  backend->local_address = tls_local_address;
  backend->peer_address = tls_peer_address;
  backend->connection_fd = tls_connection_fd;
  backend->close_connection = tls_close_connection;
  backend->destroy = tls_destroy;
  backend->implementation = listener;
  return true;
}

static transport_accept_result_t tls_accept(void *implementation, byte_stream_t *stream,
                                            void **connection, char *error, size_t error_size)
{
  tls_listener_t *listener = implementation;

  int fd = accept(listener->listen_fd, NULL, NULL);
  if (fd < 0) {
    snprintf(error, error_size, "cannot accept a connection: %s", strerror(errno));
    return TRANSPORT_FAILED;
  }
  int no_delay = 1;
  setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &no_delay, sizeof(no_delay));

  tls_connection_t *session = calloc(1, sizeof(*session));
  if (session == NULL) {
    snprintf(error, error_size, "out of memory tracking a connection");
    close(fd);
    return TRANSPORT_FAILED;
  }
  session->fd = fd;

  // getsockname on the accepted socket reports the address the client dialed, so
  // the session URL points at that same address rather than at a guess.
  struct sockaddr_in local;
  socklen_t local_length = sizeof(local);
  if (getsockname(fd, (struct sockaddr *)&local, &local_length) == 0) {
    if (inet_ntop(AF_INET, &local.sin_addr, session->local_address,
                  sizeof(session->local_address)) == NULL) {
      session->local_address[0] = '\0';
    }
  }

  struct sockaddr_in peer;
  socklen_t peer_length = sizeof(peer);
  if (getpeername(fd, (struct sockaddr *)&peer, &peer_length) == 0) {
    if (inet_ntop(AF_INET, &peer.sin_addr, session->peer_address, sizeof(session->peer_address)) ==
        NULL) {
      session->peer_address[0] = '\0';
    }
  }

  session->session = SSL_new(listener->context);
  if (session->session == NULL) {
    log_ssl_error("cannot create a TLS session");
    snprintf(error, error_size, "cannot create a TLS session");
    close(fd);
    free(session);
    return TRANSPORT_FAILED;
  }
  SSL_set_fd(session->session, fd);

  // The handshake happens here, so the HTTP layer only ever sees plain bytes.
  if (SSL_accept(session->session) != 1) {
    log_ssl_error("tls handshake failed");
    snprintf(error, error_size, "tls handshake failed");
    SSL_free(session->session);
    close(fd);
    free(session);
    return TRANSPORT_FAILED;
  }

  stream->read = stream_read;
  stream->write = stream_write;
  stream->context = session;
  *connection = session;
  return TRANSPORT_ACCEPTED;
}

static int tls_native_fd(void *implementation)
{
  tls_listener_t *listener = implementation;
  return listener->listen_fd;
}

static const char *tls_local_address(void *implementation, void *connection)
{
  (void)implementation;
  const tls_connection_t *session = connection;
  return session == NULL ? "" : session->local_address;
}

static const char *tls_peer_address(void *implementation, void *connection)
{
  (void)implementation;
  const tls_connection_t *session = connection;
  return session == NULL ? "" : session->peer_address;
}

static int tls_connection_fd(void *implementation, void *connection)
{
  (void)implementation;
  const tls_connection_t *session = connection;
  return session == NULL ? -1 : session->fd;
}

static void tls_close_connection(void *implementation, void *connection)
{
  (void)implementation;
  tls_connection_t *session = connection;
  if (session == NULL) {
    return;
  }
  if (session->session != NULL) {
    SSL_shutdown(session->session);
    SSL_free(session->session);
  }
  close(session->fd);
  free(session);
}

static void tls_destroy(void *implementation)
{
  tls_listener_t *listener = implementation;
  if (listener == NULL) {
    return;
  }
  if (listener->context != NULL) {
    SSL_CTX_free(listener->context);
  }
  if (listener->listen_fd >= 0) {
    close(listener->listen_fd);
  }
  free(listener);
}

#else

bool tls_transport_open(const transport_config_t *config, transport_backend_t *backend, char *error,
                        size_t error_size)
{
  (void)config;
  (void)backend;
  snprintf(error, error_size, "TLS serving is only built on Linux; use --plain-http to test here");
  return false;
}

#endif
