#include "paths.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

enum { kPathMaxBytes = 4096, kDirectoryMode = 0700 };

bool paths_make_directories(const char *path, char *error, size_t error_size)
{
  size_t length = strlen(path);
  if (length == 0 || length >= kPathMaxBytes) {
    snprintf(error, error_size, "directory path is empty or too long");
    return false;
  }

  char partial[kPathMaxBytes];
  memcpy(partial, path, length + 1);

  for (size_t index = 1; index < length; index++) {
    if (partial[index] != '/') {
      continue;
    }
    partial[index] = '\0';
    if (mkdir(partial, kDirectoryMode) != 0 && errno != EEXIST) {
      snprintf(error, error_size, "cannot create directory %s: %s", partial, strerror(errno));
      return false;
    }
    partial[index] = '/';
  }
  if (mkdir(partial, kDirectoryMode) != 0 && errno != EEXIST) {
    snprintf(error, error_size, "cannot create directory %s: %s", partial, strerror(errno));
    return false;
  }
  return true;
}
