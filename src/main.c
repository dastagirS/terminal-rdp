#include <signal.h>
#include <stdbool.h>
#include <sys/select.h>
#include <sys/time.h>
#include <unistd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "http_server.h"
#include "capture.h"
#include "encoder.h"
#include "update.h"
#include "log.h"
#include "control_stream.h"
#include "control_crypto.h"
#include "input_event.h"
#include "input_inject.h"
#include "rtsp_server.h"
#include "server_core.h"
#include "server_identity.h"
#include "transport.h"
#include "version.h"

#ifndef TERMINAL_RDP_SERVE_ONLY
#include "moonlight_import.h"
#include "presenter.h"
#include "stream.h"
#include "sunshine.h"
#endif

static const char kServeAppVersion[] = "7.1.431.-1";

static const unsigned short kServeHttpPort = 47989;
static const unsigned short kServeHttpsPort = 47984;
static const unsigned short kServeRtspPort = 48010;
static const int kServeDesktopAppId = 881448767;

static const unsigned int kServeBitrateKbps = 12000;
static const unsigned short kServeVideoPort = 47998;
static const unsigned short kServeAudioPort = 48000;
static const unsigned short kServeControlPort = 47999;

static volatile sig_atomic_t g_serve_interrupted;
static bool g_serve_plain_http;
static bool g_serve_capture;
static input_inject_t *g_serve_inject;

enum { kControlInputMessage = 0x0206 };

typedef struct {
  input_inject_t *inject;
  const server_t *server;
} serve_input_t;
static const char *g_serve_encoder;
static bool g_control_peer_seen;

static void handle_serve_signal(int signal_number)
{
  (void)signal_number;
  g_serve_interrupted = 1;
}

static int fail(const char *message)
{
  log_error("%s", message);
  return 1;
}

static const int kDefaultWidth = 1280;
static const int kDefaultHeight = 720;
static const int kDefaultFps = 30;

enum { MAIN_ERROR_SIZE = 512 };

static void usage(FILE *out)
{
#ifdef TERMINAL_RDP_SERVE_ONLY
  fprintf(out,
          "terminal-rdp - Moonlight/Sunshine host built without the terminal client\n"
          "\n"
          "Usage:\n"
          "  terminal-rdp serve [--plain-http] [--capture] [--encoder N]\n"
          "                                                    serve this desktop\n"
          "  terminal-rdp encoders                              report which video encoders work here\n"
          "  terminal-rdp update                                install the newest release\n"
          "  terminal-rdp version                               print the version\n"
          "\n"
          "  --capture     stream this screen instead of the test pattern (Wayland)\n"
          "  --encoder N   nvenc, or auto for the fastest available\n"
          "  --log-level L error, warn, info (default) or debug\n"
          "  --log-file P  log destination\n"
          "  --log-echo    mirror info/debug to stderr as well as the file\n");
  return;
#endif
  fprintf(out,
          "terminal-rdp - a Moonlight/Sunshine client that draws into the terminal\n"
          "\n"
          "Usage:\n"
          "  terminal-rdp hosts                                 list hosts imported from Moonlight\n"
          "  terminal-rdp info <host>                           /serverinfo summary\n"
          "  terminal-rdp apps <host>                           applications on the host\n"
          "  terminal-rdp launch <host> <app> [options]         start an application\n"
          "  terminal-rdp resume <host> <app> [options]         rejoin a running session\n"
          "  terminal-rdp cancel <host>                         stop the host's session\n"
          "  terminal-rdp stream <host> <app> [options]         connect and drain video\n"
          "  terminal-rdp paint-test [--seconds N] [--fps N]    check kitty graphics, no host needed\n"
          "  terminal-rdp serve [--plain-http]                  host side: serve this desktop\n"
          "  terminal-rdp encoders                              report which video encoders work here\n"
          "  terminal-rdp update                                install the newest release\n"
          "  terminal-rdp pair <host> <pin>                     not implemented yet\n"
          "  terminal-rdp version                               print the version\n"
          "\n"
          "Launch options:\n"
          "  --width N     stream width in pixels (default %d)\n"
          "  --height N    stream height in pixels (default %d)\n"
          "  --fps N       frame rate (default %d)\n"
          "  --rikey HEX   32 hex characters; generated when omitted\n"
          "  --rikeyid N   remote input key id; generated when omitted\n"
          "  --bitrate K   video bitrate in kbps for stream (default 5000)\n"
          "  --seconds N   stop after N seconds\n"
          "  --scale MODE  fit (default, whole frame visible), cover (crop to fill) or fill (stretch)\n"
          "  --fit-pane    ask the host for a mode matching the pane (off by default; only\n"
          "                helps when the host can actually switch display modes)\n"
          "  --transport M zlib (default) or raw RGB to the terminal\n"
          "  --pixels N    draw at 1/N of the pane's pixels (default 1); higher is faster, softer\n"
          "  --no-input    do not forward keyboard and mouse to the host\n"
          "  --stats       write a statistics line every 2 s to the log\n"
          "  --verbose     debug level: connection stages and common-c messages\n"
          "  --capture     stream this screen instead of the test pattern (Wayland)\n"
          "  --encoder N   nvenc, or auto for the fastest available\n"
          "  --log-level L error, warn, info (default) or debug\n"
          "  --log-file P  log destination (default ~/Library/Logs/terminal-rdp/session.log)\n"
          "  --log-echo    mirror info/debug to stderr as well as the file\n"
          "\n"
          "<host> is a hostname, an address, or a UUID prefix. <app> is an id or a title.\n"
          "launch/resume print key=value lines for the streaming layer.\n",
          kDefaultWidth, kDefaultHeight, kDefaultFps);
}

static int parse_log_flags(int *argc, char **argv, bool *trace)
{
  char error[MAIN_ERROR_SIZE];
  const char *path = NULL;
  log_level_t level = LOG_LEVEL_INFO;
  *trace = false;

  int kept = 1;
  for (int index = 1; index < *argc; index++) {
    if (strcmp(argv[index], "--verbose") == 0) {
      level = LOG_LEVEL_DEBUG;
      *trace = true;
    } else if (strcmp(argv[index], "--log-level") == 0 && index + 1 < *argc) {
      level = log_level_from_name(argv[++index]);
      continue;
    } else if (strcmp(argv[index], "--log-file") == 0 && index + 1 < *argc) {
      path = argv[++index];
      continue;
    } else if (strcmp(argv[index], "--log-echo") == 0) {
      log_set_echo(true);
      continue;
    }
    argv[kept++] = argv[index];
  }
  argv[kept] = NULL;
  *argc = kept;

  if (!log_open(path, level, error, sizeof(error))) {

    fail(error);
    return 1;
  }
  return 0;
}

#ifndef TERMINAL_RDP_SERVE_ONLY
typedef struct {
  identity_t identity;
  host_entry_t hosts[MAX_HOSTS];
  int host_count;
} client_t;

static int load_client(client_t *client)
{
  char error[MAX_TEXT * 2];
  if (!identity_import(&client->identity, error, sizeof(error))) {
    return fail(error);
  }
  int count = hosts_import(&client->identity, client->hosts, MAX_HOSTS, error, sizeof(error));
  if (count < 0) {
    return fail(error);
  }
  client->host_count = count;
  return 0;
}

static bool looks_like_address(const char *needle)
{
  if (needle == NULL || needle[0] == '\0') {
    return false;
  }
  bool has_dot = false;
  for (const char *cursor = needle; *cursor != '\0'; cursor++) {
    if (*cursor == '.') {
      has_dot = true;
      continue;
    }
    if (*cursor == ':' || (*cursor >= '0' && *cursor <= '9')) {
      continue;
    }
    if ((*cursor >= 'a' && *cursor <= 'z') || (*cursor >= 'A' && *cursor <= 'Z') ||
        *cursor == '-' || *cursor == '_') {
      continue;
    }
    return false;
  }
  return has_dot;
}

static const host_entry_t *resolve_host(const client_t *client, const char *needle)
{
  const host_entry_t *host = hosts_find(client->hosts, client->host_count, needle);
  if (host == NULL && looks_like_address(needle)) {
    static host_entry_t literal;
    memset(&literal, 0, sizeof(literal));
    snprintf(literal.name, sizeof(literal.name), "%s", needle);
    snprintf(literal.address, sizeof(literal.address), "%s", needle);
    literal.http_port = 47989;
    log_info("no Moonlight entry for %s; using it as an address", needle);
    return &literal;
  }
  if (host == NULL) {
    log_error("no host matches \"%s\". Known hosts:", needle);
    for (int index = 0; index < client->host_count; index++) {
      log_error("  %s (%s)", client->hosts[index].name, client->hosts[index].address);
    }
  }
  return host;
}

static int command_hosts(client_t *client)
{
  for (int index = 0; index < client->host_count; index++) {
    printf("%-24s %-16s http:%u  %s\n", client->hosts[index].name, client->hosts[index].address,
           client->hosts[index].http_port, client->hosts[index].uuid);
  }
  return 0;
}

static int command_info(client_t *client, const char *needle)
{
  const host_entry_t *host = resolve_host(client, needle);
  if (host == NULL) {
    return 1;
  }
  server_info_t info;
  char error[MAX_TEXT * 2];
  if (!sunshine_server_info(&client->identity, host, &info, error, sizeof(error))) {
    return fail(error);
  }
  printf("host      %s\n", host->name);
  printf("address   %s (http %u, https %u)\n", host->address, host->http_port, info.https_port);
  printf("reported  %s\n", info.hostname[0] != '\0' ? info.hostname : "(none)");
  printf("version   %s\n", info.version[0] != '\0' ? info.version : "(none)");
  printf("pairing   %s\n", info.pair_status[0] != '\0' ? info.pair_status : "(unknown)");
  printf("running   %s\n", info.current_game[0] != '\0' ? info.current_game : "(idle)");
  return 0;
}

static void print_apps(const app_entry_t *apps, int count)
{
  for (int index = 0; index < count; index++) {
    printf("%-12s %s\n", apps[index].id, apps[index].title);
  }
}

static int command_apps(client_t *client, const char *needle)
{
  const host_entry_t *host = resolve_host(client, needle);
  if (host == NULL) {
    return 1;
  }
  app_entry_t apps[MAX_APPS];
  char error[MAX_TEXT * 2];
  int count = sunshine_apps(&client->identity, host, apps, MAX_APPS, error, sizeof(error));
  if (count < 0) {
    return fail(error);
  }
  print_apps(apps, count);
  return 0;
}

static bool resolve_app(const client_t *client, const host_entry_t *host, const char *needle,
                        app_entry_t *out, char *error, size_t error_size)
{
  app_entry_t apps[MAX_APPS];
  int count = sunshine_apps(&client->identity, host, apps, MAX_APPS, error, error_size);
  if (count < 0) {
    return false;
  }
  for (int index = 0; index < count; index++) {
    if (strcmp(apps[index].id, needle) == 0 || strcasecmp(apps[index].title, needle) == 0) {
      *out = apps[index];
      return true;
    }
  }
  snprintf(error, error_size, "%s has no application matching \"%s\"", host->name, needle);
  return false;
}

typedef struct {
  stream_request_t stream;
  const char *rikey;
  unsigned int rikey_id;
} start_options_t;

static bool parse_start_options(int argc, char **argv, int first, start_options_t *options,
                                char *error, size_t error_size)
{
  options->stream.width = kDefaultWidth;
  options->stream.height = kDefaultHeight;
  options->stream.fps = kDefaultFps;
  options->rikey = NULL;
  options->rikey_id = 0;

  for (int index = first; index < argc; index++) {
    const char *flag = argv[index];
    const char *value = index + 1 < argc ? argv[index + 1] : NULL;
    bool known = strcmp(flag, "--width") == 0 || strcmp(flag, "--height") == 0 ||
                 strcmp(flag, "--fps") == 0 || strcmp(flag, "--rikey") == 0 ||
                 strcmp(flag, "--rikeyid") == 0;
    if (!known) {
      snprintf(error, error_size, "unknown option \"%s\"", flag);
      return false;
    }
    if (value == NULL) {
      snprintf(error, error_size, "%s needs a value", flag);
      return false;
    }
    index++;

    if (strcmp(flag, "--rikey") == 0) {
      options->rikey = value;
      continue;
    }
    char *end = NULL;
    long parsed = strtol(value, &end, 10);
    if (end == value || *end != '\0' || parsed < 0) {
      snprintf(error, error_size, "%s needs a number, got \"%s\"", flag, value);
      return false;
    }
    if (strcmp(flag, "--width") == 0) {
      options->stream.width = (int)parsed;
    } else if (strcmp(flag, "--height") == 0) {
      options->stream.height = (int)parsed;
    } else if (strcmp(flag, "--fps") == 0) {
      options->stream.fps = (int)parsed;
    } else {
      options->rikey_id = (unsigned int)parsed;
    }
  }
  return true;
}

static int command_start(client_t *client, const char *verb, const char *needle,
                         const char *app_needle, int argc, char **argv, int first)
{
  const host_entry_t *host = resolve_host(client, needle);
  if (host == NULL) {
    return 1;
  }

  char error[MAX_TEXT * 2];
  start_options_t options;
  if (!parse_start_options(argc, argv, first, &options, error, sizeof(error))) {
    return fail(error);
  }

  app_entry_t app;
  if (!resolve_app(client, host, app_needle, &app, error, sizeof(error))) {
    return fail(error);
  }

  stream_session_t session;
  if (!sunshine_start_app(&client->identity, host, verb, atoi(app.id), &options.stream,
                          options.rikey_id, options.rikey, &session, error, sizeof(error))) {
    return fail(error);
  }

  printf("app_id=%s\n", app.id);
  printf("app_title=%s\n", app.title);
  printf("mode=%dx%dx%d\n", options.stream.width, options.stream.height, options.stream.fps);
  printf("rikey=%s\n", session.rikey);
  printf("rikeyid=%u\n", session.rikey_id);
  printf("session_url=%s\n", session.session_url);
  return 0;
}

static bool parse_stream_options(int argc, char **argv, int first, stream_options_t *options,
                                 char *error, size_t error_size)
{
  options->width = kDefaultWidth;
  options->height = kDefaultHeight;
  options->fps = kDefaultFps;
  options->bitrate = 0;
  options->seconds = 0;
  options->verbose = false;
  options->show_stats = false;
  options->scale = PRESENTER_SCALE_FIT;
  options->transport = PRESENTER_TRANSPORT_ZLIB;
  options->pixels_divisor = 1;
  options->input_enabled = true;
  options->fit_pane = false;

  for (int index = first; index < argc; index++) {
    const char *flag = argv[index];
    if (strcmp(flag, "--verbose") == 0) {
      options->verbose = true;
      continue;
    }
    if (strcmp(flag, "--stats") == 0) {
      options->show_stats = true;
      continue;
    }
    if (strcmp(flag, "--no-input") == 0) {
      options->input_enabled = false;
      continue;
    }
    if (strcmp(flag, "--fit-pane") == 0) {
      options->fit_pane = true;
      continue;
    }
    if (strcmp(flag, "--no-fit-pane") == 0) {
      options->fit_pane = false;
      continue;
    }
    bool known = strcmp(flag, "--width") == 0 || strcmp(flag, "--height") == 0 ||
                 strcmp(flag, "--fps") == 0 || strcmp(flag, "--bitrate") == 0 ||
                 strcmp(flag, "--seconds") == 0 || strcmp(flag, "--scale") == 0 ||
                 strcmp(flag, "--transport") == 0 || strcmp(flag, "--pixels") == 0;
    if (!known) {
      snprintf(error, error_size, "unknown option \"%s\"", flag);
      return false;
    }
    const char *value = index + 1 < argc ? argv[index + 1] : NULL;
    if (value == NULL) {
      snprintf(error, error_size, "%s needs a value", flag);
      return false;
    }
    index++;

    if (strcmp(flag, "--scale") == 0) {
      if (strcmp(value, "fit") == 0) {
        options->scale = PRESENTER_SCALE_FIT;
      } else if (strcmp(value, "cover") == 0) {
        options->scale = PRESENTER_SCALE_COVER;
      } else if (strcmp(value, "fill") == 0) {
        options->scale = PRESENTER_SCALE_FILL;
      } else {
        snprintf(error, error_size, "--scale needs fit, cover or fill, got \"%s\"", value);
        return false;
      }
      continue;
    }
    if (strcmp(flag, "--transport") == 0) {
      if (strcmp(value, "raw") == 0) {
        options->transport = PRESENTER_TRANSPORT_RAW;
      } else if (strcmp(value, "zlib") == 0) {
        options->transport = PRESENTER_TRANSPORT_ZLIB;
      } else {
        snprintf(error, error_size, "--transport needs raw or zlib, got \"%s\"", value);
        return false;
      }
      continue;
    }

    char *end = NULL;
    long parsed = strtol(value, &end, 10);
    if (end == value || *end != '\0' || parsed < 0) {
      snprintf(error, error_size, "%s needs a number, got \"%s\"", flag, value);
      return false;
    }
    if (strcmp(flag, "--pixels") == 0) {
      if (parsed < 1 || parsed > 8) {
        snprintf(error, error_size, "--pixels needs 1..8, got \"%s\"", value);
        return false;
      }
      options->pixels_divisor = (int)parsed;
      continue;
    }
    if (strcmp(flag, "--pixels") == 0) {
      if (parsed < 1 || parsed > 8) {
        snprintf(error, error_size, "--pixels needs 1..8, got \"%s\"", value);
        return false;
      }
      options->pixels_divisor = (int)parsed;
      continue;
    }
    if (strcmp(flag, "--width") == 0) {
      options->width = (int)parsed;
    } else if (strcmp(flag, "--height") == 0) {
      options->height = (int)parsed;
    } else if (strcmp(flag, "--fps") == 0) {
      options->fps = (int)parsed;
    } else if (strcmp(flag, "--bitrate") == 0) {
      options->bitrate = (int)parsed;
    } else {
      options->seconds = (int)parsed;
    }
  }
  return true;
}

static int command_stream(client_t *client, const char *needle, const char *app_needle, int argc,
                          char **argv, int first)
{
  const host_entry_t *host = resolve_host(client, needle);
  if (host == NULL) {
    return 1;
  }

  char error[MAX_TEXT * 2];
  stream_options_t options;
  if (!parse_stream_options(argc, argv, first, &options, error, sizeof(error))) {
    return fail(error);
  }

  app_entry_t app;
  if (!resolve_app(client, host, app_needle, &app, error, sizeof(error))) {
    return fail(error);
  }

  int result = stream_run(&client->identity, host, &app, &options, error, sizeof(error));
  if (result == 1 && error[0] != '\0') {
    return fail(error);
  }
  return result == 2 ? 2 : 0;
}

static int command_cancel(client_t *client, const char *needle)
{
  const host_entry_t *host = resolve_host(client, needle);
  if (host == NULL) {
    return 1;
  }

  char error[MAX_TEXT * 2];
  server_info_t info;
  if (!sunshine_server_info(&client->identity, host, &info, error, sizeof(error))) {
    return fail(error);
  }
  if (info.current_game[0] == '\0' || strcmp(info.current_game, "0") == 0) {
    printf("no session running on %s\n", host->name);
    return 0;
  }

  if (!sunshine_cancel(&client->identity, host, error, sizeof(error))) {
    return fail(error);
  }

  if (!sunshine_server_info(&client->identity, host, &info, error, sizeof(error))) {
    return fail(error);
  }
  if (info.current_game[0] != '\0' && strcmp(info.current_game, "0") != 0) {
    return fail("cancel was accepted but the host still reports a session; "
                "another client may own it");
  }
  printf("cancelled %s\n", host->name);
  return 0;
}

#endif

static int command_update(void)
{
  update_info_t info;
  char error[MAIN_ERROR_SIZE];
  error[0] = '\0';
  if (!update_lookup_latest(&info, error, sizeof(error))) {
    fprintf(stderr, "update: %s\n", error);
    return 1;
  }
  if (!info.newer) {
    printf("terminal-rdp %s is the newest release\n", info.current);
    return 0;
  }
  printf("terminal-rdp %s -> %s\n", info.current, info.latest);
  fflush(stdout);
  if (!update_install(&info, true, error, sizeof(error))) {
    fprintf(stderr, "update: %s\n", error);
    return 1;
  }
  printf("installed %s; run terminal-rdp version to confirm\n", info.latest);
  return 0;
}

static void serve_on_input(void *context, const uint8_t *packet, size_t size)
{
  serve_input_t *state = context;
  if (state == NULL || state->inject == NULL) {
    return;
  }
  input_inject_t *inject = state->inject;

  uint8_t plain[256];
  const uint8_t *payload = packet;
  size_t payload_size = size;
  if (size >= 8 && packet[0] == 0x01 && packet[1] == 0x00) {
    size_t decrypted = control_crypto_decrypt(state->server->rikey, packet, size, plain,
                                              sizeof(plain));
    if (decrypted == 0) {
      log_debug("input: %zu byte control message would not decrypt", size);
      return;
    }
    payload = plain;
    payload_size = decrypted;
  }

  if (payload_size < 4) {
    return;
  }
  unsigned int message_type = (unsigned int)payload[0] | ((unsigned int)payload[1] << 8);
  payload += 4;
  payload_size -= 4;
  if (message_type != kControlInputMessage) {
    log_debug("input: ignoring control message type 0x%04x", message_type);
    return;
  }

  size_t offset = 0;
  while (offset < payload_size) {
    input_event_t event;
    size_t consumed = input_event_parse_next(payload + offset, payload_size - offset, &event);
    if (consumed == 0) {
      char hex[3 * 24 + 1];
      size_t shown = payload_size - offset < 24 ? payload_size - offset : 24;
      for (size_t index = 0; index < shown; index++) {
        snprintf(hex + index * 3, 4, "%02x ", payload[offset + index]);
      }
      hex[shown * 3] = '\0';
      log_debug("input: %zu bytes at offset %zu are not an input packet: %s",
                payload_size - offset, offset, hex);
      return;
    }
    offset += consumed;
    if (event.kind == kInputEventNone) {
      continue;
    }
    log_debug("input: kind %d code %d down %d at %d,%d", (int)event.kind, event.code,
              event.down ? 1 : 0, event.x, event.y);
    char error[MAIN_ERROR_SIZE];
    error[0] = '\0';
    if (!input_inject_send(inject, &event, error, sizeof(error))) {
      log_warn("input: %s", error);
    }
  }
}

static int command_serve(char *error, size_t error_size)
{
  server_identity_t identity;
  if (!server_identity_ensure(&identity, error, error_size)) {
    return fail(error);
  }

  server_config_t config;
  memset(&config, 0, sizeof(config));
  gethostname(config.hostname, sizeof(config.hostname) - 1);

  snprintf(config.version, sizeof(config.version), "%s", kServeAppVersion);
  snprintf(config.address, sizeof(config.address), "127.0.0.1");
  config.http_port = kServeHttpPort;
  config.https_port = kServeHttpsPort;
  config.rtsp_port = kServeRtspPort;

  config.rtsp_plain = true;
  config.codec_mode_support = 3;

  server_t server;
  server_init(&server, &config);
  if (!server_add_app(&server, kServeDesktopAppId, "Desktop")) {
    return fail("cannot register the desktop app");
  }

  transport_config_t plain_config;
  memset(&plain_config, 0, sizeof(plain_config));
  plain_config.port = config.http_port;
  plain_config.plain = true;
  transport_t *plain = transport_create(&plain_config, error, error_size);
  if (plain == NULL) {
    return fail(error);
  }

  transport_config_t secure_config;
  memset(&secure_config, 0, sizeof(secure_config));
  secure_config.port = config.https_port;
  secure_config.plain = g_serve_plain_http;
  secure_config.certificate_path = identity.certificate_path;
  secure_config.key_path = identity.key_path;
  transport_t *secure = transport_create(&secure_config, error, error_size);
  if (secure == NULL) {
    transport_destroy(plain);
    return fail(error);
  }
  if (!secure_config.plain) {
    log_info("serving on https port %u; identity %s", config.https_port,
             identity.certificate_path);
  }

  if (g_serve_capture) {
    char probe_error[MAIN_ERROR_SIZE];
    probe_error[0] = '\0';
    capture_config_t probe_capture;
    memset(&probe_capture, 0, sizeof(probe_capture));
    probe_capture.include_cursor = true;
    capture_t *probe = capture_open(&probe_capture, probe_error, sizeof(probe_error));
    if (probe == NULL) {
      transport_destroy(secure);
      transport_destroy(plain);
      return fail(probe_error);
    }
    int screen_width = 0;
    int screen_height = 0;
    capture_frame_t probe_frame;
    memset(&probe_frame, 0, sizeof(probe_frame));
    char frame_error[MAIN_ERROR_SIZE];
    frame_error[0] = '\0';
    if (capture_next(probe, &probe_frame, frame_error, sizeof(frame_error))) {
      screen_width = probe_frame.width;
      screen_height = probe_frame.height;
    } else {
      log_warn("capture: %s", frame_error);
    }
    capture_close(probe);

    encoder_config_t probe_encoder;
    memset(&probe_encoder, 0, sizeof(probe_encoder));
    probe_encoder.width = 1280;
    probe_encoder.height = 720;
    probe_encoder.fps = 60;
    probe_encoder.bitrate_kbps = kServeBitrateKbps;
    encoder_t *probe_enc = g_serve_encoder != NULL
                               ? encoder_create_named(g_serve_encoder, probe_encoder, probe_error,
                                                      sizeof(probe_error))
                               : encoder_create(probe_encoder, probe_error, sizeof(probe_error));
    if (probe_enc == NULL) {
      transport_destroy(secure);
      transport_destroy(plain);
      return fail(probe_error);
    }
    log_info("capture: %s ready, encoding with %s", capture_name(probe), encoder_name(probe_enc));
    encoder_destroy(probe_enc);

    char inject_error[MAIN_ERROR_SIZE];
    inject_error[0] = '\0';
    g_serve_inject = input_inject_open(screen_width, screen_height, inject_error,
                                       sizeof(inject_error));
    if (g_serve_inject == NULL) {
      log_warn("input: %s", inject_error);
    }
  }

  rtsp_server_config_t rtsp_config;
  memset(&rtsp_config, 0, sizeof(rtsp_config));
  rtsp_config.port = config.rtsp_port;
  rtsp_config.width = 1280;
  rtsp_config.height = 720;
  rtsp_config.fps = 60;
  rtsp_config.capture_screen = g_serve_capture;
  rtsp_config.encoder_name = g_serve_encoder;
  rtsp_config.bitrate_kbps = kServeBitrateKbps;
  rtsp_config.video_port = kServeVideoPort;
  rtsp_config.audio_port = kServeAudioPort;
  rtsp_config.control_port = kServeControlPort;
  rtsp_server_t *rtsp = rtsp_server_create(&rtsp_config, error, error_size);
  if (rtsp == NULL) {
    transport_destroy(secure);
    transport_destroy(plain);
    return fail(error);
  }

  control_stream_config_t control_config;
  memset(&control_config, 0, sizeof(control_config));
  control_config.port = kServeControlPort;
  serve_input_t input_state;
  input_state.inject = g_serve_inject;
  input_state.server = &server;
  control_config.on_input = serve_on_input;
  control_config.context = &input_state;
  control_stream_t *control = control_stream_create(&control_config, error, error_size);
  if (control == NULL) {
    rtsp_server_destroy(rtsp);
    transport_destroy(secure);
    transport_destroy(plain);
    return fail(error);
  }

  struct {
    transport_t *transport;
    int fd;
    bool is_rtsp;
  } listeners[3] = {{plain, transport_native_fd(plain), false},
                    {secure, transport_native_fd(secure), false},
                    {NULL, rtsp_server_native_fd(rtsp), true}};

  while (!g_serve_interrupted) {
    fd_set readable;
    FD_ZERO(&readable);
    int highest = -1;
    for (size_t index = 0; index < 3; index++) {
      FD_SET(listeners[index].fd, &readable);
      if (listeners[index].fd > highest) {
        highest = listeners[index].fd;
      }
    }
    struct timeval timeout = {0, 20000};
    int ready = select(highest + 1, &readable, NULL, NULL, &timeout);

    control_stream_service(control, 0);

    if (control_stream_has_peer(control)) {
      g_control_peer_seen = true;
    }
    if (rtsp_server_streaming(rtsp) && g_control_peer_seen && !control_stream_has_peer(control)) {
      log_info("rtsp: control channel is gone, stopping video");
      rtsp_server_stop_session(rtsp);
      g_control_peer_seen = false;
    }
    if (server.state != SERVER_STATE_STREAMING && rtsp_server_streaming(rtsp)) {
      log_info("rtsp: the session ended, stopping video");
      rtsp_server_stop_session(rtsp);
    }

    if (ready <= 0) {
      continue;
    }

    for (size_t index = 0; index < 3; index++) {
      if (!FD_ISSET(listeners[index].fd, &readable)) {
        continue;
      }
      if (listeners[index].is_rtsp) {
        char rtsp_error[256];
        if (rtsp_server_service(rtsp, rtsp_error, sizeof(rtsp_error)) < 0) {
          log_warn("rtsp: %s", rtsp_error);
        }
        continue;
      }
      byte_stream_t stream;
      void *connection = NULL;
      if (transport_accept_ready(listeners[index].transport, &stream, &connection, error,
                                 error_size) != TRANSPORT_ACCEPTED) {

        log_warn("accept: %s", error);
        continue;
      }
      if (http_server_handle_one(&server, &stream, transport_local_address(listeners[index].transport, connection),
                                 error, error_size) == HTTP_SERVER_ERROR) {
        log_warn("request failed: %s", error);
      }
      transport_connection_close(listeners[index].transport, connection);
    }
  }

  uint64_t sessions = rtsp_server_sessions(rtsp);
  rtsp_server_destroy(rtsp);
  transport_destroy(secure);
  transport_destroy(plain);
  control_stream_destroy(control);
  input_inject_close(g_serve_inject);
  g_serve_inject = NULL;
  log_info("serve stopped after %llu launches, %llu cancels, %llu rejected, %llu sessions",
           server.launches, server.cancels, server.rejected, (unsigned long long)sessions);
  return 0;
}

int main(int argc, char **argv)
{
  if (argc < 2) {
    usage(stderr);
    return 2;
  }
  const char *command = argv[1];
  if (strcmp(command, "help") == 0 || strcmp(command, "--help") == 0) {
    usage(stdout);
    return 0;
  }

  if (strcmp(command, "encoders") == 0) {
    char report[MAIN_ERROR_SIZE];
    report[0] = '\0';
    encoder_describe(report, sizeof(report));
    fputs(report, stdout);
    return 0;
  }
  if (strcmp(command, "update") == 0) {
    return command_update();
  }
  if (strcmp(command, "version") == 0 || strcmp(command, "--version") == 0) {
    printf("%s\n", terminal_rdp_id());
    return 0;
  }

  bool trace = false;
  if (parse_log_flags(&argc, argv, &trace) != 0) {
    return 1;
  }
#ifndef TERMINAL_RDP_SERVE_ONLY

  for (int index = 2; index < argc; index++) {
    if (strcmp(argv[index], "--plain-http") == 0 && strcmp(command, "serve") != 0) {
      sunshine_set_plain_http(true);
      for (int shift = index; shift + 1 < argc; shift++) {
        argv[shift] = argv[shift + 1];
      }
      argc--;
      index--;
    }
  }
#endif
  log_info("terminal-rdp %s", command);

#ifndef TERMINAL_RDP_SERVE_ONLY
  client_t client;
  memset(&client, 0, sizeof(client));
  if (load_client(&client) != 0) {
    log_close();
    return 1;
  }
#endif

  int status = 2;
#ifndef TERMINAL_RDP_SERVE_ONLY
  if (strcmp(command, "hosts") == 0) {
    status = command_hosts(&client);
  } else if (strcmp(command, "info") == 0 && argc >= 3) {
    status = command_info(&client, argv[2]);
  } else if (strcmp(command, "apps") == 0 && argc >= 3) {
    status = command_apps(&client, argv[2]);
  } else if ((strcmp(command, "launch") == 0 || strcmp(command, "resume") == 0) && argc >= 4) {
    status = command_start(&client, command, argv[2], argv[3], argc, argv, 4);
  } else if (strcmp(command, "cancel") == 0 && argc >= 3) {
    status = command_cancel(&client, argv[2]);
  } else if (strcmp(command, "stream") == 0 && argc >= 4) {
    status = command_stream(&client, argv[2], argv[3], argc, argv, 4);
  } else if (strcmp(command, "paint-test") == 0) {
    int seconds = 3;
    int fps = 30;
    presenter_scale_t scale = PRESENTER_SCALE_FIT;
    presenter_transport_t transport = PRESENTER_TRANSPORT_ZLIB;
    int pixels_divisor = 1;
    bool noise = false;
    char error[MAX_TEXT * 2];
    for (int index = 2; index < argc; index++) {
      if (strcmp(argv[index], "--seconds") == 0 && index + 1 < argc) {
        seconds = atoi(argv[++index]);
      } else if (strcmp(argv[index], "--fps") == 0 && index + 1 < argc) {
        fps = atoi(argv[++index]);
      } else if (strcmp(argv[index], "--pixels") == 0 && index + 1 < argc) {
        pixels_divisor = atoi(argv[++index]);
        if (pixels_divisor < 1) {
          pixels_divisor = 1;
        }
      } else if (strcmp(argv[index], "--noise") == 0) {
        noise = true;
      } else if (strcmp(argv[index], "--transport") == 0 && index + 1 < argc) {
        transport = strcmp(argv[index + 1], "raw") == 0 ? PRESENTER_TRANSPORT_RAW
                                                       : PRESENTER_TRANSPORT_ZLIB;
        index++;
      } else if (strcmp(argv[index], "--scale") == 0 && index + 1 < argc) {
        const char *value = argv[++index];
        if (strcmp(value, "cover") == 0) {
          scale = PRESENTER_SCALE_COVER;
        } else if (strcmp(value, "fill") == 0) {
          scale = PRESENTER_SCALE_FILL;
        } else if (strcmp(value, "fit") != 0) {
          snprintf(error, sizeof(error), "--scale needs fit, cover or fill, got \"%s\"", value);
          status = fail(error);
          goto finish;
        }
      } else {
        error[0] = '\0';
        snprintf(error, sizeof(error), "unknown paint-test option \"%s\"", argv[index]);
        status = fail(error);
        goto finish;
      }
    }
    status = presenter_run_test(seconds, fps, scale, transport, pixels_divisor, noise, error,
                                sizeof(error)) == 0
                 ? 0
                 : fail(error);
  } else
#endif
  if (strcmp(command, "serve") == 0) {
    for (int index = 2; index < argc; index++) {
      if (strcmp(argv[index], "--capture") == 0) {
        g_serve_capture = true;
      } else if (strcmp(argv[index], "--encoder") == 0 && index + 1 < argc) {
        g_serve_encoder = argv[++index];
      } else if (strcmp(argv[index], "--plain-http") == 0) {
        g_serve_plain_http = true;
      }
    }
    struct sigaction action;
    memset(&action, 0, sizeof(action));
    action.sa_handler = handle_serve_signal;
    sigemptyset(&action.sa_mask);
    sigaction(SIGINT, &action, NULL);
    sigaction(SIGTERM, &action, NULL);
    char serve_error[MAIN_ERROR_SIZE];
    serve_error[0] = '\0';
    status = command_serve(serve_error, sizeof(serve_error));
  } else if (strcmp(command, "pair") == 0) {
    log_error("pair is not implemented yet (Docket 85).");
  } else {
    log_error("unknown or incomplete command \"%s\"", command);
    usage(stderr);
  }

#ifndef TERMINAL_RDP_SERVE_ONLY
finish:
#endif
  log_info("exit %d", status);
  log_close();
  return status;
}
