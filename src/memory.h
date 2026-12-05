#ifndef TERMINAL_RDP_MEMORY_H
#define TERMINAL_RDP_MEMORY_H

#include <stddef.h>

size_t memory_footprint_bytes(void);

size_t memory_footprint_peak_bytes(void);

size_t memory_sample(void);

#endif
