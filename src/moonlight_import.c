#include "moonlight_import.h"

#include <CoreFoundation/CoreFoundation.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

static const char *const kDomain = "com.moonlight-stream.Moonlight";
static const char *const kHostsSizeKey = "hosts.size";
static const char *const kUniqueIdKey = "uniqueid";
static const char *const kCertKey = "certificate";
static const char *const kKeyKey = "key";

static CFStringRef domain_string(const char *value)
{
  return CFStringCreateWithCString(kCFAllocatorDefault, value, kCFStringEncodingUTF8);
}

static CFTypeRef preference(const char *key)
{
  CFStringRef cf_key = domain_string(key);
  if (cf_key == NULL) {
    return NULL;
  }
  CFStringRef cf_domain = domain_string(kDomain);
  if (cf_domain == NULL) {
    CFRelease(cf_key);
    return NULL;
  }
  CFPreferencesAppSynchronize(cf_domain);
  CFTypeRef value = CFPreferencesCopyAppValue(cf_key, cf_domain);
  CFRelease(cf_key);
  CFRelease(cf_domain);
  return value;
}

static bool preference_string(const char *key, char *out, size_t out_size)
{
  CFTypeRef value = preference(key);
  if (value == NULL) {
    return false;
  }
  bool ok = false;
  if (CFGetTypeID(value) == CFStringGetTypeID()) {
    ok = CFStringGetCString((CFStringRef)value, out, (CFIndex)out_size, kCFStringEncodingUTF8);
  }
  CFRelease(value);
  return ok;
}

static bool preference_int(const char *key, int *out)
{
  CFTypeRef value = preference(key);
  if (value == NULL) {
    return false;
  }
  bool ok = false;
  if (CFGetTypeID(value) == CFNumberGetTypeID()) {
    ok = CFNumberGetValue((CFNumberRef)value, kCFNumberIntType, out);
  }
  CFRelease(value);
  return ok;
}

static bool preference_hex(const char *key, char *out, size_t out_size)
{
  CFTypeRef value = preference(key);
  if (value == NULL) {
    return false;
  }
  bool ok = false;
  if (CFGetTypeID(value) == CFDataGetTypeID()) {
    CFDataRef data = (CFDataRef)value;
    CFIndex length = CFDataGetLength(data);
    if (length > 0 && (size_t)(length * 2 + 1) <= out_size) {
      const UInt8 *bytes = CFDataGetBytePtr(data);
      for (CFIndex index = 0; index < length; index++) {
        snprintf(out + index * 2, 3, "%02x", bytes[index]);
      }
      ok = true;
    }
  }
  CFRelease(value);
  return ok;
}

static bool write_private_file(const char *path, const void *bytes, size_t length, mode_t mode)
{
  int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, mode);
  if (fd < 0) {
    return false;
  }
  const char *cursor = bytes;
  size_t remaining = length;
  bool ok = true;
  while (remaining > 0) {
    ssize_t written = write(fd, cursor, remaining);
    if (written <= 0) {
      ok = false;
      break;
    }
    cursor += written;
    remaining -= (size_t)written;
  }
  close(fd);
  return ok;
}

static bool preference_to_file(const char *key, const char *path, mode_t mode)
{
  CFTypeRef value = preference(key);
  if (value == NULL) {
    return false;
  }
  bool ok = false;
  if (CFGetTypeID(value) == CFDataGetTypeID()) {
    CFDataRef data = (CFDataRef)value;
    ok = write_private_file(path, CFDataGetBytePtr(data), (size_t)CFDataGetLength(data), mode);
  }
  CFRelease(value);
  return ok;
}

static bool make_directory(const char *path, mode_t mode)
{
  if (mkdir(path, mode) == 0) {
    return true;
  }
  struct stat info;
  return stat(path, &info) == 0 && S_ISDIR(info.st_mode);
}

bool identity_import(identity_t *identity, char *error, size_t error_size)
{
  const char *home = getenv("HOME");
  if (home == NULL) {
    snprintf(error, error_size, "HOME is not set");
    return false;
  }

  snprintf(identity->config_dir, sizeof(identity->config_dir), "%s/.config/terminal-rdp", home);
  char cert_dir[PATH_MAX];
  snprintf(cert_dir, sizeof(cert_dir), "%s/certs", identity->config_dir);
  if (!make_directory(identity->config_dir, 0700) || !make_directory(cert_dir, 0700)) {
    snprintf(error, error_size, "can't create %s", identity->config_dir);
    return false;
  }

  snprintf(identity->identity_cert_path, sizeof(identity->identity_cert_path), "%s/identity.crt",
           identity->config_dir);
  snprintf(identity->identity_key_path, sizeof(identity->identity_key_path), "%s/identity.key",
           identity->config_dir);

  if (!preference_to_file(kCertKey, identity->identity_cert_path, 0600)) {
    snprintf(error, error_size,
             "no client certificate in Moonlight's preferences; pair with Moonlight once, or see "
             "the self-signed identity ticket");
    return false;
  }
  if (!preference_to_file(kKeyKey, identity->identity_key_path, 0600)) {
    snprintf(error, error_size, "no client key in Moonlight's preferences");
    return false;
  }
  if (!preference_hex(kUniqueIdKey, identity->unique_id, sizeof(identity->unique_id)) &&
      !preference_string(kUniqueIdKey, identity->unique_id, sizeof(identity->unique_id))) {
    snprintf(error, error_size, "no uniqueid in Moonlight's preferences");
    return false;
  }
  return true;
}

int hosts_import(const identity_t *identity, host_entry_t *hosts, int max_hosts, char *error,
                 size_t error_size)
{
  int count = 0;
  if (!preference_int(kHostsSizeKey, &count)) {
    snprintf(error, error_size, "Moonlight has no saved hosts; pair with one first");
    return -1;
  }
  if (count > max_hosts) {
    count = max_hosts;
  }

  char key[64];
  int imported = 0;
  for (int index = 1; index <= count; index++) {
    host_entry_t *host = &hosts[imported];
    memset(host, 0, sizeof(*host));
    snprintf(key, sizeof(key), "hosts.%d.hostname", index);
    if (!preference_string(key, host->name, sizeof(host->name))) {
      continue;
    }
    snprintf(key, sizeof(key), "hosts.%d.uuid", index);
    preference_string(key, host->uuid, sizeof(host->uuid));
    snprintf(key, sizeof(key), "hosts.%d.localaddress", index);
    if (!preference_string(key, host->address, sizeof(host->address))) {
      snprintf(key, sizeof(key), "hosts.%d.manualaddress", index);
      preference_string(key, host->address, sizeof(host->address));
    }
    snprintf(key, sizeof(key), "hosts.%d.localport", index);
    int stored_port = 0;
    if (preference_int(key, &stored_port) && stored_port > 0 && stored_port <= 65535) {
      host->http_port = (unsigned short)stored_port;
    } else {
      host->http_port = 47989;
    }
    snprintf(key, sizeof(key), "hosts.%d.srvcert", index);
    snprintf(host->server_cert_path, sizeof(host->server_cert_path), "%s/certs/%s.pem",
             identity->config_dir, host->uuid[0] != '\0' ? host->uuid : "unknown");
    if (!preference_to_file(key, host->server_cert_path, 0644)) {
      host->server_cert_path[0] = '\0';
    }
    imported++;
  }

  if (imported == 0) {
    snprintf(error, error_size, "Moonlight's saved hosts have no usable entries");
    return -1;
  }
  return imported;
}

static bool matches(const char *candidate, const char *needle)
{
  size_t length = strlen(needle);
  return candidate[0] != '\0' && strncasecmp(candidate, needle, length) == 0;
}

const host_entry_t *hosts_find(const host_entry_t *hosts, int count, const char *needle)
{
  for (int index = 0; index < count; index++) {
    if (matches(hosts[index].name, needle) || matches(hosts[index].address, needle) ||
        matches(hosts[index].uuid, needle)) {
      return &hosts[index];
    }
  }
  return NULL;
}
