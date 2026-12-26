/*
 * Copyright (C) 2026 NVTOP contributors
 *
 * This file is part of Nvtop.
 *
 * Nvtop is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * Nvtop is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with nvtop. If not, see <http://www.gnu.org/licenses/>.
 */

// The GPUs of Windows, as the graphics kernel (dxgkrnl) counts them for any
// driver, with what Task Manager shows:
//  - the performance counters "GPU Engine" (running time of each engine for
//    each process), "GPU Process Memory" and "GPU Adapter Memory";
//  - D3DKMTQueryAdapterInfo for the name, the clock and the temperature that
//    the driver reports. A value the driver leaves at 0 is one it does not
//    have;
//  - on Snapdragon X, whose driver reports no temperature and no power, the
//    ACPI thermal zone of the GPU ("Thermal Zone Information") and the energy
//    counter of the SoC ("Energy Meter").

#include "nvtop/common.h"
#include "nvtop/extract_gpuinfo_common.h"
#include "nvtop/time.h"

#include <windows.h>

#include <cfgmgr32.h>
#include <initguid.h>

#include <devpkey.h>
#include <pdh.h>
#include <pdhmsg.h>
#include <stdio.h>
#include <string.h>
#include <uthash.h>

// From the Windows SDK's d3dkmthk.h, which MinGW does not have
typedef struct {
  UINT adapter;
  LUID luid;
  ULONG sources;
  BOOL precise_present_regions;
} kmt_adapter_info;
typedef struct {
  ULONG count;
  kmt_adapter_info *adapters;
} kmt_enum_adapters2;
typedef struct {
  UINT adapter;
  int type;
  void *data;
  UINT size;
} kmt_query_adapter_info;
typedef struct {
  UINT adapter;
} kmt_close_adapter;
typedef struct {
  WCHAR adapter[MAX_PATH], bios[MAX_PATH], dac[MAX_PATH], chip[MAX_PATH];
} kmt_registry_info;
typedef struct {
  UINT32 node, physical_adapter;
  ULONGLONG frequency, max_frequency, max_frequency_overclocked;
  ULONG voltage, max_voltage, max_voltage_overclocked;
  ULONGLONG max_transition_latency;
} kmt_node_perf_data;
typedef struct {
  UINT32 physical_adapter;
  ULONGLONG memory_frequency, max_memory_frequency, max_memory_frequency_overclocked, memory_bandwidth, pcie_bandwidth;
  ULONG fan_rpm, power, temperature; // power in tenths of a percent, temperature in tenths of a degree Celsius
  UCHAR power_state_override;
} kmt_adapter_perf_data;
typedef struct {
  UINT32 physical_adapter;
  ULONGLONG max_memory_bandwidth, max_pcie_bandwidth;
  ULONG max_fan_rpm, max_temperature, warning_temperature;
} kmt_adapter_perf_caps;
enum {
  kmt_info_registry = 8,
  kmt_info_type = 15,
  kmt_info_node_perf = 61,
  kmt_info_adapter_perf = 62,
  kmt_info_adapter_perf_caps = 63,
};
#define ARRAY_SIZE(x) (sizeof(x) / sizeof((x)[0]))
#define MYMAX(a, b) ((a) > (b) ? (a) : (b))

enum { kmt_type_render = 1 << 0, kmt_type_software = 1 << 2 };

static HMODULE gdi32;
static LONG(WINAPI *kmt_enum)(kmt_enum_adapters2 *);
static LONG(WINAPI *kmt_query)(kmt_query_adapter_info *);
static LONG(WINAPI *kmt_close)(const kmt_close_adapter *);

static bool kmt_get(UINT adapter, int type, void *data, UINT size) {
  kmt_query_adapter_info query = {.adapter = adapter, .type = type, .data = data, .size = size};
  return kmt_query(&query) >= 0;
}

// What an engine does, by the name the counters give its type
enum engine_kind { engine_3d, engine_compute, engine_encode, engine_decode, engine_video, engine_other };

struct engine_key {
  LUID luid;
  DWORD pid;
  unsigned engine;
};

struct engine_time {
  struct engine_key key;
  uint64_t running; // In 100 ns
  uint64_t used;    // Of it, since the last refresh
  UT_hash_handle hh;
};

enum { max_engines = 64 };

struct gpu_info_windows {
  struct gpu_info base;
  UINT adapter;
  LUID luid;
  bool integrated;
  bool driver_temperature;
  WCHAR thermal_zone[128];                 // Counter instance, empty when none
  bool soc_energy;                         // The instance "gpu" of "Energy Meter" is this GPU's
  uint64_t engine_running[max_engines];    // Of all the processes since the last refresh, in 100 ns
  enum engine_kind engine_kinds[max_engines];
};

static struct gpu_info_windows *gpu_infos;
static unsigned gpu_count;
static struct engine_time *engine_times;

static PDH_HQUERY query;
static PDH_HCOUNTER counter_engine, counter_process_dedicated, counter_process_shared, counter_adapter_dedicated,
    counter_adapter_shared, counter_power, counter_temperature, counter_limit;
static uint64_t last_collection; // In 100 ns, 0: none
static uint64_t collection_interval;

static bool gpuinfo_windows_init(void);
static void gpuinfo_windows_shutdown(void);
static const char *gpuinfo_windows_last_error_string(void);
static bool gpuinfo_windows_get_device_handles(struct list_head *devices, unsigned *count);
static void gpuinfo_windows_populate_static_info(struct gpu_info *gpu_info);
static void gpuinfo_windows_refresh_dynamic_info(struct gpu_info *gpu_info);
static void gpuinfo_windows_get_running_processes(struct gpu_info *gpu_info);

static struct gpu_vendor gpu_vendor_windows = {
    .init = gpuinfo_windows_init,
    .shutdown = gpuinfo_windows_shutdown,
    .last_error_string = gpuinfo_windows_last_error_string,
    .get_device_handles = gpuinfo_windows_get_device_handles,
    .populate_static_info = gpuinfo_windows_populate_static_info,
    .refresh_dynamic_info = gpuinfo_windows_refresh_dynamic_info,
    .refresh_running_processes = gpuinfo_windows_get_running_processes,
    .name = "windows",
};

__attribute__((constructor)) static void init_extract_gpuinfo_windows(void) {
  register_gpu_vendor(&gpu_vendor_windows);
}

static uint64_t now_100ns(void) {
  LARGE_INTEGER ticks, frequency;
  QueryPerformanceCounter(&ticks);
  QueryPerformanceFrequency(&frequency);
  return (uint64_t)ticks.QuadPart / (uint64_t)frequency.QuadPart * UINT64_C(10000000) +
         (uint64_t)ticks.QuadPart % (uint64_t)frequency.QuadPart * UINT64_C(10000000) / (uint64_t)frequency.QuadPart;
}

static bool gpuinfo_windows_init(void) {
  gdi32 = LoadLibraryW(L"gdi32.dll");
  if (!gdi32)
    return false;
  kmt_enum = (LONG(WINAPI *)(kmt_enum_adapters2 *))(void (*)(void))GetProcAddress(gdi32, "D3DKMTEnumAdapters2");
  kmt_query = (LONG(WINAPI *)(kmt_query_adapter_info *))(void (*)(void))GetProcAddress(gdi32, "D3DKMTQueryAdapterInfo");
  kmt_close = (LONG(WINAPI *)(const kmt_close_adapter *))(void (*)(void))GetProcAddress(gdi32, "D3DKMTCloseAdapter");
  if (!kmt_enum || !kmt_query || !kmt_close || PdhOpenQueryW(NULL, 0, &query) != ERROR_SUCCESS)
    return false;
  // A set of counters that this Windows does not have leaves its values unknown
  PdhAddEnglishCounterW(query, L"\\GPU Engine(*)\\Running Time", 0, &counter_engine);
  // What a process has in memory. "Dedicated" and "Shared Usage", which the Task Manager shows, also count what belongs to others: all the windows
  // for the program that puts them on the screen.
  if (PdhAddEnglishCounterW(query, L"\\GPU Process Memory(*)\\Local Usage", 0, &counter_process_dedicated) != ERROR_SUCCESS ||
      PdhAddEnglishCounterW(query, L"\\GPU Process Memory(*)\\Non Local Usage", 0, &counter_process_shared) != ERROR_SUCCESS) {
    PdhAddEnglishCounterW(query, L"\\GPU Process Memory(*)\\Dedicated Usage", 0, &counter_process_dedicated);
    PdhAddEnglishCounterW(query, L"\\GPU Process Memory(*)\\Shared Usage", 0, &counter_process_shared);
  }
  PdhAddEnglishCounterW(query, L"\\GPU Adapter Memory(*)\\Dedicated Usage", 0, &counter_adapter_dedicated);
  PdhAddEnglishCounterW(query, L"\\GPU Adapter Memory(*)\\Shared Usage", 0, &counter_adapter_shared);
  return true;
}

static void gpuinfo_windows_shutdown(void) {
  struct engine_time *entry, *next;
  HASH_ITER(hh, engine_times, entry, next) {
    HASH_DEL(engine_times, entry);
    free(entry);
  }
  for (unsigned i = 0; i < gpu_count; ++i)
    kmt_close(&(kmt_close_adapter){.adapter = gpu_infos[i].adapter});
  free(gpu_infos);
  gpu_infos = NULL;
  gpu_count = 0;
  if (query)
    PdhCloseQuery(query);
  query = NULL;
  counter_engine = counter_process_dedicated = counter_process_shared = counter_adapter_dedicated =
      counter_adapter_shared = counter_power = counter_temperature = counter_limit = NULL;
  last_collection = 0;
  if (gdi32)
    FreeLibrary(gdi32);
  gdi32 = NULL;
}

static const char *gpuinfo_windows_last_error_string(void) {
  return "The graphics kernel or the performance counters cannot be read";
}

static bool same_luid(LUID a, LUID b) { return a.LowPart == b.LowPart && a.HighPart == b.HighPart; }

static struct gpu_info_windows *gpu_of(LUID luid) {
  for (unsigned i = 0; i < gpu_count; ++i) {
    if (same_luid(gpu_infos[i].luid, luid))
      return &gpu_infos[i];
  }
  return NULL;
}

// The thermal zone of the GPU of Snapdragon X, by its ACPI hardware ID: its
// name is the one the firmware gives it (\_SB.TZ6), and the counter instance is
// that name in lower case
static const WCHAR *const snapdragon_gpu_zones[] = {L"ACPI\\QCOM0F91"}; // X2 Elite: "GPU Thermal Zone"

static bool find_thermal_zone(WCHAR *name, size_t name_length) {
  for (size_t i = 0; i < ARRAY_SIZE(snapdragon_gpu_zones); ++i) {
    WCHAR ids[1024];
    if (CM_Get_Device_ID_ListW(snapdragon_gpu_zones[i], ids, ARRAYSIZE(ids),
                               CM_GETIDLIST_FILTER_ENUMERATOR | CM_GETIDLIST_FILTER_PRESENT) != CR_SUCCESS ||
        !ids[0])
      continue;
    DEVINST device;
    DEVPROPTYPE type;
    ULONG size = (ULONG)(name_length * sizeof(*name));
    if (CM_Locate_DevNodeW(&device, ids, CM_LOCATE_DEVNODE_NORMAL) == CR_SUCCESS &&
        CM_Get_DevNode_PropertyW(device, &DEVPKEY_Device_BiosDeviceName, &type, (PBYTE)name, &size, 0) == CR_SUCCESS &&
        type == DEVPROP_TYPE_STRING)
      return true;
  }
  name[0] = L'\0';
  return false;
}

static bool gpuinfo_windows_get_device_handles(struct list_head *devices, unsigned *count) {
  kmt_adapter_info adapters[32];
  kmt_enum_adapters2 all = {.count = ARRAY_SIZE(adapters), .adapters = adapters};
  *count = 0;
  if (kmt_enum(&all) < 0)
    return false;
  gpu_infos = calloc(all.count ? all.count : 1, sizeof(*gpu_infos));
  if (!gpu_infos)
    return false;
  for (ULONG i = 0; i < all.count; ++i) {
    UINT type = 0;
    kmt_registry_info names = {0};
    if (!kmt_get(adapters[i].adapter, kmt_info_type, &type, sizeof(type)) || !(type & kmt_type_render) ||
        (type & kmt_type_software) || !kmt_get(adapters[i].adapter, kmt_info_registry, &names, sizeof(names)) ||
        gpu_of(adapters[i].luid)) {
      kmt_close(&(kmt_close_adapter){.adapter = adapters[i].adapter});
      continue;
    }
    struct gpu_info_windows *gpu_info = &gpu_infos[gpu_count++];
    gpu_info->adapter = adapters[i].adapter;
    gpu_info->luid = adapters[i].luid;
    gpu_info->base.vendor = &gpu_vendor_windows;
    list_add_tail(&gpu_info->base.list, devices);
  }

  // The SoC's own counters belong to a Snapdragon's GPU, its only Adreno
  for (unsigned i = 0; i < gpu_count; ++i) {
    kmt_registry_info names = {0};
    if (!kmt_get(gpu_infos[i].adapter, kmt_info_registry, &names, sizeof(names)) || !wcsstr(names.adapter, L"Adreno"))
      continue;
    gpu_infos[i].soc_energy =
        PdhAddEnglishCounterW(query, L"\\Energy Meter(gpu)\\Power", 0, &counter_power) == ERROR_SUCCESS;
    if (find_thermal_zone(gpu_infos[i].thermal_zone, ARRAY_SIZE(gpu_infos[i].thermal_zone))) {
      WCHAR path[256];
      swprintf(path, ARRAY_SIZE(path), L"\\Thermal Zone Information(%ls)\\High Precision Temperature",
               gpu_infos[i].thermal_zone);
      if (PdhAddEnglishCounterW(query, path, 0, &counter_temperature) != ERROR_SUCCESS)
        gpu_infos[i].thermal_zone[0] = L'\0';
      swprintf(path, ARRAY_SIZE(path), L"\\Thermal Zone Information(%ls)\\%% Passive Limit", gpu_infos[i].thermal_zone);
      if (gpu_infos[i].thermal_zone[0] && PdhAddEnglishCounterW(query, path, 0, &counter_limit) != ERROR_SUCCESS)
        counter_limit = NULL;
    }
    break;
  }
  *count = gpu_count;
  return true;
}

// The marketing name of the display device, longer than the adapter's string
static bool find_display_name(const WCHAR *chip, char *name, size_t size) {
  for (DWORD i = 0;; ++i) {
    DISPLAY_DEVICEW device = {.cb = sizeof(device)};
    if (!EnumDisplayDevicesW(NULL, i, &device, 0))
      return false;
    if (wcsstr(device.DeviceString, chip) &&
        WideCharToMultiByte(CP_UTF8, 0, device.DeviceString, -1, name, (int)size, NULL, NULL) > 0)
      return true;
  }
}

static void gpuinfo_windows_populate_static_info(struct gpu_info *_gpu_info) {
  struct gpu_info_windows *gpu_info = container_of(_gpu_info, struct gpu_info_windows, base);
  struct gpuinfo_static_info *static_info = &gpu_info->base.static_info;
  RESET_ALL(static_info->valid);

  kmt_registry_info names = {0};
  if (kmt_get(gpu_info->adapter, kmt_info_registry, &names, sizeof(names))) {
    const bool adreno = wcsstr(names.adapter, L"Adreno") != NULL;
    if ((adreno && find_display_name(L"Adreno", static_info->device_name, sizeof(static_info->device_name))) ||
        WideCharToMultiByte(CP_UTF8, 0, names.adapter, -1, static_info->device_name, sizeof(static_info->device_name),
                            NULL, NULL) > 0)
      SET_VALID(gpuinfo_device_name_valid, static_info->valid);
    gpu_info->integrated = adreno;
  }
  static_info->integrated_graphics = static_info->memory_shared_with_host = gpu_info->integrated;
  static_info->encode_decode_shared = false;

  kmt_adapter_perf_caps caps = {0};
  if (kmt_get(gpu_info->adapter, kmt_info_adapter_perf_caps, &caps, sizeof(caps))) {
    if (caps.warning_temperature)
      SET_GPUINFO_STATIC(static_info, temperature_slowdown_threshold, caps.warning_temperature / 10);
    if (caps.max_temperature)
      SET_GPUINFO_STATIC(static_info, temperature_shutdown_threshold, caps.max_temperature / 10);
  }
}

// The instances of a counter with a wildcard. To be freed.
static PDH_RAW_COUNTER_ITEM_W *raw_values(PDH_HCOUNTER counter, DWORD *count) {
  DWORD size = 0;
  PDH_RAW_COUNTER_ITEM_W *items = NULL;
  *count = 0;
  if (!counter)
    return NULL;
  while (PdhGetRawCounterArrayW(counter, &size, count, items) == (PDH_STATUS)PDH_MORE_DATA) {
    PDH_RAW_COUNTER_ITEM_W *larger = realloc(items, size);
    if (!larger)
      break;
    items = larger;
  }
  if (!items)
    *count = 0;
  return items;
}

static bool parse_luid(const WCHAR *name, LUID *luid) {
  unsigned high, low;
  if (swscanf(name, L"luid_0x%x_0x%x", &high, &low) != 2)
    return false;
  *luid = (LUID){.LowPart = low, .HighPart = (LONG)high};
  return true;
}

static bool single_value(PDH_HCOUNTER counter, double *value) {
  PDH_FMT_COUNTERVALUE formatted;
  if (!counter || PdhGetFormattedCounterValue(counter, PDH_FMT_DOUBLE, NULL, &formatted) != ERROR_SUCCESS ||
      (formatted.CStatus != PDH_CSTATUS_VALID_DATA && formatted.CStatus != PDH_CSTATUS_NEW_DATA))
    return false;
  *value = formatted.doubleValue;
  return true;
}

static struct gpu_process *process_of(struct gpu_info *gpu_info, DWORD pid) {
  for (unsigned i = 0; i < gpu_info->processes_count; ++i) {
    if (gpu_info->processes[i].pid == (pid_t)pid)
      return &gpu_info->processes[i];
  }
  if (gpu_info->processes_count == gpu_info->processes_array_size) {
    const unsigned size = gpu_info->processes_array_size + COMMON_PROCESS_LINEAR_REALLOC_INC;
    struct gpu_process *larger = realloc(gpu_info->processes, size * sizeof(*larger));
    if (!larger)
      return NULL;
    gpu_info->processes = larger;
    gpu_info->processes_array_size = size;
  }
  struct gpu_process *process = &gpu_info->processes[gpu_info->processes_count++];
  memset(process, 0, sizeof(*process));
  process->pid = (pid_t)pid;
  process->type = gpu_process_idle;
  return process;
}

static enum engine_kind kind_of_engine(const WCHAR *type) {
  if (!_wcsnicmp(type, L"3D", 2))
    return engine_3d;
  if (!_wcsnicmp(type, L"Compute", 7) || !_wcsnicmp(type, L"Cuda", 4))
    return engine_compute;
  if (!_wcsnicmp(type, L"VideoEncode", 11) || !_wcsnicmp(type, L"Video Encode", 12))
    return engine_encode;
  if (!_wcsnicmp(type, L"VideoDecode", 11) || !_wcsnicmp(type, L"Video Decode", 12))
    return engine_decode;
  // An Adreno's are called "Video Engine 1" and "VideoProcessing": it is not said what they do
  if (!_wcsnicmp(type, L"Video", 5))
    return engine_video;
  return engine_other;
}

static unsigned percent_of_interval(uint64_t running) {
  if (!collection_interval)
    return 0;
  const uint64_t percent = (running * 100 + collection_interval / 2) / collection_interval;
  return percent > 100 ? 100 : (unsigned)percent;
}

static float exact_percent_of_interval(uint64_t running) {
  const float percent = collection_interval ? 100.f * (float)running / (float)collection_interval : 0.f;
  return percent > 100.f ? 100.f : percent;
}

// The running time that each process added on each engine, into engine_times
static void account_engines(void) {
  DWORD count;
  PDH_RAW_COUNTER_ITEM_W *items = raw_values(counter_engine, &count);
  struct engine_time *seen = NULL, *entry, *next;
  for (DWORD i = 0; i < count; ++i) {
    // pid_24136_luid_0x00000000_0x0001033d_phys_0_eng_0_engtype_3d
    struct engine_key key;
    unsigned long pid;
    const WCHAR *luid = wcsstr(items[i].szName, L"luid_"), *engine = wcsstr(items[i].szName, L"_eng_"),
                *type = wcsstr(items[i].szName, L"_engtype_");
    memset(&key, 0, sizeof(key));
    if (swscanf(items[i].szName, L"pid_%lu_", &pid) != 1 || !luid || !parse_luid(luid, &key.luid) || !engine ||
        swscanf(engine, L"_eng_%u", &key.engine) != 1 || key.engine >= max_engines)
      continue;
    key.pid = pid;
    struct gpu_info_windows *gpu_info = gpu_of(key.luid);
    if (!gpu_info)
      continue;
    const enum engine_kind kind = type ? kind_of_engine(type + 9) : engine_other;
    gpu_info->engine_kinds[key.engine] = kind;
    const uint64_t running = (uint64_t)items[i].RawValue.FirstValue;
    HASH_FIND(hh, seen, &key, sizeof(key), entry);
    if (entry)
      continue;
    HASH_FIND(hh, engine_times, &key, sizeof(key), entry);
    uint64_t used = 0;
    // A process seen for the first time started before or during the
    // interval: only the next one tells
    if (entry) {
      used = running > entry->running ? running - entry->running : 0;
      HASH_DEL(engine_times, entry);
    } else {
      entry = calloc(1, sizeof(*entry));
      if (!entry)
        continue;
      entry->key = key;
    }
    entry->running = running;
    entry->used = used;
    HASH_ADD(hh, seen, key, sizeof(key), entry);
    gpu_info->engine_running[key.engine] += used;
  }
  HASH_ITER(hh, engine_times, entry, next) {
    HASH_DEL(engine_times, entry);
    free(entry);
  }
  engine_times = seen;
  free(items);
}

static void add_process_engines(struct gpu_info_windows *gpu_info) {
  struct engine_time *entry, *next;
  HASH_ITER(hh, engine_times, entry, next) {
    if (!same_luid(entry->key.luid, gpu_info->luid))
      continue;
    struct gpu_process *process = process_of(&gpu_info->base, entry->key.pid);
    if (!process)
      continue;
    const enum engine_kind kind = gpu_info->engine_kinds[entry->key.engine];
    if (entry->running && kind != engine_other)
      process->type = gpu_process_type_merge(process->type, kind == engine_3d        ? gpu_process_graphical
                                                            : kind == engine_compute ? gpu_process_compute
                                                                                     : gpu_process_video);
    if (!collection_interval)
      continue;
    const unsigned usage = percent_of_interval(entry->used);
    if (kind == engine_encode) {
      SET_GPUINFO_PROCESS(process, encode_usage,
                          GPUINFO_PROCESS_FIELD_VALID(process, encode_usage) ? process->encode_usage + usage : usage);
    } else if (kind == engine_decode) {
      SET_GPUINFO_PROCESS(process, decode_usage,
                          GPUINFO_PROCESS_FIELD_VALID(process, decode_usage) ? process->decode_usage + usage : usage);
    } else if (kind == engine_3d || kind == engine_compute || kind == engine_video) {
      // As Task Manager does: the busiest engine is the process's load
      if (!GPUINFO_PROCESS_FIELD_VALID(process, gpu_usage) || usage > process->gpu_usage)
        SET_GPUINFO_PROCESS(process, gpu_usage, usage);
      const float exact = exact_percent_of_interval(entry->used);
      if (exact > process->gpu_usage_exact)
        process->gpu_usage_exact = exact;
    }
  }
}

static void add_process_memory(struct gpu_info_windows *gpu_info, PDH_HCOUNTER counter) {
  DWORD count;
  PDH_RAW_COUNTER_ITEM_W *items = raw_values(counter, &count);
  for (DWORD i = 0; i < count; ++i) {
    unsigned long pid;
    LUID luid;
    const WCHAR *luid_name = wcsstr(items[i].szName, L"luid_");
    if (swscanf(items[i].szName, L"pid_%lu_", &pid) != 1 || !luid_name || !parse_luid(luid_name, &luid) ||
        !same_luid(luid, gpu_info->luid))
      continue;
    struct gpu_process *process = process_of(&gpu_info->base, pid);
    if (process)
      SET_GPUINFO_PROCESS(process, gpu_memory_usage,
                          (GPUINFO_PROCESS_FIELD_VALID(process, gpu_memory_usage) ? process->gpu_memory_usage : 0) +
                              (unsigned long long)items[i].RawValue.FirstValue);
  }
  free(items);
}

static unsigned long long adapter_memory(PDH_HCOUNTER counter, LUID wanted, bool *known) {
  DWORD count;
  unsigned long long sum = 0;
  PDH_RAW_COUNTER_ITEM_W *items = raw_values(counter, &count);
  for (DWORD i = 0; i < count; ++i) {
    LUID luid;
    if (parse_luid(items[i].szName, &luid) && same_luid(luid, wanted)) {
      sum += (unsigned long long)items[i].RawValue.FirstValue;
      *known = true;
    }
  }
  free(items);
  return sum;
}

// All the counters are read together, before the first device is refreshed
static void collect(void) {
  if (PdhCollectQueryData(query) != ERROR_SUCCESS)
    return;
  const uint64_t now = now_100ns();
  collection_interval = last_collection ? now - last_collection : 0;
  last_collection = now;
  for (unsigned i = 0; i < gpu_count; ++i)
    memset(gpu_infos[i].engine_running, 0, sizeof(gpu_infos[i].engine_running));
  account_engines();
}

static void gpuinfo_windows_refresh_dynamic_info(struct gpu_info *_gpu_info) {
  struct gpu_info_windows *gpu_info = container_of(_gpu_info, struct gpu_info_windows, base);
  struct gpuinfo_dynamic_info *dynamic_info = &gpu_info->base.dynamic_info;
  RESET_ALL(dynamic_info->valid);
  if (gpu_info == &gpu_infos[0])
    collect();

  if (collection_interval) {
    // As Task Manager does: the busiest of the engines
    uint64_t busiest = 0, encode = 0, decode = 0, by_kind[engine_other + 1] = {0};
    for (unsigned i = 0; i < max_engines; ++i) {
      const uint64_t running = gpu_info->engine_running[i];
      by_kind[gpu_info->engine_kinds[i]] = MYMAX(by_kind[gpu_info->engine_kinds[i]], running);
      if (gpu_info->engine_kinds[i] == engine_encode)
        encode = MYMAX(encode, running);
      else if (gpu_info->engine_kinds[i] == engine_decode)
        decode = MYMAX(decode, running);
      else if (gpu_info->engine_kinds[i] == engine_3d || gpu_info->engine_kinds[i] == engine_compute)
        busiest = MYMAX(busiest, running);
    }
    SET_GPUINFO_DYNAMIC(dynamic_info, gpu_util_rate, percent_of_interval(busiest));
    dynamic_info->gpu_util_exact = exact_percent_of_interval(busiest);
    dynamic_info->engines_known = true;
    dynamic_info->engine_3d = exact_percent_of_interval(by_kind[engine_3d]);
    dynamic_info->engine_compute = exact_percent_of_interval(by_kind[engine_compute]);
    dynamic_info->engine_video =
        exact_percent_of_interval(MYMAX(by_kind[engine_video], MYMAX(by_kind[engine_encode], by_kind[engine_decode])));
    gpu_info->base.gpu_util_rate_measured = true;
    if (encode)
      SET_GPUINFO_DYNAMIC(dynamic_info, encoder_rate, percent_of_interval(encode));
    if (decode)
      SET_GPUINFO_DYNAMIC(dynamic_info, decoder_rate, percent_of_interval(decode));
  }

  kmt_node_perf_data node = {.node = 0};
  if (kmt_get(gpu_info->adapter, kmt_info_node_perf, &node, sizeof(node))) {
    if (node.frequency)
      SET_GPUINFO_DYNAMIC(dynamic_info, gpu_clock_speed, (unsigned)(node.frequency / 1000000));
    if (node.max_frequency)
      SET_GPUINFO_DYNAMIC(dynamic_info, gpu_clock_speed_max, (unsigned)(node.max_frequency / 1000000));
  }
  kmt_adapter_perf_data adapter = {0};
  double value;
  if (kmt_get(gpu_info->adapter, kmt_info_adapter_perf, &adapter, sizeof(adapter))) {
    // (tenths of a degree; a chip that is on is not at 0)
    if (adapter.temperature)
      SET_GPUINFO_DYNAMIC(dynamic_info, gpu_temp, (adapter.temperature + 5) / 10);
    if (adapter.fan_rpm)
      SET_GPUINFO_DYNAMIC(dynamic_info, fan_rpm, adapter.fan_rpm);
    // (its highest value is not asked for: 38 GHz, says the driver of the X2)
    if (adapter.memory_frequency)
      SET_GPUINFO_DYNAMIC(dynamic_info, mem_clock_speed, (unsigned)(adapter.memory_frequency / 1000000));
  }
  // Tenths of a kelvin
  if (gpu_info->thermal_zone[0] && !GPUINFO_DYNAMIC_FIELD_VALID(dynamic_info, gpu_temp) &&
      single_value(counter_temperature, &value) && value > 2731.5)
    SET_GPUINFO_DYNAMIC(dynamic_info, gpu_temp, (unsigned)((value - 2731.5) / 10. + 0.5));
  dynamic_info->heat_limit = gpu_info->thermal_zone[0] && single_value(counter_limit, &value) && value > 0. ? (float)value : 0.f;
  if (gpu_info->soc_energy && single_value(counter_power, &value) && value >= 0.)
    SET_GPUINFO_DYNAMIC(dynamic_info, power_draw, (unsigned)(value + 0.5)); // Milliwatts

  bool known = false;
  unsigned long long used = adapter_memory(counter_adapter_dedicated, gpu_info->luid, &known);
  MEMORYSTATUSEX memory = {.dwLength = sizeof(memory)};
  if (gpu_info->integrated && GlobalMemoryStatusEx(&memory)) {
    used += adapter_memory(counter_adapter_shared, gpu_info->luid, &known);
    SET_GPUINFO_DYNAMIC(dynamic_info, system_total_memory, memory.ullTotalPhys);
    SET_GPUINFO_DYNAMIC(dynamic_info, system_free_memory, memory.ullAvailPhys);
    SET_GPUINFO_DYNAMIC(dynamic_info, total_memory, memory.ullTotalPhys);
  }
  if (known)
    SET_GPUINFO_DYNAMIC(dynamic_info, used_memory, used);
  if (known && GPUINFO_DYNAMIC_FIELD_VALID(dynamic_info, total_memory) && used <= dynamic_info->total_memory) {
    SET_GPUINFO_DYNAMIC(dynamic_info, free_memory, dynamic_info->total_memory - used);
    SET_GPUINFO_DYNAMIC(dynamic_info, mem_util_rate, (unsigned)(used * 100 / dynamic_info->total_memory));
  }
}

// From what collect() has read
static void gpuinfo_windows_get_running_processes(struct gpu_info *_gpu_info) {
  struct gpu_info_windows *gpu_info = container_of(_gpu_info, struct gpu_info_windows, base);
  _gpu_info->processes_count = 0;
  add_process_engines(gpu_info);
  add_process_memory(gpu_info, counter_process_dedicated);
  add_process_memory(gpu_info, counter_process_shared);
  _gpu_info->processes_query_succeeded = counter_engine != NULL && last_collection != 0;
}
