// Protocol answers for `terminal-rdp serve`.
//
// This file is the part a Moonlight client sees before any video flows: the
// serverinfo document, the app list, and the launch/resume/cancel session
// lifecycle. Everything here is pure string work on purpose, so the wire format
// can be checked against the client's own parser in tests instead of against a
// live Sunshine host.

#include "server_core.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

// getentropy lives in sys/random.h on both targets, and is not visible through
// stdlib.h under a strict C standard.
#include <sys/random.h>

// Sunshine caps its advertised frame rate, so a client asking for more is told no
// rather than silently streamed at a rate the encoder cannot hold.
static const unsigned int kMaxFps = 240;

// Reads one query parameter. The value is copied, so the caller can mutate it.
static bool query_value(const char *query, const char *key, char *out, size_t out_size)
{
  if (query == NULL || key == NULL || out == NULL || out_size == 0) {
    return false;
  }
  size_t key_length = strlen(key);
  const char *cursor = query;
  while (*cursor != '\0') {
    const char *pair_end = strchr(cursor, '&');
    size_t pair_length = pair_end != NULL ? (size_t)(pair_end - cursor) : strlen(cursor);
    if (pair_length > key_length && strncmp(cursor, key, key_length) == 0 &&
        cursor[key_length] == '=') {
      const char *value = cursor + key_length + 1;
      size_t value_length = pair_length - key_length - 1;
      if (value_length >= out_size) {
        return false;
      }
      memcpy(out, value, value_length);
      out[value_length] = '\0';
      return true;
    }
    if (pair_end == NULL) {
      break;
    }
    cursor = pair_end + 1;
  }
  return false;
}

static long query_long(const char *query, const char *key, long fallback)
{
  char text[32];
  if (!query_value(query, key, text, sizeof(text))) {
    return fallback;
  }
  char *end = NULL;
  long value = strtol(text, &end, 10);
  if (end == text || *end != '\0') {
    return fallback;
  }
  return value;
}

// "1280x720x60": width, height and frame rate in one parameter.
static bool parse_mode(const char *text, int *width, int *height, int *fps)
{
  int parsed_width = 0;
  int parsed_height = 0;
  int parsed_fps = 0;
  char trailing = '\0';
  if (sscanf(text, "%dx%dx%d%c", &parsed_width, &parsed_height, &parsed_fps, &trailing) != 3) {
    return false;
  }
  if (parsed_width <= 0 || parsed_height <= 0 || parsed_fps <= 0) {
    return false;
  }
  if (parsed_width > 7680 || parsed_height > 4320 || parsed_fps > (int)kMaxFps) {
    return false;
  }
  *width = parsed_width;
  *height = parsed_height;
  *fps = parsed_fps;
  return true;
}

static bool is_hex_string(const char *text, size_t length)
{
  for (size_t index = 0; index < length; index++) {
    char digit = text[index];
    bool hex = (digit >= '0' && digit <= '9') || (digit >= 'a' && digit <= 'f') ||
               (digit >= 'A' && digit <= 'F');
    if (!hex) {
      return false;
    }
  }
  return true;
}

static bool random_bytes(unsigned char *out, size_t count)
{
  // getentropy is available on macOS and on Linux, which keeps the same code path
  // for both serve targets.
  return getentropy(out, count) == 0;
}

static bool generate_rikey(char *rikey, unsigned int *rikey_id)
{
  unsigned char key[16];
  unsigned char identifier[4];
  if (!random_bytes(key, sizeof(key)) || !random_bytes(identifier, sizeof(identifier))) {
    return false;
  }
  for (size_t index = 0; index < sizeof(key); index++) {
    snprintf(rikey + index * 2, 3, "%02x", key[index]);
  }
  *rikey_id = ((unsigned int)identifier[0] << 24) | ((unsigned int)identifier[1] << 16) |
              ((unsigned int)identifier[2] << 8) | (unsigned int)identifier[3];
  return true;
}

static void generate_session_id(char *out, size_t out_size)
{
  unsigned char bytes[16];
  if (!random_bytes(bytes, sizeof(bytes))) {
    snprintf(out, out_size, "%u", (unsigned int)getpid());
    return;
  }
  size_t written = 0;
  for (size_t index = 0; index < sizeof(bytes) && written + 3 <= out_size; index++) {
    written += (size_t)snprintf(out + written, out_size - written, "%02x", bytes[index]);
  }
}

void server_init(server_t *server, const server_config_t *config)
{
  memset(server, 0, sizeof(*server));
  server->config = *config;
  server->state = SERVER_STATE_IDLE;
  if (server->config.width <= 0) {
    server->config.width = 1920;
  }
  if (server->config.height <= 0) {
    server->config.height = 1080;
  }
  if (server->config.fps <= 0) {
    server->config.fps = 60;
  }
}

bool server_add_app(server_t *server, int id, const char *title)
{
  if (server->app_count >= SERVER_MAX_APPS || id <= 0 || title == NULL || title[0] == '\0') {
    return false;
  }
  server_app_t *app = &server->apps[server->app_count];
  app->id = id;
  snprintf(app->title, sizeof(app->title), "%s", title);
  server->app_count++;
  return true;
}

bool server_parse_request_line(const char *line, server_request_t *request)
{
  memset(request, 0, sizeof(*request));
  if (line == NULL) {
    return false;
  }

  char method[8];
  char target[1024];
  char version[16];
  if (sscanf(line, "%7s %1023s %15s", method, target, version) != 3) {
    return false;
  }
  if (strncmp(version, "HTTP/1.", 7) != 0) {
    return false;
  }
  if (strcmp(method, "GET") != 0 && strcmp(method, "POST") != 0) {
    return false;
  }

  snprintf(request->method, sizeof(request->method), "%s", method);
  const char *question = strchr(target, '?');
  size_t path_length = question != NULL ? (size_t)(question - target) : strlen(target);
  if (path_length >= sizeof(request->path)) {
    return false;
  }
  memcpy(request->path, target, path_length);
  request->path[path_length] = '\0';
  if (question != NULL) {
    snprintf(request->query, sizeof(request->query), "%s", question + 1);
  }
  return true;
}

// A host can be reachable on several addresses at once, for example a LAN address
// and a Tailscale one. The address the client actually used is the only one that is
// guaranteed to work for the rest of the session, so it wins over any configured
// value.
static const char *advertised_address(const server_t *server, const char *local_address)
{
  if (local_address != NULL && local_address[0] != '\0') {
    return local_address;
  }
  return server->config.address;
}

// /serverinfo is the only document a client reads before pairing, so every field
// the client parses has to be present, not just the ones this server cares about.
static int handle_server_info(server_t *server, const char *local_address, char *body,
                              size_t body_size)
{
  const char *current_game = server->state == SERVER_STATE_STREAMING ? server->running_title : "";
  snprintf(body, body_size,
           "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n"
           "<root status_code=\"200\">\n"
           "<hostname>%s</hostname>\n"
           "<appversion>%s</appversion>\n"
           "<GfeVersion>%s</GfeVersion>\n"
           "<uniqueid>terminal-rdp</uniqueid>\n"
           "<HttpsPort>%u</HttpsPort>\n"
           "<ExternalPort>%u</ExternalPort>\n"
           "<mac>00:00:00:00:00:00</mac>\n"
           "<LocalIP>%s</LocalIP>\n"
           "<ServerCodecModeSupport>%d</ServerCodecModeSupport>\n"
           "<PairStatus>1</PairStatus>\n"
           "<currentgame>%s</currentgame>\n"
           "<state>%s</state>\n"
           "</root>\n",
           server->config.hostname, server->config.version, server->config.version,
           server->config.https_port, server->config.http_port,
           advertised_address(server, local_address),
           server->config.codec_mode_support, current_game,
           server->state == SERVER_STATE_STREAMING ? "SUNSHINE_SERVER_BUSY" : "SUNSHINE_SERVER_FREE");
  return SERVER_STATUS_OK;
}

static int handle_app_list(server_t *server, char *body, size_t body_size)
{
  size_t used = 0;
  int written = snprintf(body, body_size, "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n<root status_code=\"200\">\n");
  if (written < 0) {
    return SERVER_STATUS_BAD_REQUEST;
  }
  used = (size_t)written;

  for (int index = 0; index < server->app_count; index++) {
    const server_app_t *app = &server->apps[index];
    bool running = server->state == SERVER_STATE_STREAMING && server->running_app_id == app->id;
    written = snprintf(body + used, body_size - used,
                       "<App>\n<AppTitle>%s</AppTitle>\n<ID>%d</ID>\n<IsHdrSupported>0</IsHdrSupported>\n"
                       "<IsRunning>%d</IsRunning>\n</App>\n",
                       app->title, app->id, running ? 1 : 0);
    if (written < 0 || (size_t)written >= body_size - used) {
      return SERVER_STATUS_BAD_REQUEST;
    }
    used += (size_t)written;
  }

  snprintf(body + used, body_size - used, "</root>\n");
  return SERVER_STATUS_OK;
}

// /launch and /resume share the same request parameters and the same reply shape.
static int start_session(server_t *server, const server_request_t *request,
                         const char *local_address, char *body, size_t body_size)
{
  long app_id = query_long(request->query, "appid", 0);
  const server_app_t *app = NULL;
  for (int index = 0; index < server->app_count; index++) {
    if (server->apps[index].id == (int)app_id) {
      app = &server->apps[index];
      break;
    }
  }
  if (app == NULL) {
    server->rejected++;
    snprintf(body, body_size,
             "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n"
             "<root status_code=\"400\" status_message=\"Invalid appid\"></root>\n");
    return SERVER_STATUS_BAD_REQUEST;
  }

  int width = server->config.width;
  int height = server->config.height;
  int fps = server->config.fps;
  char mode[64];
  if (query_value(request->query, "mode", mode, sizeof(mode)) && !parse_mode(mode, &width, &height, &fps)) {
    server->rejected++;
    snprintf(body, body_size,
             "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n"
             "<root status_code=\"400\" status_message=\"Invalid mode\"></root>\n");
    return SERVER_STATUS_BAD_REQUEST;
  }

  // The rikey arrives from the client and encrypts the session, so it is echoed
  // back into the URL the client dials rather than generated here.
  char rikey[33] = {0};
  unsigned int rikey_id = 0;
  if (query_value(request->query, "rikey", rikey, sizeof(rikey))) {
    if (strlen(rikey) != 32 || !is_hex_string(rikey, 32)) {
      server->rejected++;
      snprintf(body, body_size,
               "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n"
               "<root status_code=\"400\" status_message=\"Invalid rikey\"></root>\n");
      return SERVER_STATUS_BAD_REQUEST;
    }
    rikey_id = (unsigned int)query_long(request->query, "rikeyid", 0);
  } else if (!generate_rikey(rikey, &rikey_id)) {
    snprintf(body, body_size,
             "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n"
             "<root status_code=\"500\" status_message=\"Cannot generate rikey\"></root>\n");
    return SERVER_STATUS_BUSY;
  }

  if (server->state == SERVER_STATE_STREAMING) {
    // One session at a time, which is what Sunshine does with a single display.
    if (server->running_app_id != app->id) {
      server->rejected++;
      snprintf(body, body_size,
               "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n"
               "<root status_code=\"503\" status_message=\"Another app is running\"></root>\n");
      return SERVER_STATUS_BUSY;
    }
    server->resumes++;
  } else {
    server->launches++;
    server->running_app_id = app->id;
    snprintf(server->running_title, sizeof(server->running_title), "%s", app->title);
    generate_session_id(server->session_id, sizeof(server->session_id));
    server->state = SERVER_STATE_STREAMING;
  }

  snprintf(server->rikey, sizeof(server->rikey), "%s", rikey);
  server->rikey_id = rikey_id;
  server->width = width;
  server->height = height;
  server->fps = fps;

  snprintf(body, body_size,
           "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n"
           "<root status_code=\"200\">\n"
           "<sessionUrl0>%s://%s:%u</sessionUrl0>\n"
           "<gamesession>%s</gamesession>\n"
           "</root>\n",
           server->config.rtsp_plain ? "rtsp" : "rtspenc",
           advertised_address(server, local_address), server->config.rtsp_port,
           server->session_id);
  return SERVER_STATUS_OK;
}

static int cancel_session(server_t *server, char *body, size_t body_size)
{
  // Cancelling an idle server still reports success: the client retries this after
  // a stream it thinks failed, and an error there would be noise.
  if (server->state == SERVER_STATE_STREAMING) {
    server->cancels++;
    server->state = SERVER_STATE_IDLE;
    server->running_app_id = 0;
    server->running_title[0] = '\0';
  }
  snprintf(body, body_size,
           "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n<root status_code=\"200\"></root>\n");
  return SERVER_STATUS_OK;
}

int server_handle(server_t *server, const server_request_t *request, const char *local_address,
                  char *body, size_t body_size)
{
  if (server == NULL || request == NULL || body == NULL || body_size == 0) {
    return SERVER_STATUS_BAD_REQUEST;
  }

  if (strcmp(request->path, "/serverinfo") == 0) {
    return handle_server_info(server, local_address, body, body_size);
  }
  if (strcmp(request->path, "/applist") == 0) {
    return handle_app_list(server, body, body_size);
  }
  if (strcmp(request->path, "/launch") == 0 || strcmp(request->path, "/resume") == 0) {
    return start_session(server, request, local_address, body, body_size);
  }
  if (strcmp(request->path, "/cancel") == 0) {
    return cancel_session(server, body, body_size);
  }

  snprintf(body, body_size,
           "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n"
           "<root status_code=\"404\" status_message=\"Unknown endpoint\"></root>\n");
  return SERVER_STATUS_NOT_FOUND;
}
