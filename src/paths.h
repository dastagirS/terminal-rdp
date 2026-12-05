// Directory creation for the config, state and log locations, which are several
// levels deep on a fresh machine and are created one component at a time because
// mkdir only makes the last one.

#ifndef TERMINAL_RDP_PATHS_H
#define TERMINAL_RDP_PATHS_H

#include <stdbool.h>
#include <stddef.h>

bool paths_make_directories(const char *path, char *error, size_t error_size);

#endif
