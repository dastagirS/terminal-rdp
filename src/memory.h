#ifndef TERMINAL_RDP_MEMORY_H
#define TERMINAL_RDP_MEMORY_H

#include <stddef.h>

// Resident footprint reported by the kernel (phys_footprint), which is what
// Activity Monitor shows and what actually competes for RAM.
size_t memory_footprint_bytes(void);

// Highest footprint sampled in this process. Sampled, not measured by the
// kernel, so it is a lower bound on the true peak.
size_t memory_footprint_peak_bytes(void);

// Samples the current footprint and updates the peak.
size_t memory_sample(void);

#endif
