// The serving host's own certificate and key.
//
// Generated once with the system openssl command, because Apple exposes no public
// API to build a self-signed X.509 certificate, and keeping the TLS library out of
// the binary is a project constraint. The pair is reused on every later run: a
// client pins the certificate, so replacing it would break every paired client.

#include "server_identity.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "log.h"
#include "paths.h"

static const int kKeyBits = 2048;
static const int kDaysValid = 3650;
static const char kCommonName[] = "terminal-rdp";

static bool build_config_directory(char *out, size_t out_size, char *error, size_t error_size)
{
  const char *home = getenv("HOME");
  if (home == NULL || home[0] == '\0') {
    snprintf(error, error_size, "HOME is not set, so the identity has nowhere to live");
    return false;
  }
  int written = snprintf(out, out_size, "%s/.config/terminal-rdp", home);
  if (written < 0 || (size_t)written >= out_size) {
    snprintf(error, error_size, "config directory path is too long");
    return false;
  }
  return paths_make_directories(out, error, error_size);
}

static bool file_exists(const char *path)
{
  struct stat info;
  return stat(path, &info) == 0 && info.st_size > 0;
}

// Runs a command without a shell, so paths containing spaces or quotes cannot turn
// into extra arguments. Standard error is discarded: openssl req prints progress
// dots, which would land in the middle of the serve startup banner.
static bool run_command(char *const argv[], char *error, size_t error_size)
{
  pid_t child = fork();
  if (child < 0) {
    snprintf(error, error_size, "cannot fork openssl: %s", strerror(errno));
    return false;
  }
  if (child == 0) {
    int dev_null = open("/dev/null", O_WRONLY);
    if (dev_null >= 0) {
      dup2(dev_null, STDERR_FILENO);
      close(dev_null);
    }
    execvp(argv[0], argv);
    _exit(127);
  }

  int status = 0;
  if (waitpid(child, &status, 0) < 0) {
    snprintf(error, error_size, "cannot wait for openssl: %s", strerror(errno));
    return false;
  }
  if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
    snprintf(error, error_size, "openssl failed (status %d); is it installed?",
             WIFEXITED(status) ? WEXITSTATUS(status) : -1);
    return false;
  }
  return true;
}

static bool generate_certificate(const server_identity_t *identity, char *error, size_t error_size)
{
  char subject[160];
  snprintf(subject, sizeof(subject), "/CN=%s", kCommonName);
  char days[16];
  snprintf(days, sizeof(days), "%d", kDaysValid);
  // "rsa:2048" keeps LibreSSL and OpenSSL 3 happy; a separate -bits flag breaks
  // LibreSSL's req.
  char newkey[16];
  snprintf(newkey, sizeof(newkey), "rsa:%d", kKeyBits);

  char *request[] = {
      "openssl", "req", "-x509", "-newkey", newkey, "-nodes",
      "-keyout", (char *)identity->key_path,
      "-out", (char *)identity->certificate_path,
      "-days", days, "-subj", subject, NULL};

  if (!run_command(request, error, error_size)) {
    return false;
  }
  if (chmod(identity->key_path, 0600) != 0) {
    log_warn("could not restrict the identity key to 0600: %s", strerror(errno));
  }
  return true;
}

bool server_identity_ensure(server_identity_t *identity, char *error, size_t error_size)
{
  memset(identity, 0, sizeof(*identity));

  // Smaller than the path buffers so the joined result can never be truncated
  // silently, which is what -Wformat-truncation is warning about.
  char directory[SERVER_PATH_MAX / 4];
  if (!build_config_directory(directory, sizeof(directory), error, error_size)) {
    return false;
  }
  int written = snprintf(identity->certificate_path, sizeof(identity->certificate_path),
                         "%s/server.crt", directory);
  if (written < 0 || (size_t)written >= sizeof(identity->certificate_path)) {
    snprintf(error, error_size, "identity path is too long");
    return false;
  }
  written = snprintf(identity->key_path, sizeof(identity->key_path), "%s/server.key", directory);
  if (written < 0 || (size_t)written >= sizeof(identity->key_path)) {
    snprintf(error, error_size, "identity path is too long");
    return false;
  }

  bool have_pair = file_exists(identity->certificate_path) && file_exists(identity->key_path);
  if (!have_pair) {
    // A half-written pair is worse than none: it would be presented and rejected.
    unlink(identity->certificate_path);
    unlink(identity->key_path);
    if (!generate_certificate(identity, error, error_size)) {
      return false;
    }
    log_info("generated a self-signed identity at %s", identity->certificate_path);
  }

  return true;
}
