#include "memory.h"

#include <stdatomic.h>
#include <stdio.h>
#include <unistd.h>

static atomic_size_t g_peak_bytes;

#if defined(__APPLE__)

#include <mach/mach.h>

size_t memory_footprint_bytes(void)
{
  task_vm_info_data_t info;
  mach_msg_type_number_t count = TASK_VM_INFO_COUNT;
  if (task_info(mach_task_self(), TASK_VM_INFO, (task_info_t)&info, &count) != KERN_SUCCESS) {
    return 0;
  }
  return (size_t)info.phys_footprint;
}

#else

size_t memory_footprint_bytes(void)
{
  FILE *file = fopen("/proc/self/statm", "r");
  if (file == NULL) {
    return 0;
  }
  unsigned long total_pages = 0;
  unsigned long resident_pages = 0;
  int scanned = fscanf(file, "%lu %lu", &total_pages, &resident_pages);
  fclose(file);
  if (scanned != 2) {
    return 0;
  }
  long page_bytes = sysconf(_SC_PAGESIZE);
  if (page_bytes <= 0) {
    page_bytes = 4096;
  }
  return (size_t)resident_pages * (size_t)page_bytes;
}

#endif

size_t memory_footprint_peak_bytes(void) { return atomic_load(&g_peak_bytes); }

size_t memory_sample(void)
{
  size_t current = memory_footprint_bytes();
  size_t peak = atomic_load(&g_peak_bytes);
  while (current > peak) {
    if (atomic_compare_exchange_weak(&g_peak_bytes, &peak, current)) {
      break;
    }
  }
  return current;
}
