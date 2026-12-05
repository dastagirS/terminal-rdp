#include "update.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "log.h"
#include "progress.h"
#include "version.h"
#include "update_http.h"

#if defined(__APPLE__)
#include <CommonCrypto/CommonDigest.h>
#include <mach-o/dyld.h>
#else
#include <openssl/evp.h>
#endif

#if defined(__linux__) && defined(__x86_64__)
#define UPDATE_PLATFORM "linux-x86_64"
#elif defined(__APPLE__) && defined(__aarch64__)
#define UPDATE_PLATFORM "macos-arm64"
#endif

enum {
  kVersionParts = 4,
  kDigestHexChars = 64,
  kProgressRedrawMs = 80,
  kProgressPercentStep = 10,
  kDefaultTerminalWidth = 60,
  kBarReserveColumns = 44,
  kMinimumBarWidth = 24,
  kExecutableMode = 0755,
  kPathMax = 4096,
  kShaReadBytes = 1 << 16,
};

#define UPDATE_REPOSITORY "dastagirS/terminal-rdp"

static const char kApiLatest[] = "https://api.github.com/repos/" UPDATE_REPOSITORY "/releases/latest";
static const char kDownloadBase[] = "https://github.com/" UPDATE_REPOSITORY "/releases/download";

static double now_ms(void) {
  struct timespec moment;
  clock_gettime(CLOCK_MONOTONIC, &moment);
  return (double)moment.tv_sec * 1000.0 + (double)moment.tv_nsec / 1000000.0;
}

int update_compare_versions(const char *left, const char *right) {
  long left_parts[kVersionParts] = {0};
  long right_parts[kVersionParts] = {0};
  const char *cursors[2] = {left, right};
  long *targets[2] = {left_parts, right_parts};

  for (int side = 0; side < 2; side++) {
    const char *cursor = cursors[side];
    for (int part = 0; part < kVersionParts && *cursor != '\0'; part++) {
      while (*cursor == '.' || *cursor == 'v') {
        cursor++;
      }
      if (!isdigit((unsigned char)*cursor)) {
        break;
      }
      targets[side][part] = strtol(cursor, (char **)&cursor, 10);
      if (*cursor != '.') {
        break;
      }
    }
  }

  for (int part = 0; part < kVersionParts; part++) {
    if (left_parts[part] != right_parts[part]) {
      return left_parts[part] < right_parts[part] ? -1 : 1;
    }
  }
  return 0;
}

bool update_extract_tag(const char *json, char *out, size_t out_size) {
  static const char kKey[] = "\"tag_name\"";
  const char *found = strstr(json, kKey);
  if (found == NULL) {
    return false;
  }
  const char *colon = strchr(found + sizeof kKey - 1, ':');
  if (colon == NULL) {
    return false;
  }
  const char *open = strchr(colon, '"');
  if (open == NULL) {
    return false;
  }
  const char *close = strchr(open + 1, '"');
  if (close == NULL) {
    return false;
  }
  size_t length = (size_t)(close - (open + 1));
  if (length == 0 || length >= out_size) {
    return false;
  }
  memcpy(out, open + 1, length);
  out[length] = '\0';
  return true;
}

bool update_asset_name_for_platform(const char *tag, char *out, size_t out_size) {
#ifdef UPDATE_PLATFORM
  int written = snprintf(out, out_size, "terminal-rdp-%s-%s.tar.gz", tag, UPDATE_PLATFORM);
  return written > 0 && (size_t)written < out_size;
#else
  (void)tag;
  (void)out;
  (void)out_size;
  return false;
#endif
}

bool update_lookup_latest(update_info_t *info, char *error, size_t error_size) {
  memset(info, 0, sizeof *info);
  snprintf(info->current, sizeof info->current, "%s", terminal_rdp_version());

  char *json = NULL;
  size_t length = 0;
  if (!update_http_get_text(kApiLatest, &json, &length, error, error_size)) {
    return false;
  }
  bool ok = update_extract_tag(json, info->tag, sizeof info->tag);
  free(json);
  if (!ok) {
    snprintf(error, error_size, "the release API did not name a tag");
    return false;
  }

  const char *tag_without_v = info->tag[0] == 'v' ? info->tag + 1 : info->tag;
  snprintf(info->latest, sizeof info->latest, "%s", tag_without_v);

  if (!update_asset_name_for_platform(info->tag, info->asset_name, sizeof info->asset_name)) {
    snprintf(error, error_size, "this build has no release archive (built for no published platform)");
    return false;
  }
  snprintf(info->asset_url, sizeof info->asset_url, "%s/%s/%s", kDownloadBase, info->tag,
           info->asset_name);
  snprintf(info->sums_url, sizeof info->sums_url, "%s/%s/SHA256SUMS.txt", kDownloadBase, info->tag);

  info->newer = update_compare_versions(info->current, info->latest) < 0;
  return true;
}

static bool digest_hex(const char *path, char *out, size_t out_size, char *error,
                       size_t error_size) {
  FILE *file = fopen(path, "rb");
  if (file == NULL) {
    snprintf(error, error_size, "cannot read %s", path);
    return false;
  }
  unsigned char *chunk = malloc(kShaReadBytes);
  unsigned char digest[kDigestHexChars / 2];
  if (chunk == NULL) {
    fclose(file);
    snprintf(error, error_size, "out of memory");
    return false;
  }

#if defined(__APPLE__)
  CC_SHA256_CTX context;
  CC_SHA256_Init(&context);
  size_t read_bytes = 0;
  while ((read_bytes = fread(chunk, 1, kShaReadBytes, file)) > 0) {
    CC_SHA256_Update(&context, chunk, (CC_LONG)read_bytes);
  }
  CC_SHA256_Final(digest, &context);
#else
  EVP_MD_CTX *context = EVP_MD_CTX_new();
  unsigned int digest_length = 0;
  bool hashed = context != NULL && EVP_DigestInit_ex(context, EVP_sha256(), NULL) == 1;
  size_t read_bytes = 0;
  while (hashed && (read_bytes = fread(chunk, 1, kShaReadBytes, file)) > 0) {
    hashed = EVP_DigestUpdate(context, chunk, read_bytes) == 1;
  }
  if (hashed) {
    hashed = EVP_DigestFinal_ex(context, digest, &digest_length) == 1 &&
             digest_length == sizeof digest;
  }
  EVP_MD_CTX_free(context);
  if (!hashed) {
    free(chunk);
    fclose(file);
    snprintf(error, error_size, "cannot hash %s", path);
    return false;
  }
#endif
  free(chunk);
  fclose(file);

  if (out_size < sizeof digest * 2 + 1) {
    snprintf(error, error_size, "digest buffer is too small");
    return false;
  }
  for (size_t index = 0; index < sizeof digest; index++) {
    snprintf(out + index * 2, out_size - index * 2, "%02x", digest[index]);
  }
  return true;
}

static bool is_hex_digit(char value) {
  return (value >= '0' && value <= '9') || (value >= 'a' && value <= 'f') ||
         (value >= 'A' && value <= 'F');
}

static bool line_names_asset(const char *line, size_t line_length, const char *asset_name) {
  while (line_length > 0 && (line[line_length - 1] == '\r' || line[line_length - 1] == ' ')) {
    line_length--;
  }
  size_t asset_length = strlen(asset_name);
  if (line_length < kDigestHexChars + 1 + asset_length) {
    return false;
  }
  for (size_t index = 0; index < kDigestHexChars; index++) {
    if (!is_hex_digit(line[index])) {
      return false;
    }
  }
  return strncmp(line + line_length - asset_length, asset_name, asset_length) == 0;
}

bool update_expected_digest(const char *sums, const char *asset_name, char *out, size_t out_size) {
  if (out_size <= kDigestHexChars) {
    return false;
  }
  const char *line = sums;
  while (*line != '\0') {
    const char *end = strchr(line, '\n');
    size_t line_length = end == NULL ? strlen(line) : (size_t)(end - line);
    if (line_names_asset(line, line_length, asset_name)) {
      memcpy(out, line, kDigestHexChars);
      out[kDigestHexChars] = '\0';
      return true;
    }
    if (end == NULL) {
      break;
    }
    line = end + 1;
  }
  return false;
}

static bool read_text_file(const char *path, char *out, size_t out_size, char *error,
                           size_t error_size) {
  FILE *file = fopen(path, "rb");
  if (file == NULL) {
    snprintf(error, error_size, "cannot read %s", path);
    return false;
  }
  size_t read_bytes = fread(out, 1, out_size - 1, file);
  fclose(file);
  out[read_bytes] = '\0';
  if (read_bytes == 0) {
    snprintf(error, error_size, "%s is empty", path);
    return false;
  }
  return true;
}

static bool run_tar(const char *argument_archive, const char *argument_directory, char *error,
                    size_t error_size) {
  pid_t child = fork();
  if (child < 0) {
    snprintf(error, error_size, "cannot start tar: %s", strerror(errno));
    return false;
  }
  if (child == 0) {
    int dev_null = open("/dev/null", O_WRONLY);
    if (dev_null >= 0) {
      dup2(dev_null, STDOUT_FILENO);
      dup2(dev_null, STDERR_FILENO);
      close(dev_null);
    }
    char *arguments[] = {(char *)"tar", (char *)"-xzf", (char *)argument_archive, (char *)"-C",
                         (char *)argument_directory, (char *)"terminal-rdp", NULL};
    execvp(arguments[0], arguments);
    _exit(127);
  }
  int status = 0;
  if (waitpid(child, &status, 0) < 0) {
    snprintf(error, error_size, "cannot wait for tar: %s", strerror(errno));
    return false;
  }
  if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
    snprintf(error, error_size, "tar could not unpack the archive (status %d)",
             WIFEXITED(status) ? WEXITSTATUS(status) : -1);
    return false;
  }
  return true;
}

static bool current_executable(char *out, size_t out_size, char *error, size_t error_size) {
#if defined(__APPLE__)
  (void)out_size;
#endif
#if defined(__APPLE__)
  char buffer[kPathMax];
  uint32_t size = sizeof buffer;
  if (_NSGetExecutablePath(buffer, &size) != 0) {
    snprintf(error, error_size, "cannot locate this executable");
    return false;
  }
  if (realpath(buffer, out) == NULL) {
    snprintf(error, error_size, "cannot resolve %s", buffer);
    return false;
  }
  return true;
#else
  ssize_t length = readlink("/proc/self/exe", out, out_size - 1);
  if (length <= 0) {
    snprintf(error, error_size, "cannot locate this executable");
    return false;
  }
  out[length] = '\0';
  return true;
#endif
}

static bool copy_executable(const char *source, const char *target, char *error,
                            size_t error_size) {
  FILE *input = fopen(source, "rb");
  if (input == NULL) {
    snprintf(error, error_size, "cannot read %s", source);
    return false;
  }
  int descriptor = open(target, O_WRONLY | O_CREAT | O_TRUNC, kExecutableMode);
  if (descriptor < 0) {
    fclose(input);
    snprintf(error, error_size, "cannot write %s: %s%s", target, strerror(errno),
             errno == EACCES || errno == EPERM ? " (try running with sudo)" : "");
    return false;
  }
  FILE *output = fdopen(descriptor, "wb");
  if (output == NULL) {
    close(descriptor);
    fclose(input);
    snprintf(error, error_size, "cannot write %s: %s", target, strerror(errno));
    return false;
  }

  char buffer[kShaReadBytes];
  size_t read_bytes = 0;
  bool ok = true;
  while ((read_bytes = fread(buffer, 1, sizeof buffer, input)) > 0) {
    if (fwrite(buffer, 1, read_bytes, output) != read_bytes) {
      ok = false;
      snprintf(error, error_size, "cannot write %s", target);
      break;
    }
  }
  if (ok && ferror(input)) {
    ok = false;
    snprintf(error, error_size, "cannot read %s", source);
  }
  fclose(input);
  if (fclose(output) != 0 && ok) {
    ok = false;
    snprintf(error, error_size, "cannot flush %s", target);
  }
  if (ok && chmod(target, kExecutableMode) != 0) {
    ok = false;
    snprintf(error, error_size, "cannot mark %s executable", target);
  }
  if (!ok) {
    remove(target);
  }
  return ok;
}

typedef struct {
  bool interactive;
  bool rendered;
  int last_percent;
  double last_render_ms;
  double started_ms;
  bool finished;
} progress_ui_t;

static unsigned terminal_width(void) {
  struct winsize size;
  if (ioctl(STDERR_FILENO, TIOCGWINSZ, &size) == 0 && size.ws_col > 0) {
    unsigned width = size.ws_col > kBarReserveColumns ? size.ws_col - kBarReserveColumns : 0;
    return width < kMinimumBarWidth ? kMinimumBarWidth : width;
  }
  return kDefaultTerminalWidth;
}

static bool on_download_progress(void *context, long long transferred, long long total) {
  progress_ui_t *ui = context;
  double now = now_ms();
  int percent = 0;
  if (total > 0) {
    percent = (int)(transferred * 100 / total);
  }

  if (!ui->interactive) {
    if (percent >= ui->last_percent + kProgressPercentStep) {
      ui->last_percent = percent;
      char bytes[32];
      progress_human_bytes(transferred, bytes, sizeof bytes);
      fprintf(stderr, "downloaded %d%% (%s)\n", percent, bytes);
    }
    return true;
  }

  if (transferred != total && now - ui->last_render_ms < kProgressRedrawMs) {
    return true;
  }
  ui->last_render_ms = now;

  progress_state_t state;
  memset(&state, 0, sizeof state);
  state.transferred = transferred;
  state.total = total;
  state.elapsed_ms = now - ui->started_ms;
  state.width = terminal_width();
  char line[256];
  progress_render(&state, line, sizeof line);
  fprintf(stderr, "\r\x1b[2K%s", line);
  fflush(stderr);
  ui->rendered = true;
  return true;
}

static void finish_progress(progress_ui_t *ui) {
  if (ui->finished) {
    return;
  }
  if (ui->interactive && ui->rendered) {
    fputc('\n', stderr);
    fflush(stderr);
  }
  ui->finished = true;
}

bool update_install(const update_info_t *info, bool show_progress, char *error,
                    size_t error_size) {
  char directory[] = "/tmp/terminal-rdp-update-XXXXXX";
  if (mkdtemp(directory) == NULL) {
    snprintf(error, error_size, "cannot create a temporary directory: %s", strerror(errno));
    return false;
  }

  char archive[kPathMax];
  char sums_path[kPathMax];
  snprintf(archive, sizeof archive, "%s/%s", directory, info->asset_name);
  snprintf(sums_path, sizeof sums_path, "%s/SHA256SUMS.txt", directory);

  progress_ui_t ui;
  memset(&ui, 0, sizeof ui);
  ui.interactive = show_progress && isatty(STDERR_FILENO) != 0;
  ui.started_ms = now_ms();
  ui.last_render_ms = 0;
  ui.last_percent = -kProgressPercentStep;

  bool ok = false;
  char sums[kPathMax] = "";
  char expected[kDigestHexChars + 1] = "";
  char actual[kDigestHexChars + 1] = "";
  char target[kPathMax] = "";
  char staging[kPathMax] = "";
  char extracted[kPathMax] = "";
  snprintf(extracted, sizeof extracted, "%s/terminal-rdp", directory);

  if (!update_http_get_file(info->asset_url, archive, on_download_progress, &ui, error,
                            error_size)) {
    goto cleanup;
  }
  finish_progress(&ui);

  if (!update_http_get_file(info->sums_url, sums_path, NULL, NULL, error, error_size)) {
    goto cleanup;
  }
  if (!read_text_file(sums_path, sums, sizeof sums, error, error_size)) {
    goto cleanup;
  }
  if (!update_expected_digest(sums, info->asset_name, expected, sizeof expected)) {
    snprintf(error, error_size, "SHA256SUMS.txt does not list %s", info->asset_name);
    goto cleanup;
  }
  if (!digest_hex(archive, actual, sizeof actual, error, error_size)) {
    goto cleanup;
  }
  if (strcasecmp(expected, actual) != 0) {
    snprintf(error, error_size, "checksum mismatch: expected %s, got %s", expected, actual);
    goto cleanup;
  }

  if (!run_tar(archive, directory, error, error_size)) {
    goto cleanup;
  }

  if (!current_executable(target, sizeof target, error, error_size)) {
    goto cleanup;
  }
  snprintf(staging, sizeof staging, "%s.update-%ld", target, (long)getpid());
  if (!copy_executable(extracted, staging, error, error_size)) {
    goto cleanup;
  }
  if (rename(staging, target) != 0) {
    snprintf(error, error_size, "cannot replace %s: %s%s", target, strerror(errno),
             errno == EACCES || errno == EPERM ? " (try running with sudo)" : "");
    remove(staging);
    goto cleanup;
  }
  ok = true;

cleanup:
  finish_progress(&ui);
  remove(archive);
  remove(sums_path);
  remove(extracted);
  rmdir(directory);
  return ok;
}
