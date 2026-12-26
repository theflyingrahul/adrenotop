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

// The table of -T: the devices and their processes once, as plain text

#include "nvtop/table_writer.h"

#include "nvtop/common.h"
#include "nvtop/extract_gpuinfo.h"
#include "nvtop/process_filter.h"
#include "nvtop/version.h"

#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

enum { table_width = 80 };

#define ARRAY_SIZE(x) (sizeof(x) / sizeof((x)[0]))

// A line of the table being written: its text and the columns it takes
struct table_line {
  char text[1024];
  size_t length;
  unsigned columns;
};

// Adds the string, at most columns wide. Bytes that are not part of a character
// (UTF-8) and control characters are shown as '?'. Every character counts as
// one column.
static void line_add_text(struct table_line *line, const char *string, unsigned columns) {
  const unsigned char *cursor = (const unsigned char *)string;
  while (*cursor && columns && line->length + 5 < sizeof(line->text)) {
    size_t length = *cursor < 0x80 ? 1 : *cursor >= 0xC2 && *cursor < 0xE0 ? 2 : (*cursor & 0xF0) == 0xE0 ? 3
                    : *cursor >= 0xF0 && *cursor < 0xF5                    ? 4
                                                                           : 0;
    for (size_t i = 1; i < length; ++i) {
      if ((cursor[i] & 0xC0) != 0x80)
        length = 0;
    }
    if (length == 0 || *cursor < 0x20 || *cursor == 0x7F) {
      line->text[line->length++] = '?';
      cursor++;
    } else {
      memcpy(line->text + line->length, cursor, length);
      line->length += length;
      cursor += length;
    }
    line->columns++;
    columns--;
  }
  line->text[line->length] = '\0';
}

static void line_pad(struct table_line *line, unsigned to_column) {
  while (line->columns < to_column && line->length + 1 < sizeof(line->text)) {
    line->text[line->length++] = ' ';
    line->columns++;
  }
  line->text[line->length] = '\0';
}

__attribute__((format(printf, 2, 3))) static void line_add(struct table_line *line, const char *format, ...) {
  char buffer[256];
  va_list args;
  va_start(args, format);
  vsnprintf(buffer, sizeof(buffer), format, args);
  va_end(args);
  line_add_text(line, buffer, table_width);
}

static void line_write(FILE *output, struct table_line *line) {
  while (line->length && line->text[line->length - 1] == ' ')
    line->text[--line->length] = '\0';
  fprintf(output, "%s\n", line->text);
  *line = (struct table_line){0};
}

static void write_rule(FILE *output) {
  for (unsigned i = 0; i < table_width; ++i)
    fputc('-', output);
  fputc('\n', output);
}

static void format_bytes(char *buffer, size_t size, bool valid, unsigned long long bytes) {
  static const char units[][4] = {"B", "KiB", "MiB", "GiB", "TiB"};
  double value = (double)bytes;
  size_t unit = 0;
  if (!valid) {
    snprintf(buffer, size, "N/A");
    return;
  }
  while (value >= 1024. && unit + 1 < ARRAY_SIZE(units)) {
    value /= 1024.;
    unit++;
  }
  snprintf(buffer, size, value < 10. && unit ? "%.1f %s" : "%.0f %s", value, units[unit]);
}

static void line_add_temperature(struct table_line *line, unsigned celsius, bool fahrenheit) {
  line_add(line, "%u %c", fahrenheit ? (celsius * 9 + 2) / 5 + 32 : celsius, fahrenheit ? 'F' : 'C');
}

static void write_device(FILE *output, unsigned index, const struct gpu_info *device,
                         const struct nvtop_table_options *options) {
  const struct gpuinfo_static_info *static_info = &device->static_info;
  const struct gpuinfo_dynamic_info *dynamic_info = &device->dynamic_info;
  struct table_line line = {0};
  char used[32], total[32];

  line_add(&line, "%3u  ", index);
  line_add_text(&line, GPUINFO_STATIC_FIELD_VALID(static_info, device_name) ? static_info->device_name : "N/A", 56);
  line_pad(&line, 63);
  line_add_text(&line, device->pdev[0] ? device->pdev : gpuinfo_vendor_name(device), 17);
  line_write(output, &line);

  line_add(&line, "     GPU  ");
  if (GPUINFO_DYNAMIC_FIELD_VALID(dynamic_info, gpu_util_rate))
    line_add(&line, "%u %%", dynamic_info->gpu_util_rate);
  else
    line_add(&line, "N/A");
  line_pad(&line, 20);
  line_add(&line, "Clock  ");
  if (GPUINFO_DYNAMIC_FIELD_VALID(dynamic_info, gpu_clock_speed))
    line_add(&line, "%u", dynamic_info->gpu_clock_speed);
  else
    line_add(&line, "N/A");
  if (GPUINFO_DYNAMIC_FIELD_VALID(dynamic_info, gpu_clock_speed_max))
    line_add(&line, " of %u", dynamic_info->gpu_clock_speed_max);
  if (GPUINFO_DYNAMIC_FIELD_VALID(dynamic_info, gpu_clock_speed) ||
      GPUINFO_DYNAMIC_FIELD_VALID(dynamic_info, gpu_clock_speed_max))
    line_add(&line, " MHz");
  line_pad(&line, 47);
  line_add(&line, "Memory  ");
  format_bytes(used, sizeof(used), GPUINFO_DYNAMIC_FIELD_VALID(dynamic_info, used_memory), dynamic_info->used_memory);
  format_bytes(total, sizeof(total), GPUINFO_DYNAMIC_FIELD_VALID(dynamic_info, total_memory),
               dynamic_info->total_memory);
  line_add(&line, "%s of %s", used, total);
  line_write(output, &line);

  line_add(&line, "     Temperature  ");
  if (GPUINFO_DYNAMIC_FIELD_VALID(dynamic_info, gpu_temp))
    line_add_temperature(&line, dynamic_info->gpu_temp, options->fahrenheit);
  else
    line_add(&line, "N/A");
  if (GPUINFO_STATIC_FIELD_VALID(static_info, temperature_slowdown_threshold)) {
    line_add(&line, " (slowdown ");
    line_add_temperature(&line, static_info->temperature_slowdown_threshold, options->fahrenheit);
    line_add(&line, ")");
  }
  line_pad(&line, 47);
  line_add(&line, "Power  ");
  if (GPUINFO_DYNAMIC_FIELD_VALID(dynamic_info, power_draw))
    line_add(&line, "%.1f W", dynamic_info->power_draw / 1000.);
  else
    line_add(&line, "N/A");
  if (GPUINFO_DYNAMIC_FIELD_VALID(dynamic_info, power_draw_max))
    line_add(&line, " of %.0f W", dynamic_info->power_draw_max / 1000.);
  line_pad(&line, 64);
  line_add(&line, "Fan  ");
  if (GPUINFO_DYNAMIC_FIELD_VALID(dynamic_info, fan_rpm))
    line_add(&line, "%u RPM", dynamic_info->fan_rpm);
  else if (GPUINFO_DYNAMIC_FIELD_VALID(dynamic_info, fan_speed))
    line_add(&line, "%u %%", dynamic_info->fan_speed);
  else
    line_add(&line, "N/A");
  line_write(output, &line);
}

struct table_process {
  unsigned device;
  const struct gpu_process *process;
};

// The busiest first, then those with the most memory
static int compare_processes(const void *left, const void *right) {
  const struct gpu_process *a = ((const struct table_process *)left)->process;
  const struct gpu_process *b = ((const struct table_process *)right)->process;
  const unsigned usage_a = GPUINFO_PROCESS_FIELD_VALID(a, gpu_usage) ? a->gpu_usage + 1 : 0;
  const unsigned usage_b = GPUINFO_PROCESS_FIELD_VALID(b, gpu_usage) ? b->gpu_usage + 1 : 0;
  if (usage_a != usage_b)
    return usage_a < usage_b ? 1 : -1;
  const unsigned long long memory_a = GPUINFO_PROCESS_FIELD_VALID(a, gpu_memory_usage) ? a->gpu_memory_usage : 0;
  const unsigned long long memory_b = GPUINFO_PROCESS_FIELD_VALID(b, gpu_memory_usage) ? b->gpu_memory_usage : 0;
  if (memory_a != memory_b)
    return memory_a < memory_b ? 1 : -1;
  return a->pid < b->pid ? -1 : a->pid > b->pid;
}

// The command line without the directories of the program, for which there is
// no room. The program is in quotes on Windows when its path has a space.
static void line_add_command(struct table_line *line, const char *command) {
  const char quote = command[0] == '"' ? '"' : ' ';
  const char *start = command[0] == '"' ? command + 1 : command, *name = start, *end = start;
  if (quote == '"' || start[0] == '/' || (start[0] && start[1] == ':')) {
    for (; *end && *end != quote; ++end) {
      if (*end == '/' || *end == '\\')
        name = end + 1;
    }
  }
  if (quote == '"' && *end == '"') {
    char program[256];
    snprintf(program, sizeof(program), "%.*s", (int)(end - name), name);
    line_add_text(line, program, table_width - line->columns);
    name = end + 1;
  }
  line_add_text(line, name, line->columns < table_width ? table_width - line->columns : 0);
}

static void write_processes(FILE *output, struct list_head *devices, const struct nvtop_table_options *options) {
  struct table_line line = {0};
  struct gpu_info *device;
  size_t count = 0, most = 0;
  unsigned index = 0;

  list_for_each_entry(device, devices, list) most += device->processes_count;
  struct table_process *processes = calloc(most ? most : 1, sizeof(*processes));
  if (!processes) {
    fprintf(output, "Not enough memory for the processes\n");
    return;
  }
  list_for_each_entry(device, devices, list) {
    for (unsigned i = 0; i < device->processes_count; ++i) {
      if (process_matches_options(&device->processes[i], options->process_filter))
        processes[count++] = (struct table_process){.device = index, .process = &device->processes[i]};
    }
    index++;
  }
  qsort(processes, count, sizeof(*processes), compare_processes);

  fprintf(output, "Dev      PID  User              GPU     Memory    CPU  Command\n");
  if (!count)
    fprintf(output, "              No process uses a device, or none may be shown to this user\n");
  for (size_t i = 0; i < count; ++i) {
    const struct gpu_process *process = processes[i].process;
    char memory[32];
    line_add(&line, "%3u  %7lld  ", processes[i].device, (long long)process->pid);
    line_add_text(&line, GPUINFO_PROCESS_FIELD_VALID(process, user_name) ? process->user_name : "N/A", 14);
    line_pad(&line, 30);
    if (GPUINFO_PROCESS_FIELD_VALID(process, gpu_usage))
      line_add(&line, "%3u %%", process->gpu_usage);
    else
      line_add(&line, "  N/A");
    format_bytes(memory, sizeof(memory), GPUINFO_PROCESS_FIELD_VALID(process, gpu_memory_usage),
                 process->gpu_memory_usage);
    line_add(&line, " %10s  ", memory);
    if (GPUINFO_PROCESS_FIELD_VALID(process, cpu_usage))
      line_add(&line, "%3u %%", process->cpu_usage);
    else
      line_add(&line, "  N/A");
    line_add(&line, "  ");
    line_add_command(&line, GPUINFO_PROCESS_FIELD_VALID(process, cmdline) ? process->cmdline : "N/A");
    line_write(output, &line);
  }
  free(processes);
}

void print_table(FILE *output, const char *host, time_t now, struct list_head *devices,
                 const struct nvtop_table_options *options) {
  struct table_line line = {0};
  struct gpu_info *device;
  char when[32];
  unsigned index = 0;

  const struct tm *local = localtime(&now);
  if (!local || !strftime(when, sizeof(when), "%Y-%m-%d %H:%M:%S", local))
    when[0] = '\0';
  line_add(&line, "adrenotop %s  ", NVTOP_VERSION_STRING);
  line_add_text(&line, host ? host : "", 40);
  line_pad(&line, table_width - 19);
  line_add_text(&line, when, 19);
  line_write(output, &line);
  write_rule(output);
  list_for_each_entry(device, devices, list) write_device(output, index++, device, options);
  if (!index)
    fprintf(output, "No GPU to monitor.\n");
  write_rule(output);
  if (index && !options->hide_processes)
    write_processes(output, devices, options);
}
