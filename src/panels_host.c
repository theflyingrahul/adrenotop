// SPDX-License-Identifier: GPL-3.0-or-later
// The load of the processors and the memory in use, for the panels

#include "nvtop/panels.h"

#include <string.h>

#if defined(_WIN32)
#include <windows.h>
#include <pdh.h>
#include <pdhmsg.h>

static uint64_t ticks(const FILETIME *time) { return (uint64_t)time->dwHighDateTime << 32 | time->dwLowDateTime; }

static bool read_times(uint64_t *busy, uint64_t *all) {
  FILETIME idle, kernel, user;
  if (!GetSystemTimes(&idle, &kernel, &user))
    return false;
  *all = ticks(&kernel) + ticks(&user); // (the kernel's has the idle time in it)
  *busy = *all - ticks(&idle);
  return true;
}

static bool read_memory(struct panel_host *host) {
  MEMORYSTATUSEX memory = {.dwLength = sizeof(memory)};
  if (!GlobalMemoryStatusEx(&memory))
    return false;
  host->memory_total = memory.ullTotalPhys;
  host->memory_used = memory.ullTotalPhys - memory.ullAvailPhys;
  return true;
}

// What the whole machine takes, where its firmware measures it (Snapdragon X does)
static void read_power(struct panel_host *host) {
  static PDH_HQUERY query;
  static PDH_HCOUNTER counter;
  static bool tried;
  PDH_FMT_COUNTERVALUE value;
  if (!tried) {
    tried = true;
    if (PdhOpenQueryW(NULL, 0, &query) != ERROR_SUCCESS ||
        PdhAddEnglishCounterW(query, L"\\Energy Meter(system)\\Power", 0, &counter) != ERROR_SUCCESS)
      counter = NULL;
  }
  if (counter && PdhCollectQueryData(query) == ERROR_SUCCESS &&
      PdhGetFormattedCounterValue(counter, PDH_FMT_DOUBLE, NULL, &value) == ERROR_SUCCESS && value.doubleValue > 0.)
    host->power = (float)(value.doubleValue / 1000.);
}

#elif defined(__APPLE__)
#include <mach/mach.h>
#include <sys/sysctl.h>

static bool read_times(uint64_t *busy, uint64_t *all) {
  host_cpu_load_info_data_t load;
  mach_msg_type_number_t count = HOST_CPU_LOAD_INFO_COUNT;
  if (host_statistics(mach_host_self(), HOST_CPU_LOAD_INFO, (host_info_t)&load, &count) != KERN_SUCCESS)
    return false;
  *busy = (uint64_t)load.cpu_ticks[CPU_STATE_USER] + load.cpu_ticks[CPU_STATE_SYSTEM] + load.cpu_ticks[CPU_STATE_NICE];
  *all = *busy + load.cpu_ticks[CPU_STATE_IDLE];
  return true;
}

// As the Activity Monitor counts "Memory Used": without what is a copy of files
static bool read_memory(struct panel_host *host) {
  vm_statistics64_data_t memory;
  mach_msg_type_number_t count = HOST_VM_INFO64_COUNT;
  uint64_t total = 0;
  size_t size = sizeof(total);
  if (sysctlbyname("hw.memsize", &total, &size, NULL, 0) != 0 ||
      host_statistics64(mach_host_self(), HOST_VM_INFO64, (host_info64_t)&memory, &count) != KERN_SUCCESS)
    return false;
  const uint64_t programs = memory.internal_page_count > memory.purgeable_count ? memory.internal_page_count - memory.purgeable_count : 0;
  host->memory_total = total;
  host->memory_used = (programs + memory.wire_count + memory.compressor_page_count) * (uint64_t)vm_kernel_page_size;
  if (host->memory_used > total)
    host->memory_used = total;
  return true;
}

#else

static bool read_times(uint64_t *busy, uint64_t *all) {
  unsigned long long user, nice, system, idle, wait = 0, irq = 0, softirq = 0, steal = 0;
  FILE *file = fopen("/proc/stat", "r");
  if (!file)
    return false;
  const int count = fscanf(file, "cpu %llu %llu %llu %llu %llu %llu %llu %llu", &user, &nice, &system, &idle, &wait, &irq, &softirq, &steal);
  fclose(file);
  if (count < 4)
    return false;
  *busy = user + nice + system + irq + softirq + steal;
  *all = *busy + idle + wait;
  return true;
}

static bool read_memory(struct panel_host *host) {
  char line[128];
  unsigned long long total = 0, available = 0;
  FILE *file = fopen("/proc/meminfo", "r");
  if (!file)
    return false;
  while (fgets(line, sizeof(line), file) && !(total && available)) {
    (void)(sscanf(line, "MemTotal: %llu kB", &total) == 1 || sscanf(line, "MemAvailable: %llu kB", &available) == 1);
  }
  fclose(file);
  if (!total || available > total)
    return false;
  host->memory_total = total * 1024;
  host->memory_used = (total - available) * 1024;
  return true;
}
#endif

bool panels_host_read(struct panel_host *host) {
  static uint64_t last_busy, last_all;
  uint64_t busy = 0, all = 0;
  *host = (struct panel_host){.cpu = -1.f, .power = -1.f};
  const bool timed = read_times(&busy, &all);
  if (timed && last_all && all > last_all && busy >= last_busy)
    host->cpu = 100.f * (float)(busy - last_busy) / (float)(all - last_all);
  if (timed) {
    last_busy = busy;
    last_all = all;
  }
  const bool sized = read_memory(host);
  panels_video_read(&host->video);
#ifdef _WIN32
  read_power(host);
#endif
  return timed || sized;
}
