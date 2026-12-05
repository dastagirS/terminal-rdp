// Minimal HTTP/1.1 server side: enough for the Moonlight control endpoints and no
// more. Requests are read into a fixed buffer, capped so a peer cannot exhaust the
// process, and one request is answered per call.

#include "http_server.h"

#include <stdio.h>
#include <string.h>
#include <strings.h>

#include "log.h"

static const size_t kMaxRequestBytes = 8192;
static const size_t kMaxResponseBytes = 16384;

static const char *status_text(int status)
{
  switch (status) {
    case SERVER_STATUS_OK:
      return "OK";
    case SERVER_STATUS_BAD_REQUEST:
      return "Bad Request";
    case SERVER_STATUS_NOT_FOUND:
      return "Not Found";
    case SERVER_STATUS_BUSY:
      return "Service Unavailable";
    default:
      return "Error";
  }
}

// Reads until the end of the header block, which is what these endpoints need:
// they take no request bodies.
static ssize_t read_request(const byte_stream_t *stream, char *buffer, size_t capacity)
{
  size_t filled = 0;
  while (filled < capacity - 1) {
    ssize_t count = stream->read(stream->context, buffer + filled, capacity - 1 - filled);
    if (count <= 0) {
      return filled > 0 ? (ssize_t)filled : count;
    }
    filled += (size_t)count;
    buffer[filled] = '\0';
    if (strstr(buffer, "\r\n\r\n") != NULL || strstr(buffer, "\n\n") != NULL) {
      return (ssize_t)filled;
    }
  }
  return (ssize_t)filled;
}

static bool wants_keep_alive(const char *request)
{
  // Case-insensitive search for the only header that changes the connection
  // lifetime here.
  for (const char *cursor = request; *cursor != '\0'; cursor++) {
    if (strncasecmp(cursor, "connection:", 11) == 0) {
      const char *value = cursor + 11;
      while (*value == ' ') {
        value++;
      }
      return strncasecmp(value, "keep-alive", 10) == 0;
    }
  }
  return false;
}

http_server_result_t http_server_handle_one(server_t *server, const byte_stream_t *stream,
                                            const char *local_address,
                                            char *error, size_t error_size)
{
  char request_buffer[kMaxRequestBytes];
  ssize_t received = read_request(stream, request_buffer, sizeof(request_buffer));
  if (received <= 0) {
    snprintf(error, error_size, "the peer closed before sending a request");
    return HTTP_SERVER_ERROR;
  }
  request_buffer[received] = '\0';

  // Only the request line matters here; the headers carry no information these
  // endpoints use beyond keep-alive.
  char line[kMaxRequestBytes];
  snprintf(line, sizeof(line), "%s", request_buffer);
  char *end_of_line = strstr(line, "\r\n");
  if (end_of_line == NULL) {
    end_of_line = strchr(line, '\n');
  }
  if (end_of_line != NULL) {
    *end_of_line = '\0';
  }

  server_request_t request;
  if (!server_parse_request_line(line, &request)) {
    snprintf(error, error_size, "malformed request line");
    static const char response[] =
        "HTTP/1.1 400 Bad Request\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
    stream->write(stream->context, response, sizeof(response) - 1);
    return HTTP_SERVER_CLOSE;
  }

  char body[kMaxResponseBytes];
  int status = server_handle(server, &request, local_address, body, sizeof(body));
  size_t body_length = strlen(body);

  char header[256];
  int header_length = snprintf(header, sizeof(header),
                               "HTTP/1.1 %d %s\r\nContent-Type: text/xml\r\nContent-Length: %zu\r\n"
                               "Connection: %s\r\n\r\n",
                               status, status_text(status), body_length,
                               wants_keep_alive(request_buffer) ? "keep-alive" : "close");
  if (header_length < 0 || (size_t)header_length >= sizeof(header)) {
    snprintf(error, error_size, "response header does not fit");
    return HTTP_SERVER_ERROR;
  }

  if (stream->write(stream->context, header, (size_t)header_length) != header_length ||
      stream->write(stream->context, body, body_length) != (ssize_t)body_length) {
    snprintf(error, error_size, "could not write the response");
    return HTTP_SERVER_ERROR;
  }

  log_debug("http %s %s -> %d (%zu bytes)", request.method, request.path, status, body_length);
  return wants_keep_alive(request_buffer) ? HTTP_SERVER_KEEP_ALIVE : HTTP_SERVER_CLOSE;
}
