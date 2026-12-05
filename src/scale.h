#pragma once

#include <stddef.h>
#include <stdint.h>

void scale_bgra_to(const uint8_t *source, uint32_t source_width, uint32_t source_height,
                   size_t source_stride, uint8_t *target, uint32_t target_width,
                   uint32_t target_height);
