#ifndef TERMINAL_RDP_PATHS_H
#define TERMINAL_RDP_PATHS_H

#include <stdbool.h>
#include <stddef.h>

bool paths_make_directories(const char *path, char *error, size_t error_size);

#endif
