#include "memory.h"

#include <mach/mach.h>
#include <stdatomic.h>

static atomic_size_t g_peak_bytes;

size_t memory_footprint_bytes(void)
{
  task_vm_info_data_t info;
  mach_msg_type_number_t count = TASK_VM_INFO_COUNT;
  if (task_info(mach_task_self(), TASK_VM_INFO, (task_info_t)&info, &count) != KERN_SUCCESS) {
    return 0;
  }
  return (size_t)info.phys_footprint;
}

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
