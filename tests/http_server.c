// HTTP framing tests for the serve side.
//
// The stream is an in-memory buffer pair, so the exact bytes a client would see can
// be asserted without a socket, a certificate or a port.

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fixtures.h"
#include "http_server.h"
#include "server_core.h"

enum { kBufferBytes = 8192 };

typedef struct {
  const char *incoming;
  size_t incoming_length;
  size_t incoming_offset;
  char outgoing[kBufferBytes];
  size_t outgoing_length;
} memory_stream_t;

static ssize_t memory_read(void *context, void *buffer, size_t capacity)
{
  memory_stream_t *stream = context;
  size_t remaining = stream->incoming_length - stream->incoming_offset;
  if (remaining == 0) {
    return 0;
  }
  size_t take = capacity < remaining ? capacity : remaining;
  memcpy(buffer, stream->incoming + stream->incoming_offset, take);
  stream->incoming_offset += take;
  return (ssize_t)take;
}

static ssize_t memory_write(void *context, const void *buffer, size_t length)
{
  memory_stream_t *stream = context;
  if (stream->outgoing_length + length > kBufferBytes) {
    return -1;
  }
  memcpy(stream->outgoing + stream->outgoing_length, buffer, length);
  stream->outgoing_length += length;
  stream->outgoing[kBufferBytes - 1] = '\0';
  return (ssize_t)length;
}

// A write that always fails, to check the error path rather than the happy one.
static ssize_t failing_write(void *context, const void *buffer, size_t length)
{
  (void)context;
  (void)buffer;
  (void)length;
  return -1;
}

static int g_failures;

static void check(bool condition, const char *description)
{
  if (!condition) {
    printf("FAIL: %s\n", description);
    g_failures++;
  }
}

static void make_server(server_t *server)
{
  server_config_t config;
  memset(&config, 0, sizeof(config));
  snprintf(config.hostname, sizeof(config.hostname), "%s", kFixtureHostname);
  snprintf(config.version, sizeof(config.version), "%s", kFixtureVersion);
  snprintf(config.address, sizeof(config.address), "%s", kFixtureAddress);
  config.http_port = kFixtureHttpPort;
  config.https_port = kFixtureHttpsPort;
  config.rtsp_port = kFixtureRtspPort;
  config.width = kFixtureWidth;
  config.height = kFixtureHeight;
  config.fps = kFixtureFps;
  config.codec_mode_support = kFixtureCodecModeSupport;
  server_init(server, &config);
  server_add_app(server, kFixtureAppId, kFixtureAppTitle);
}

static void test_basic_get(server_t *server)
{
  memory_stream_t memory;
  memset(&memory, 0, sizeof(memory));
  char request[128];
  snprintf(request, sizeof(request), "GET /serverinfo HTTP/1.1\r\nHost: %s\r\n\r\n",
           kFixtureAddress);
  memory.incoming = request;
  memory.incoming_length = strlen(request);

  byte_stream_t stream = {memory_read, memory_write, &memory};
  char error[256];
  http_server_result_t result = http_server_handle_one(server, &stream, kFixtureAddress, error, sizeof(error));

  check(result == HTTP_SERVER_CLOSE, "a request without keep-alive closes the connection");
  check(strncmp(memory.outgoing, "HTTP/1.1 200 OK\r\n", 17) == 0, "status line is 200 OK");
  check(strstr(memory.outgoing, "Content-Type: text/xml") != NULL, "content type is xml");
  check(strstr(memory.outgoing, "Connection: close") != NULL, "connection header says close");
  char expected[64];
  snprintf(expected, sizeof(expected), "<HttpsPort>%d</HttpsPort>", kFixtureHttpsPort);
  check(strstr(memory.outgoing, expected) != NULL, "body holds the HTTPS port");
}

static void test_keep_alive(server_t *server)
{
  memory_stream_t memory;
  memset(&memory, 0, sizeof(memory));
  const char *request = "GET /applist?uuid=1 HTTP/1.1\r\nConnection: keep-alive\r\n\r\n";
  memory.incoming = request;
  memory.incoming_length = strlen(request);

  byte_stream_t stream = {memory_read, memory_write, &memory};
  char error[256];
  http_server_result_t result = http_server_handle_one(server, &stream, kFixtureAddress, error, sizeof(error));

  check(result == HTTP_SERVER_KEEP_ALIVE, "keep-alive is honoured");
  check(strstr(memory.outgoing, "Connection: keep-alive") != NULL, "reply says keep-alive");
  char expected[64];
  snprintf(expected, sizeof(expected), "<AppTitle>%s</AppTitle>", kFixtureAppTitle);
  check(strstr(memory.outgoing, expected) != NULL, "body holds the app");
}

static void test_launch(server_t *server)
{
  memory_stream_t memory;
  memset(&memory, 0, sizeof(memory));
  char request[256];
  snprintf(request, sizeof(request),
           "GET /launch?appid=%d&mode=%dx%dx%d&rikey=%s&rikeyid=%d HTTP/1.1\r\n\r\n", kFixtureAppId,
           kFixtureWidth, kFixtureHeight, kFixtureFps, kFixtureRiKey, kFixtureRiKeyId);
  memory.incoming = request;
  memory.incoming_length = strlen(request);

  byte_stream_t stream = {memory_read, memory_write, &memory};
  char error[256];
  check(http_server_handle_one(server, &stream, kFixtureAddress, error, sizeof(error)) == HTTP_SERVER_CLOSE,
        "launch answers and closes");
  check(strstr(memory.outgoing, "HTTP/1.1 200 OK") != NULL, "launch is 200");
  char expected[128];
  snprintf(expected, sizeof(expected), "<sessionUrl0>rtspenc://%s:%d</sessionUrl0>", kFixtureAddress,
           kFixtureRtspPort);
  check(strstr(memory.outgoing, expected) != NULL, "launch returns the RTSP URL");
  check(server->state == SERVER_STATE_STREAMING, "launch moved the server to streaming");

  // Content-Length has to match the body byte for byte, or a client waits forever.
  const char *content_length = strstr(memory.outgoing, "Content-Length: ");
  check(content_length != NULL, "reply carries Content-Length");
  if (content_length != NULL) {
    size_t declared = (size_t)strtoul(content_length + 16, NULL, 10);
    const char *body = strstr(memory.outgoing, "\r\n\r\n");
    check(body != NULL && strlen(body + 4) == declared, "Content-Length matches the body");
  }
}

static void test_malformed(server_t *server)
{
  memory_stream_t memory;
  memset(&memory, 0, sizeof(memory));
  const char *request = "this is not a request\r\n\r\n";
  memory.incoming = request;
  memory.incoming_length = strlen(request);

  byte_stream_t stream = {memory_read, memory_write, &memory};
  char error[256];
  http_server_result_t result = http_server_handle_one(server, &stream, kFixtureAddress, error, sizeof(error));
  check(result == HTTP_SERVER_CLOSE, "a malformed request closes the connection");
  check(strncmp(memory.outgoing, "HTTP/1.1 400 Bad Request", 24) == 0, "malformed request answers 400");
}

static void test_unknown_path(server_t *server)
{
  memory_stream_t memory;
  memset(&memory, 0, sizeof(memory));
  const char *request = "GET /nonsense HTTP/1.1\r\n\r\n";
  memory.incoming = request;
  memory.incoming_length = strlen(request);

  byte_stream_t stream = {memory_read, memory_write, &memory};
  char error[256];
  http_server_handle_one(server, &stream, kFixtureAddress, error, sizeof(error));
  check(strncmp(memory.outgoing, "HTTP/1.1 404 Not Found", 22) == 0, "unknown path answers 404");
}

static void test_write_failure(server_t *server)
{
  memory_stream_t memory;
  memset(&memory, 0, sizeof(memory));
  const char *request = "GET /serverinfo HTTP/1.1\r\n\r\n";
  memory.incoming = request;
  memory.incoming_length = strlen(request);

  byte_stream_t stream = {memory_read, failing_write, &memory};
  char error[256];
  http_server_result_t result = http_server_handle_one(server, &stream, kFixtureAddress, error, sizeof(error));
  check(result == HTTP_SERVER_ERROR, "a failed write is reported, not ignored");
  check(error[0] != '\0', "the failure carries a reason");
}

static void test_empty_connection(server_t *server)
{
  memory_stream_t memory;
  memset(&memory, 0, sizeof(memory));
  memory.incoming = "";
  memory.incoming_length = 0;

  byte_stream_t stream = {memory_read, memory_write, &memory};
  char error[256];
  check(http_server_handle_one(server, &stream, kFixtureAddress, error, sizeof(error)) == HTTP_SERVER_ERROR,
        "a peer that sends nothing is an error");
}

int main(void)
{
  server_t server;
  make_server(&server);

  test_basic_get(&server);
  test_keep_alive(&server);
  test_launch(&server);
  test_malformed(&server);
  test_unknown_path(&server);
  test_write_failure(&server);
  test_empty_connection(&server);

  if (g_failures == 0) {
    printf("http_server: ALL OK\n");
    return 0;
  }
  printf("http_server: %d failure(s)\n", g_failures);
  return 1;
}
