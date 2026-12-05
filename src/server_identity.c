#include "server_identity.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#ifdef __linux__
#include <openssl/bn.h>
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/rsa.h>
#include <openssl/x509.h>
#include <sys/random.h>
#endif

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

#ifndef __linux__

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
#endif

#ifndef __linux__
static bool generate_certificate(const server_identity_t *identity, char *error, size_t error_size)
{
  char subject[160];
  snprintf(subject, sizeof(subject), "/CN=%s", kCommonName);
  char days[16];
  snprintf(days, sizeof(days), "%d", kDaysValid);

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
#else
static bool write_certificate_file(const char *path, X509 *certificate, char *error,
                                   size_t error_size)
{
  int descriptor = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
  if (descriptor < 0) {
    snprintf(error, error_size, "cannot create %s: %s", path, strerror(errno));
    return false;
  }
  FILE *file = fdopen(descriptor, "w");
  if (file == NULL) {
    close(descriptor);
    snprintf(error, error_size, "cannot write %s: %s", path, strerror(errno));
    return false;
  }
  bool ok = PEM_write_X509(file, certificate) == 1;
  fclose(file);
  if (!ok) {
    snprintf(error, error_size, "cannot write the certificate to %s", path);
  }
  return ok;
}

static bool write_key_file(const char *path, EVP_PKEY *key, char *error, size_t error_size)
{
  int descriptor = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
  if (descriptor < 0) {
    snprintf(error, error_size, "cannot create %s: %s", path, strerror(errno));
    return false;
  }
  FILE *file = fdopen(descriptor, "w");
  if (file == NULL) {
    close(descriptor);
    snprintf(error, error_size, "cannot write %s: %s", path, strerror(errno));
    return false;
  }
  bool ok = PEM_write_PrivateKey(file, key, NULL, NULL, 0, NULL, NULL) == 1;
  fclose(file);
  if (!ok) {
    snprintf(error, error_size, "cannot write the key to %s", path);
  }
  return ok;
}

static EVP_PKEY *generate_key(char *error, size_t error_size)
{
  EVP_PKEY_CTX *context = EVP_PKEY_CTX_new_id(EVP_PKEY_RSA, NULL);
  if (context == NULL) {
    snprintf(error, error_size, "cannot start key generation");
    return NULL;
  }
  EVP_PKEY *key = NULL;
  if (EVP_PKEY_keygen_init(context) <= 0 ||
      EVP_PKEY_CTX_set_rsa_keygen_bits(context, kKeyBits) <= 0 ||
      EVP_PKEY_keygen(context, &key) <= 0) {
    snprintf(error, error_size, "cannot generate a %d bit key", kKeyBits);
  }
  EVP_PKEY_CTX_free(context);
  return key;
}

static bool generate_certificate(const server_identity_t *identity, char *error, size_t error_size)
{
  EVP_PKEY *key = generate_key(error, error_size);
  if (key == NULL) {
    return false;
  }
  X509 *certificate = X509_new();
  if (certificate == NULL) {
    EVP_PKEY_free(key);
    snprintf(error, error_size, "cannot allocate a certificate");
    return false;
  }

  unsigned char serial_bytes[16];
  bool serial_ok = false;
  if (getentropy(serial_bytes, sizeof(serial_bytes)) == 0) {
    serial_bytes[0] &= 0x7f;
    BIGNUM *serial = BN_bin2bn(serial_bytes, (int)sizeof(serial_bytes), NULL);
    if (serial != NULL) {
      serial_ok = BN_to_ASN1_INTEGER(serial, X509_get_serialNumber(certificate)) != NULL;
      BN_free(serial);
    }
  }
  if (!serial_ok) {
    ASN1_INTEGER_set(X509_get_serialNumber(certificate), 1);
  }

  bool ok = X509_set_version(certificate, 2) == 1 &&
            X509_gmtime_adj(X509_getm_notBefore(certificate), 0) != NULL &&
            X509_gmtime_adj(X509_getm_notAfter(certificate), (long)kDaysValid * 24 * 60 * 60) !=
                NULL &&
            X509_set_pubkey(certificate, key) == 1;

  unsigned char common_name[64];
  snprintf((char *)common_name, sizeof(common_name), "%s", kCommonName);
  X509_NAME *name = X509_NAME_new();
  if (ok && name != NULL &&
      X509_NAME_add_entry_by_txt(name, "CN", MBSTRING_ASC, common_name, -1, -1, 0) == 1 &&
      X509_set_subject_name(certificate, name) == 1 &&
      X509_set_issuer_name(certificate, name) == 1 && X509_sign(certificate, key, EVP_sha256()) > 0) {
    ok = write_certificate_file(identity->certificate_path, certificate, error, error_size) &&
         write_key_file(identity->key_path, key, error, error_size);
  } else {
    snprintf(error, error_size, "cannot build the certificate");
    ok = false;
  }

  X509_NAME_free(name);
  X509_free(certificate);
  EVP_PKEY_free(key);
  return ok;
}
#endif

bool server_identity_ensure(server_identity_t *identity, char *error, size_t error_size)
{
  memset(identity, 0, sizeof(*identity));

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

    unlink(identity->certificate_path);
    unlink(identity->key_path);
    if (!generate_certificate(identity, error, error_size)) {
      return false;
    }
    log_info("generated a self-signed identity at %s", identity->certificate_path);
  }

  return true;
}
