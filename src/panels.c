// SPDX-License-Identifier: GPL-3.0-or-later
// Composes the screen: panels.h. No terminal and no driver here, tests/panelsTests.c runs all of it.

#include "nvtop/panels.h"

#include "nvtop/common.h"
#include "nvtop/process_filter.h"
#include "nvtop/version.h"

#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#define ARRAY_SIZE(x) (sizeof(x) / sizeof((x)[0]))

enum { arm_up = 1, arm_down = 2, arm_left = 4, arm_right = 8 };

/* ---- the canvas ---- */

static struct panel_cell *cell_at(struct panel_canvas *canvas, unsigned row, unsigned column) {
  if (row >= canvas->height || column >= canvas->width)
    return NULL;
  if (row >= canvas->rows)
    canvas->rows = row + 1;
  return &canvas->cells[row * canvas->width + column];
}

static void put_glyph(struct panel_canvas *canvas, unsigned row, unsigned column, uint32_t glyph, enum panel_style style) {
  struct panel_cell *cell = cell_at(canvas, row, column);
  if (cell) {
    *cell = (struct panel_cell){.glyph = glyph, .style = (unsigned char)style};
  }
}

static void draw_row(struct panel_canvas *canvas, unsigned row, unsigned from, unsigned to) {
  for (unsigned column = from; column <= to; ++column) {
    struct panel_cell *cell = cell_at(canvas, row, column);
    if (cell) {
      cell->arms |= (unsigned char)((column > from ? arm_left : 0) | (column < to ? arm_right : 0));
      cell->style = panel_faint;
    }
  }
}

static void draw_column(struct panel_canvas *canvas, unsigned column, unsigned from, unsigned to) {
  for (unsigned row = from; row <= to; ++row) {
    struct panel_cell *cell = cell_at(canvas, row, column);
    if (cell) {
      cell->arms |= (unsigned char)((row > from ? arm_up : 0) | (row < to ? arm_down : 0));
      cell->style = panel_faint;
    }
  }
}

// The next character of UTF-8; what is none, and control characters, are '?'
static uint32_t next_character(const char **text) {
  const unsigned char *c = (const unsigned char *)*text;
  static const uint32_t least[] = {0, 0, 0x80, 0x800, 0x10000};
  const unsigned length = c[0] < 0x80 ? 1 : c[0] >= 0xC2 && c[0] < 0xE0 ? 2 : (c[0] & 0xF0) == 0xE0 ? 3 : (c[0] & 0xF8) == 0xF0 ? 4 : 0;
  uint32_t character = length < 2 ? c[0] : c[0] & (0xFFu >> (length + 1));
  for (unsigned i = 1; i < length; ++i) {
    if ((c[i] & 0xC0) != 0x80) {
      (*text)++;
      return '?';
    }
    character = character << 6 | (c[i] & 0x3F);
  }
  if (!length || character < least[length] || character > 0x10FFFF || (character >= 0xD800 && character < 0xE000)) {
    (*text)++;
    return '?';
  }
  *text += length;
  return character < 0x20 || (character >= 0x7F && character < 0xA0) ? '?' : character;
}

static unsigned character_columns(uint32_t character) {
  if (character < 0x300)
    return 1;
#ifdef _WIN32
  if (character > 0xFFFF)
    return 2;
#endif
  const int columns = wcwidth((wchar_t)character);
  return columns < 0 ? 1 : (unsigned)columns;
}

static unsigned text_columns(const char *text) {
  unsigned columns = 0;
  while (*text)
    columns += character_columns(next_character(&text));
  return columns;
}

// Puts the text, at most `room` columns of it; gives back the columns taken
static unsigned put_text(struct panel_canvas *canvas, unsigned row, unsigned column, unsigned room, enum panel_style style,
                         const char *text) {
  unsigned taken = 0;
  while (*text) {
    uint32_t character = next_character(&text);
    const unsigned columns = character_columns(character);
    if (!columns)
      continue; // (a mark on the character before: there is one character to a cell)
    if (taken + columns > room)
      break;
    put_glyph(canvas, row, column + taken, character, style);
    if (columns == 2)
      put_glyph(canvas, row, column + taken + 1, 0, style);
    taken += columns;
  }
  return taken;
}

// Ends at the column before `end`
static void put_text_right(struct panel_canvas *canvas, unsigned row, unsigned end, unsigned room, enum panel_style style,
                           const char *text) {
  const unsigned columns = text_columns(text);
  const unsigned width = columns < room ? columns : room;
  put_text(canvas, row, end - width, width, style, text);
}

__attribute__((format(printf, 6, 7))) static unsigned put_format(struct panel_canvas *canvas, unsigned row, unsigned column, unsigned room,
                                                                 enum panel_style style, const char *format, ...) {
  char text[256];
  va_list args;
  va_start(args, format);
  vsnprintf(text, sizeof(text), format, args);
  va_end(args);
  return put_text(canvas, row, column, room, style, text);
}

/* ---- values ---- */

static void format_bytes(char *text, size_t size, unsigned long long bytes) {
  static const char units[][4] = {"B", "KiB", "MiB", "GiB", "TiB"};
  double value = (double)bytes;
  unsigned unit = 0;
  while (value >= 1000. && unit + 1 < ARRAY_SIZE(units)) {
    value /= 1024.;
    unit++;
  }
  snprintf(text, size, unit && value < (unit >= 3 ? 99.95 : 9.95) ? "%.1f %s" : "%.0f %s", value, units[unit]);
}

// Small loads with a decimal: rounded, a computer at rest is a wall of zeros
static void format_percent(char *text, size_t size, double percent) {
  if (percent <= 0.)
    snprintf(text, size, "0 %%");
  else if (percent < .05)
    snprintf(text, size, "<0.1 %%");
  else
    snprintf(text, size, percent < 9.95 ? "%.1f %%" : "%.0f %%", percent);
}

static double gpu_load(const struct gpu_process *process) {
  return process->gpu_usage_exact > 0.f && process->gpu_usage_exact < 100.f ? process->gpu_usage_exact : process->gpu_usage;
}

static double cpu_load(const struct gpu_process *process) {
  return process->cpu_usage_exact > 0.f ? process->cpu_usage_exact : process->cpu_usage;
}

static double device_load(const struct gpuinfo_dynamic_info *now) {
  return !GPUINFO_DYNAMIC_FIELD_VALID(now, gpu_util_rate) ? -1. : now->gpu_util_exact > 0.f ? now->gpu_util_exact : now->gpu_util_rate;
}

// "1.4 / 31.6 GiB": both in the unit of the second
static void format_share(char *text, size_t size, unsigned long long used, unsigned long long total) {
  char whole[32];
  format_bytes(whole, sizeof(whole), total);
  double value = (double)used;
  const char *const unit = strchr(whole, ' ');
  for (const char *const *step = (const char *const[]){" KiB", " MiB", " GiB", " TiB", NULL}; *step && strcmp(unit, " B"); ++step) {
    value /= 1024.;
    if (!strcmp(*step, unit))
      break;
  }
  snprintf(text, size, value > 0. && value < .995 ? "%.2f / %s" : value < 99.95 ? "%.1f / %s" : "%.0f / %s", value, whole);
}

static enum panel_style load_style(double percent) {
  return percent < 50. ? panel_low : percent < 85. ? panel_middle : panel_high;
}

// "Qualcomm(R) Adreno(TM) X2-85 GPU" is "Qualcomm Adreno X2-85"
static void short_name(const char *name, char *text, size_t size) {
  static const char *const left_out[] = {"(R)", "(TM)", "(tm)", "(r)", "\xC2\xAE", "\xE2\x84\xA2"};
  size_t length = 0;
  while (*name && length + 1 < size) {
    size_t skip = 0;
    for (unsigned i = 0; i < ARRAY_SIZE(left_out) && !skip; ++i) {
      if (strncmp(name, left_out[i], strlen(left_out[i])) == 0)
        skip = strlen(left_out[i]);
    }
    if (skip)
      name += skip;
    else if (*name == ' ' && (!length || text[length - 1] == ' '))
      name++; // what was between two of them
    else
      text[length++] = *name++;
  }
  text[length] = '\0';
  if (length > 4 && strcmp(text + length - 4, " GPU") == 0)
    text[length - 4] = '\0';
}

// The command without the directories of its program, for which there is no room. On Windows the program is in quotes if its path has a space.
static void short_command(const char *command, char *text, size_t size, size_t *program) {
  const char quote = command[0] == '"' ? '"' : ' ';
  const char *start = command[0] == '"' ? command + 1 : command, *name = start, *end = start;
  if (quote == '"' || start[0] == '/' || (start[0] && start[1] == ':')) {
    for (; *end && *end != quote; ++end) {
      if ((*end == '/' || *end == '\\') && end[1] && end[1] != quote)
        name = end + 1;
    }
  } else {
    while (*end && *end != ' ')
      end++;
  }
  *program = (size_t)(end - name);
  if (*program >= size)
    *program = size - 1;
  snprintf(text, size, "%.*s%s", (int)*program, name, *end == '"' ? end + 1 : end);
}

void panels_program_name(const struct gpu_process *process, char *name, size_t size) {
  size_t program;
  short_command(GPUINFO_PROCESS_FIELD_VALID(process, cmdline) ? process->cmdline : "?", name, size, &program);
  name[program] = '\0';
}

/* ---- processes ---- */

static unsigned long long sort_value(const struct gpu_process *process, enum panel_sort sort) {
  switch (sort) {
  case panel_sort_gpu:
    return GPUINFO_PROCESS_FIELD_VALID(process, gpu_usage) ? (unsigned long long)(gpu_load(process) * 1000.) + 1 : 0;
  case panel_sort_gpu_memory:
    return GPUINFO_PROCESS_FIELD_VALID(process, gpu_memory_usage) ? process->gpu_memory_usage + 1 : 0;
  case panel_sort_cpu:
    return GPUINFO_PROCESS_FIELD_VALID(process, cpu_usage) ? (unsigned long long)(cpu_load(process) * 1000.) + 1 : 0;
  case panel_sort_memory:
    return GPUINFO_PROCESS_FIELD_VALID(process, cpu_memory_res) ? process->cpu_memory_res + 1ull : 0;
  default:
    return 0;
  }
}

static enum panel_sort sorted_by; // (qsort hands nothing on)

static int compare_processes(const void *left, const void *right) {
  const struct panel_process *a = left, *b = right;
  const enum panel_sort order[] = {sorted_by, panel_sort_gpu, panel_sort_gpu_memory};
  for (unsigned i = 0; i < ARRAY_SIZE(order) && sorted_by != panel_sort_pid; ++i) {
    const unsigned long long value_a = sort_value(a->process, order[i]), value_b = sort_value(b->process, order[i]);
    if (value_a != value_b)
      return value_a < value_b ? 1 : -1;
  }
  if (a->process->pid != b->process->pid)
    return a->process->pid < b->process->pid ? -1 : 1;
  return a->device < b->device ? -1 : a->device > b->device;
}

struct panel_process *panels_processes(struct list_head *devices, const nvtop_interface_option *filter, enum panel_sort sort,
                                       unsigned *count) {
  struct gpu_info *device;
  size_t most = 0;
  unsigned index = 0;
  *count = 0;
  list_for_each_entry(device, devices, list) most += device->processes_count;
  struct panel_process *processes = calloc(most ? most : 1, sizeof(*processes));
  if (!processes)
    return NULL;
  list_for_each_entry(device, devices, list) {
    for (unsigned i = 0; i < device->processes_count; ++i) {
      if (!filter || process_matches_options(&device->processes[i], filter))
        processes[(*count)++] = (struct panel_process){.device = index, .process = &device->processes[i]};
    }
    index++;
  }
  sorted_by = sort;
  qsort(processes, *count, sizeof(*processes), compare_processes);
  return processes;
}

/* ---- bars and graphs ---- */

// A bar of `room` columns for 100 %, an eighth of a column fine. The first `part` percent of it are in the style of the GPU's memory.
static unsigned put_bar(struct panel_canvas *canvas, unsigned row, unsigned column, unsigned room, enum panel_style style, double percent,
                        double part) {
  const unsigned first = part > 0. ? (unsigned)(part / 100. * room + .5) > 1 ? (unsigned)(part / 100. * room + .5) : 1 : 0;
  unsigned eighths = (unsigned)(percent / 100. * room * 8. + .5);
  if (eighths > room * 8)
    eighths = room * 8;
  if (!eighths && percent > 0.)
    eighths = 1;
  unsigned taken = 0;
  for (; eighths >= 8; eighths -= 8)
    put_glyph(canvas, row, column + taken, 0x2588, taken < first ? panel_gpu_memory : style), taken++;
  if (eighths)
    put_glyph(canvas, row, column + taken, 0x2590 - eighths, taken < first ? panel_gpu_memory : style), taken++;
  return taken;
}

// "GPU ███▌ 14 %": the scale is the same for all bars with the same room
static void put_gauge(struct panel_canvas *canvas, unsigned row, unsigned column, unsigned room, const char *label, enum panel_style style,
                      double percent, double part, const char *beside) {
  const unsigned beside_columns = text_columns(beside);
  put_text(canvas, row, column, 3, panel_strong, label);
  if (percent < 0.) {
    put_text(canvas, row, column + 4, room - 4, panel_faint, "not known");
  } else {
    // label, bar, " 100 %", two columns, the longest text beside a bar
    const unsigned bar = room > 4 + 6 + 2 + 15 + 4 ? room - 4 - 6 - 2 - 15 : 4;
    const unsigned taken = put_bar(canvas, row, column + 4, bar, style, percent, part);
    char text[16];
    format_percent(text, sizeof(text), percent > 100. ? 100. : percent);
    put_text(canvas, row, column + 4 + taken + (taken != 0), 6, style, text);
  }
  put_text_right(canvas, row, column + room, beside_columns, panel_text, beside);
}

static float history_value(const struct panel_history *history, const float *values, unsigned back) {
  return back < history->count ? values[(history->next + panels_history_size - 1 - back) % panels_history_size] : -1.f;
}

// Two values to a column, four steps to a row; the newest at the right. down: from the top downwards
static void put_graph(struct panel_canvas *canvas, unsigned row, unsigned column, unsigned width, unsigned height,
                      const struct panel_history *history, const float *values, bool by_load, enum panel_style style, bool down) {
  static const unsigned char dots[2][2][4] = {{{0x40, 0x04, 0x02, 0x01}, {0x80, 0x20, 0x10, 0x08}},
                                              {{0x01, 0x02, 0x04, 0x40}, {0x08, 0x10, 0x20, 0x80}}};
  for (unsigned x = 0; x < width; ++x) {
    unsigned levels[2];
    for (unsigned side = 0; side < 2; ++side) {
      const float percent = history_value(history, values, 2 * (width - 1 - x) + 1 - side);
      levels[side] = percent < 0.f ? 0 : (unsigned)((percent > 100.f ? 100.f : percent) / 100.f * (float)(4 * height) + .5f);
      if (!levels[side] && percent > 0.f)
        levels[side] = 1;
    }
    for (unsigned y = 0; y < height; ++y) {
      unsigned pattern = 0;
      for (unsigned side = 0; side < 2; ++side) {
        for (unsigned step = 0; step < 4; ++step) {
          if (levels[side] > 4 * y + step)
            pattern |= dots[down][side][step];
        }
      }
      if (pattern)
        put_glyph(canvas, down ? row + y : row + height - 1 - y, column + x, 0x2800 + pattern,
                  by_load ? load_style(100. * y / height + 1.) : style);
    }
  }
}

// How long ago a place of the graph was, on the line between two of them
static void put_ticks(struct panel_canvas *canvas, unsigned row, unsigned from, unsigned end, unsigned interval) {
  static const unsigned seconds[] = {30, 60, 120, 300, 600, 1200};
  unsigned last = end;
  for (unsigned i = 0; i < ARRAY_SIZE(seconds) && interval; ++i) {
    char text[16];
    const unsigned back = seconds[i] * 1000 / interval / 2;
    snprintf(text, sizeof(text), seconds[i] < 120 ? " %u s " : " %u min ", seconds[i] < 120 ? seconds[i] : seconds[i] / 60);
    const unsigned columns = (unsigned)strlen(text);
    if (back + columns + 1 >= end - from)
      break;
    const unsigned column = end - back - columns / 2;
    if (column + columns + 2 > last)
      continue;
    put_text(canvas, row, column, columns, panel_faint, text);
    last = column;
  }
}

/* ---- the panels ---- */

static void put_metric(struct panel_canvas *canvas, unsigned row, unsigned column, unsigned label_columns, unsigned value_columns,
                       const char *label, const char *value, enum panel_style style) {
  put_text(canvas, row, column, label_columns, panel_faint, label);
  put_text_right(canvas, row, column + label_columns + 1 + value_columns, value_columns, value[0] == '-' ? panel_faint : style, value);
}

static int in_unit(unsigned celsius, bool fahrenheit) { return (int)(fahrenheit ? (celsius * 9 + 2) / 5 + 32 : celsius); }

// The video unit of the machine stands with the first device. NULL: not with this one
static const struct panel_video *video_beside(const struct panels_view *view, unsigned index) {
  return !index && view->host && view->host->video.state != panel_video_unknown ? &view->host->video : NULL;
}

// "Video on  decode mpv  encode ffmpeg"; "dec", "enc" in a narrow terminal
static void put_video(struct panel_canvas *canvas, unsigned row, unsigned column, unsigned room, const struct panel_video *video) {
  const struct {
    const char *what, *program;
  } uses[] = {{"decode", video->decoding}, {"encode", video->encoding}};
  const unsigned end = column + room, label = room < 40 ? 3 : 6;
  const bool on = video->state == panel_video_on, both = video->decoding[0] && video->encoding[0];
  column += put_text(canvas, row, column, 5, panel_faint, "Video") + 1;
  column += put_text(canvas, row, column, 3, on ? panel_text : panel_faint, on ? "on" : "off") + 2;
  if (on && !video->decoding[0] && !video->encoding[0])
    put_text(canvas, row, column, end - column, panel_faint, "no program seen");
  for (unsigned i = 0; on && i < ARRAY_SIZE(uses); ++i) {
    if (!uses[i].program[0] || column + label + 1 + 3 > end)
      continue;
    column += put_text(canvas, row, column, label, panel_faint, uses[i].what) + 1;
    unsigned most = end - column;
    // The first of two leaves the second what it needs, or half
    if (both && !i && most > label + 3) {
      const unsigned names = most - label - 3, second = text_columns(uses[1].program);
      most = second < names / 2 ? names - second : names - names / 2;
    }
    column += put_text(canvas, row, column, most, panel_text, uses[i].program) + 2;
  }
}

// Whether a device has a third row: its engines, the clock of its memory, the video unit beside it
static bool device_details(const struct gpu_info *device, const struct panel_video *video) {
  return video || device->dynamic_info.engines_known || device->dynamic_info.heat_limit > 0.f ||
         GPUINFO_DYNAMIC_FIELD_VALID(&device->dynamic_info, mem_clock_speed);
}

static void device_panel(struct panel_canvas *canvas, unsigned row, unsigned middle, unsigned index, const struct gpu_info *device,
                         const struct panel_video *video, bool fahrenheit) {
  const struct gpuinfo_static_info *fixed = &device->static_info;
  const struct gpuinfo_dynamic_info *now = &device->dynamic_info;
  const unsigned end = canvas->width - 1;
  char name[128], text[96];

  short_name(GPUINFO_STATIC_FIELD_VALID(fixed, device_name) ? fixed->device_name : "unknown device", name, sizeof(name));
  const char *where = device->pdev[0] ? device->pdev : gpuinfo_vendor_name(device);
  const unsigned where_columns = where && where[0] ? text_columns(where) : 0;
  unsigned column = 2 + put_format(canvas, row, 2, 12, panel_faint, " %u  ", index);
  const unsigned name_room = end - column - 3 - (where_columns ? where_columns + 4 : 0);
  column += put_text(canvas, row, column, name_room, panel_strong, name);
  put_text(canvas, row, column, 1, panel_text, " ");
  if (where_columns && where_columns + 12 < end) {
    put_text(canvas, row, end - 2 - where_columns, 1, panel_faint, " ");
    put_text(canvas, row, end - 1 - where_columns, where_columns, panel_faint, where);
    put_text(canvas, row, end - 1, 1, panel_faint, " ");
  }

  const unsigned room = middle - 3;
  double percent = device_load(now);
  put_gauge(canvas, row + 1, 2, room, "GPU", load_style(percent), percent, 0., "");
  const bool has_used = GPUINFO_DYNAMIC_FIELD_VALID(now, used_memory), has_total = GPUINFO_DYNAMIC_FIELD_VALID(now, total_memory);
  text[0] = '\0';
  if (has_used && has_total)
    format_share(text, sizeof(text), now->used_memory, now->total_memory);
  else if (has_used)
    format_bytes(text, sizeof(text), now->used_memory);
  else if (has_total)
    snprintf(text, sizeof(text), "of "), format_bytes(text + 3, sizeof(text) - 3, now->total_memory);
  percent = has_used && has_total && now->total_memory ? 100. * (double)now->used_memory / (double)now->total_memory : -1.;
  put_gauge(canvas, row + 2, 2, room, "MEM", panel_gpu_memory, percent, 0., text);

  const unsigned left = middle + 2, space = end - left;
  const bool wide = space >= 37;
  const unsigned first_value = wide ? 15 : 8;
  unsigned second = left + 6 + first_value + 2;
  if (left + space / 2 + 2 > second)
    second = left + space / 2 + 2 < left + 44 ? left + space / 2 + 2 : left + 44;
  snprintf(text, sizeof(text), "-");
  if (GPUINFO_DYNAMIC_FIELD_VALID(now, gpu_clock_speed)) {
    if (wide && GPUINFO_DYNAMIC_FIELD_VALID(now, gpu_clock_speed_max))
      snprintf(text, sizeof(text), "%u / %u MHz", now->gpu_clock_speed, now->gpu_clock_speed_max);
    else
      snprintf(text, sizeof(text), "%u MHz", now->gpu_clock_speed);
  }
  put_metric(canvas, row + 1, left, 5, first_value, "Clock", text, panel_text);
  snprintf(text, sizeof(text), "-");
  if (GPUINFO_DYNAMIC_FIELD_VALID(now, power_draw)) {
    if (wide && GPUINFO_DYNAMIC_FIELD_VALID(now, power_draw_max))
      snprintf(text, sizeof(text), "%.1f / %.0f W", now->power_draw / 1000., now->power_draw_max / 1000.);
    else if (now->power_draw < 1000)
      snprintf(text, sizeof(text), "%u mW", now->power_draw); // (an Adreno at rest takes a few)
    else
      snprintf(text, sizeof(text), "%.1f W", now->power_draw / 1000.);
  }
  put_metric(canvas, row + 2, left, 5, first_value, "Power", text, panel_text);
  snprintf(text, sizeof(text), "-");
  if (GPUINFO_DYNAMIC_FIELD_VALID(now, gpu_temp))
    snprintf(text, sizeof(text), "%d \xC2\xB0%c", in_unit(now->gpu_temp, fahrenheit), fahrenheit ? 'F' : 'C');
  // Near the temperature at which the device slows down, and from there on
  enum panel_style heat = panel_text;
  if (GPUINFO_DYNAMIC_FIELD_VALID(now, gpu_temp) && GPUINFO_STATIC_FIELD_VALID(fixed, temperature_slowdown_threshold))
    heat = now->gpu_temp >= fixed->temperature_slowdown_threshold        ? panel_high
           : now->gpu_temp + 10 >= fixed->temperature_slowdown_threshold ? panel_middle
                                                                         : panel_text;
  put_metric(canvas, row + 1, second, 4, 8, "Temp", text, heat);
  // Many laptops have no speed of the fan to give, and some no fan
  const bool turns = GPUINFO_DYNAMIC_FIELD_VALID(now, fan_rpm), fan = turns || GPUINFO_DYNAMIC_FIELD_VALID(now, fan_speed);
  if (fan) {
    snprintf(text, sizeof(text), turns ? "%u RPM" : "%u %%", turns ? now->fan_rpm : now->fan_speed);
    put_metric(canvas, row + 2, second, 4, 8, "Fan", text, panel_text);
  }
  if (!device_details(device, video))
    return;
  column = 2;
  if (now->engines_known) {
    const struct {
      const char *name;
      float load;
    } engines[] = {{"3D", now->engine_3d}, {"Compute", now->engine_compute}, {"Video", now->engine_video}};
    for (unsigned i = 0; i < ARRAY_SIZE(engines) && column + 14 < middle; ++i) {
      column += put_text(canvas, row + 3, column, 8, panel_faint, engines[i].name) + 1;
      format_percent(text, sizeof(text), engines[i].load);
      put_text(canvas, row + 3, column, 6, engines[i].load >= .05f ? load_style(engines[i].load) : panel_faint, text);
      column += 7;
    }
  } else if (video) {
    put_video(canvas, row + 3, column, room, video);
  }
  if (GPUINFO_DYNAMIC_FIELD_VALID(now, mem_clock_speed)) {
    snprintf(text, sizeof(text), "%u MHz", now->mem_clock_speed);
    put_metric(canvas, row + 3, left, 5, first_value, "Mem", text, panel_text);
  }
  // How much heat takes from its speed
  if (now->heat_limit > 0.f) {
    const bool slowed = now->heat_limit < 99.5f;
    snprintf(text, sizeof(text), slowed ? "to %.0f %%" : "no limit", now->heat_limit);
    put_metric(canvas, row + 3, second, 4, 8, "Heat", text, slowed ? panel_high : panel_text);
  }
}

static double host_memory_percent(const struct panel_host *host) {
  return host->memory_total ? 100. * (double)host->memory_used / (double)host->memory_total : -1.;
}

static void host_memory_text(const struct panel_host *host, char *text, size_t size) {
  format_share(text, size, host->memory_used, host->memory_total);
}

// The processors and the memory of the machine, in the columns of the devices: the bars can be compared
static void host_panel(struct panel_canvas *canvas, unsigned row, unsigned middle, const struct panels_view *view) {
  const struct panel_host *host = view->host;
  const unsigned left = middle + 2, end = canvas->width - 1;
  char text[96], of_gpus[32];
  double shared = 0.;
  struct gpu_info *device;
  list_for_each_entry(device, view->devices, list) {
    // What a GPU without memory of its own uses is in the machine's
    const struct gpuinfo_dynamic_info *now = &device->dynamic_info;
    if (device->static_info.integrated_graphics && GPUINFO_DYNAMIC_FIELD_VALID(now, used_memory))
      shared += (double)now->used_memory;
  }
  if (shared > (double)host->memory_used)
    shared = (double)host->memory_used;
  put_text(canvas, row, 2, 12, panel_strong, " Computer ");
  put_gauge(canvas, row + 1, 2, middle - 3, "CPU", panel_cpu, host->cpu, 0., "");
  host_memory_text(host, text, sizeof(text));
  put_gauge(canvas, row + 2, 2, middle - 3, "RAM", panel_memory, host_memory_percent(host),
            host->memory_total ? 100. * shared / (double)host->memory_total : 0., host->memory_total ? text : "");
  snprintf(text, sizeof(text), "-");
  if (host->power > 0.f)
    snprintf(text, sizeof(text), "%.1f W", host->power);
  put_metric(canvas, row + 1, left, 5, end - left >= 37 ? 15 : 8, "Power", text, panel_text);
  if (host->memory_total && host->memory_used <= host->memory_total) {
    unsigned column = left;
    if (shared > 0.) {
      format_bytes(of_gpus, sizeof(of_gpus), (unsigned long long)shared);
      column += put_text(canvas, row + 2, column, 4, panel_gpu_memory, "GPU ");
      column += put_text(canvas, row + 2, column, 10, panel_text, of_gpus) + 2;
      format_bytes(of_gpus, sizeof(of_gpus), host->memory_used - (unsigned long long)shared);
      column += put_text(canvas, row + 2, column, 5, panel_memory, "rest ");
      column += put_text(canvas, row + 2, column, 10, panel_text, of_gpus) + 2;
    }
    format_bytes(of_gpus, sizeof(of_gpus), host->memory_total - host->memory_used);
    if (column + 14 < end) {
      column += put_text(canvas, row + 2, column, 5, panel_faint, "free ");
      put_text(canvas, row + 2, column, 9, panel_text, of_gpus);
    }
  }
}

// What a graph shows, over its oldest end
static void put_caption(struct panel_canvas *canvas, unsigned row, unsigned column, unsigned room, const char *label, enum panel_style style,
                        double percent) {
  char text[64], load[16] = "-";
  if (percent >= 0.)
    format_percent(load, sizeof(load), percent);
  snprintf(text, sizeof(text), " %s  %s ", label, load);
  put_text(canvas, row, column, room, style, text);
}

// Each side: the load upwards, the memory downwards, the time between them
static void history_panel(struct panel_canvas *canvas, unsigned row, unsigned middle, unsigned height, const struct panels_view *view) {
  const struct panel_history *history = view->history;
  const unsigned end = canvas->width - 1, right = end - middle - 1;
  put_graph(canvas, row, 1, middle - 1, height, history, history->gpu, true, panel_low, false);
  put_graph(canvas, row + height + 1, 1, middle - 1, height, history, history->gpu_memory, false, panel_gpu_memory, true);
  put_graph(canvas, row, middle + 1, right, height, history, history->cpu, false, panel_cpu, false);
  put_graph(canvas, row + height + 1, middle + 1, right, height, history, history->memory, false, panel_memory, true);
  put_ticks(canvas, row + height, 1, middle, view->interval);
  put_ticks(canvas, row + height, middle + 1, end, view->interval);
  double percent = history_value(history, history->gpu, 0);
  put_caption(canvas, row, 1, middle - 1, "GPU", load_style(percent), percent);
  put_caption(canvas, row + 2 * height, 1, middle - 1, "MEM", panel_gpu_memory, history_value(history, history->gpu_memory, 0));
  put_caption(canvas, row, middle + 1, right, "CPU", panel_cpu, history_value(history, history->cpu, 0));
  put_caption(canvas, row + 2 * height, middle + 1, right, "RAM", panel_memory, history_value(history, history->memory, 0));
}

struct process_columns {
  unsigned device, pid, user, gpu, gpu_memory, cpu, memory, command; // where each ends (begins: user, command); 0: not shown
};

static struct process_columns process_columns(unsigned width, bool devices) {
  struct process_columns at = {0};
  unsigned column = 2;
  if (devices)
    at.device = column += 3, column += 1;
  at.pid = column += 7;
  at.user = column += 2;
  at.gpu = column += (width >= 100 ? 14 : 10) + 6;
  at.gpu_memory = column += 11;
  at.cpu = column += 7;
  if (width >= 80)
    at.memory = column += 11;
  at.command = column + 3;
  return at;
}

static void process_header(struct panel_canvas *canvas, unsigned row, const struct process_columns *at, enum panel_sort sort) {
  const struct {
    unsigned end;
    const char *name;
    int sort;
  } columns[] = {{at->device, "GPU", -1}, {at->pid, "PID", panel_sort_pid}, {at->gpu, "GPU", panel_sort_gpu}, {at->gpu_memory, "GPU MEM", panel_sort_gpu_memory},
                 {at->cpu, "CPU", panel_sort_cpu}, {at->memory, "RAM", panel_sort_memory}};
  for (unsigned i = 0; i < ARRAY_SIZE(columns); ++i) {
    if (!columns[i].end)
      continue;
    const bool by = columns[i].sort == (int)sort;
    put_text_right(canvas, row, columns[i].end, 10, by ? panel_strong : panel_faint, columns[i].name);
    if (by)
      put_glyph(canvas, row, columns[i].end, sort == panel_sort_pid ? 0x25B4 : 0x25BE, panel_strong);
  }
  put_text(canvas, row, at->user, 4, panel_faint, "USER");
  put_text(canvas, row, at->command, 7, panel_faint, "COMMAND");
}

static void process_row(struct panel_canvas *canvas, unsigned row, const struct process_columns *at, const struct panel_process *entry,
                        bool selected) {
  const struct gpu_process *process = entry->process;
  const unsigned end = canvas->width - 1;
  const bool busy = GPUINFO_PROCESS_FIELD_VALID(process, gpu_usage) && gpu_load(process) >= .05;
  const enum panel_style style = busy ? panel_text : panel_faint;
  char text[512];
  size_t program;

  if (at->device) {
    snprintf(text, sizeof(text), "%u", entry->device);
    put_text_right(canvas, row, at->device, 3, style, text);
  }
  snprintf(text, sizeof(text), "%lld", (long long)process->pid);
  put_text_right(canvas, row, at->pid, 7, style, text);
  put_text(canvas, row, at->user, at->gpu - 6 - at->user, style,
           GPUINFO_PROCESS_FIELD_VALID(process, user_name) && strcmp(process->user_name, "N/A") != 0 ? process->user_name : "-");
  snprintf(text, sizeof(text), "-");
  if (GPUINFO_PROCESS_FIELD_VALID(process, gpu_usage))
    format_percent(text, sizeof(text), gpu_load(process));
  put_text_right(canvas, row, at->gpu, 6, busy ? load_style(gpu_load(process)) : panel_faint, text);
  snprintf(text, sizeof(text), "-");
  if (GPUINFO_PROCESS_FIELD_VALID(process, gpu_memory_usage))
    format_bytes(text, sizeof(text), process->gpu_memory_usage);
  put_text_right(canvas, row, at->gpu_memory, 10, style, text);
  snprintf(text, sizeof(text), "-");
  if (GPUINFO_PROCESS_FIELD_VALID(process, cpu_usage))
    format_percent(text, sizeof(text), cpu_load(process));
  put_text_right(canvas, row, at->cpu, 6, style, text);
  if (at->memory) {
    snprintf(text, sizeof(text), "-");
    if (GPUINFO_PROCESS_FIELD_VALID(process, cpu_memory_res))
      format_bytes(text, sizeof(text), process->cpu_memory_res);
    put_text_right(canvas, row, at->memory, 10, style, text);
  }
  short_command(GPUINFO_PROCESS_FIELD_VALID(process, cmdline) ? process->cmdline : "-", text, sizeof(text), &program);
  // The program stands out from its arguments
  const char first_argument = text[program];
  text[program] = '\0';
  const unsigned room = end - 1 - at->command;
  const unsigned taken = put_text(canvas, row, at->command, room, busy ? panel_strong : panel_text, text);
  text[program] = first_argument;
  put_text(canvas, row, at->command + taken, room - taken, panel_faint, text + program);
  for (unsigned column = 1; selected && column < end; ++column) {
    struct panel_cell *cell = cell_at(canvas, row, column);
    if (cell)
      cell->selected = true;
  }
}

static void help_panel(struct panel_canvas *canvas, unsigned row, unsigned rows) {
  static const char *const lines[][2] = {{"Up, Down", "select a process; Page Up, Page Down, Home, End"},
                                         {"Esc", "select none, close this help"},
                                         {"s", "sort by the next column; S by the one before"},
                                         {"k", "end the selected process, after a question"},
                                         {"g", "graphs on and off"},
                                         {"+ -", "refresh more or less often"},
                                         {"q", "quit"},
                                         {"", "GPU and CPU of a process: 100 % is the whole GPU, and one processor"},
                                         {"", "adrenotop --classic: nvtop's own screen, with its settings"}};
  for (unsigned i = 0; i < ARRAY_SIZE(lines) && i < rows; ++i) {
    put_text(canvas, row + i, 4, 10, panel_key, lines[i][0]);
    put_text(canvas, row + i, 15, canvas->width - 17, panel_text, lines[i][1]);
  }
}

static void keys_row(struct panel_canvas *canvas, unsigned row, const struct panels_view *view) {
  static const char *const keys[][2] = {{"\xE2\x86\x91\xE2\x86\x93", "select"}, {"s", "sort"}, {"k", "end process"}, {"g", "graphs"}, {"h", "help"}, {"q", "quit"}};
  if (view->asked) {
    put_text(canvas, row, 2, canvas->width - 3, panel_middle, view->asked);
    return;
  }
  unsigned column = 2;
  for (unsigned i = 0; i < ARRAY_SIZE(keys); ++i) {
    column += put_text(canvas, row, column, 4, panel_key, keys[i][0]) + 1;
    column += put_text(canvas, row, column, 16, panel_faint, keys[i][1]) + 3;
  }
}

/* ---- the whole ---- */

void panels_free(struct panel_canvas *canvas) {
  free(canvas->cells);
  *canvas = (struct panel_canvas){0};
}

bool panels_compose(struct panel_canvas *canvas, struct panels_view *view, unsigned width, unsigned height, unsigned *page) {
  struct gpu_info *device;
  unsigned all_devices = 0, devices = 0, index = 0, device_rows = 0;

  // Rows: a title, those of the devices, of the computer, of the graphs, of the processes, the frame's last, the keys. In a small terminal
  // not all devices have room.
  const bool listed = view->processes != NULL || view->help;
  const unsigned around = 2 + (view->keys ? 1 : 0);
  list_for_each_entry(device, view->devices, list) {
    const unsigned rows = device_details(device, video_beside(view, all_devices)) ? 4 : 3;
    if (devices == all_devices && (!height || !devices || around + device_rows + rows + (listed ? 3 : 0) <= height)) {
      device_rows += rows;
      devices++;
    }
    all_devices++;
  }
  if (!devices)
    device_rows = 3;
  // At least five processes stay in view; where there are fewer than fit the graphs take the rows
  const unsigned least = listed ? 2 + 5 : 0, all = listed ? 2 + (view->help ? 9 : view->process_count < 5 ? 5 : view->process_count) : 0;
  unsigned fixed = around + device_rows;
  const unsigned host_rows = view->host && (!height || fixed + 3 + (listed ? 3 : 0) <= height) ? 3 : 0;
  fixed += host_rows;
  unsigned graph = 0;
  if (view->history && height >= fixed + 2 + least + 4) {
    const unsigned with_least = (height - fixed - 2 - least) / 2, with_all = height > fixed + 2 + all ? (height - fixed - 2 - all) / 2 : 0;
    const unsigned small = listed ? 2 + height / 12 : height, large = listed ? height / 5 : height;
    graph = with_least < small ? with_least : small;
    if (with_all > graph && large > graph)
      graph = with_all < large ? with_all : large;
  }
  const unsigned graph_rows = graph ? 2 * graph + 2 : 0;
  unsigned list_rows = 0;
  if (listed) {
    const unsigned wanted = view->help ? 9 : view->process_count ? view->process_count : 1;
    list_rows = wanted;
    if (height) {
      const unsigned taken = fixed + graph_rows + 2;
      list_rows = height > taken ? height - taken : 1;
    }
  }
  const unsigned rows = fixed + graph_rows + (listed ? 2 + list_rows : 0);

  *canvas = (struct panel_canvas){.width = width, .height = rows > height && height ? height : rows};
  canvas->cells = calloc((size_t)width * canvas->height, sizeof(*canvas->cells));
  if (!canvas->cells)
    return false;
  for (size_t i = 0; i < (size_t)width * canvas->height; ++i)
    canvas->cells[i].glyph = ' ';
  if (page)
    *page = view->help ? 0 : list_rows;

  const unsigned end = width - 1, middle = width / 2;
  char when[48];
  const struct tm *local = localtime(&view->now);
  if (!local || !strftime(when, sizeof(when), width >= 90 ? "%a %d %b %Y  %H:%M:%S" : "%H:%M:%S", local))
    when[0] = '\0';
  unsigned column = 2 + put_text(canvas, 0, 2, 12, panel_strong, "adrenotop");
  column += put_text(canvas, 0, column + 1, 12, panel_faint, NVTOP_VERSION_STRING) + 3;
  if (devices < all_devices)
    column += put_format(canvas, 0, column, 24, panel_middle, "%u of %u devices  ", devices, all_devices);
  if (view->host_name)
    put_text(canvas, 0, column, width - column - 28, panel_faint, view->host_name);
  put_text_right(canvas, 0, end - 1, 26, panel_faint, when);

  // The frame first: texts go over its lines
  const unsigned bottom = rows - 1 - (view->keys ? 1 : 0);
  const unsigned host_at = 1 + device_rows, graphs_at = host_at + host_rows, list_at = graphs_at + graph_rows;
  unsigned row = 1;
  draw_row(canvas, 1, 0, end);
  list_for_each_entry(device, view->devices, list) {
    if (index == devices)
      break;
    draw_row(canvas, row, 0, end);
    row += device_details(device, video_beside(view, index)) ? 4 : 3;
    index++;
  }
  if (host_rows)
    draw_row(canvas, host_at, 0, end);
  if (graph) {
    draw_row(canvas, graphs_at, 0, end);
    draw_row(canvas, graphs_at + 1 + graph, 0, end);
  }
  if (listed)
    draw_row(canvas, list_at, 0, end);
  draw_row(canvas, bottom, 0, end);
  draw_column(canvas, 0, 1, bottom);
  draw_column(canvas, end, 1, bottom);
  if (devices || host_rows || graph)
    draw_column(canvas, middle, devices ? 1 : host_at, list_at);

  row = 1;
  index = 0;
  list_for_each_entry(device, view->devices, list) {
    if (index == devices)
      break;
    const struct panel_video *video = video_beside(view, index);
    device_panel(canvas, row, middle, index++, device, video, view->fahrenheit);
    row += device_details(device, video) ? 4 : 3;
  }
  if (!devices)
    put_text(canvas, 2, 4, width - 6, panel_text, "No GPU to monitor");
  if (host_rows)
    host_panel(canvas, host_at, middle, view);
  if (graph)
    history_panel(canvas, graphs_at + 1, middle, graph, view);
  row = list_at;

  if (view->help) {
    put_text(canvas, row, 2, 6, panel_strong, " Keys ");
    help_panel(canvas, row + 1, list_rows + 1);
  } else if (listed) {
    const struct process_columns at = process_columns(width, all_devices > 1);
    column = 2 + put_text(canvas, row, 2, 12, panel_strong, " Processes ");
    put_format(canvas, row, column, 12, panel_faint, "%u ", view->process_count);
    process_header(canvas, row + 1, &at, view->sort);
    if (view->selected >= (int)view->process_count)
      view->selected = (int)view->process_count - 1;
    if (view->selected >= 0 && (unsigned)view->selected < view->first)
      view->first = (unsigned)view->selected;
    if (view->selected >= 0 && (unsigned)view->selected >= view->first + list_rows)
      view->first = (unsigned)view->selected + 1 - list_rows;
    if (view->first + list_rows > view->process_count)
      view->first = view->process_count > list_rows ? view->process_count - list_rows : 0;
    if (!view->process_count)
      put_text(canvas, row + 2, 4, width - 6, panel_faint, "No process uses the GPU, or this user may not see them");
    for (unsigned i = 0; i < list_rows && view->first + i < view->process_count; ++i)
      process_row(canvas, row + 2 + i, &at, &view->processes[view->first + i], (int)(view->first + i) == view->selected);
    if (view->process_count > list_rows) {
      char text[48];
      snprintf(text, sizeof(text), " %u to %u of %u ", view->first + 1, view->first + list_rows, view->process_count);
      put_text_right(canvas, bottom, end - 1, 40, panel_faint, text);
    }
  }
  if (view->keys)
    keys_row(canvas, rows - 1, view);
  return true;
}

/* ---- out ---- */

uint32_t panels_glyph(const struct panel_cell *cell, bool plain) {
  static const uint16_t frame[16] = {' ',    0x2502, 0x2502, 0x2502, 0x2500, 0x256F, 0x256E, 0x2524,
                                     0x2500, 0x2570, 0x256D, 0x251C, 0x2500, 0x2534, 0x252C, 0x253C};
  if (cell->arms) {
    if (!plain)
      return frame[cell->arms & 15];
    return (cell->arms & 3) == 0 ? '-' : (cell->arms & 12) == 0 ? '|' : '+';
  }
  const uint32_t glyph = cell->glyph;
  if (!plain || glyph < 0x7F)
    return glyph;
  if (glyph >= 0x2800 && glyph < 0x2900) {
    unsigned count = 0;
    for (unsigned bits = glyph & 0xFF; bits; bits &= bits - 1)
      count++;
    return count < 3 ? '.' : count < 6 ? ':' : '#';
  }
  switch (glyph) {
  case 0xB0:
    return ' ';
  case 0x2191:
    return '^';
  case 0x2193:
  case 0x25BE:
    return 'v';
  case 0x25B4:
    return '^';
  case 0x258F:
  case 0x258E:
  case 0x258D:
    return '-';
  default:
    return glyph > 0x2580 && glyph < 0x258D ? '#' : '?';
  }
}

void panels_output_add(struct panel_output *output, const char *text, size_t length) {
  if (output->length + length > output->room) {
    const size_t room = (output->length + length) * 2 + 4096;
    char *larger = output->room && !output->data ? NULL : realloc(output->data, room);
    if (!larger) {
      free(output->data);
      *output = (struct panel_output){.room = 1}; // nothing more is added
      return;
    }
    output->data = larger;
    output->room = room;
  }
  memcpy(output->data + output->length, text, length);
  output->length += length;
}

static void write_character(struct panel_output *output, uint32_t c) {
  char bytes[4];
  size_t length = 0;
  if (c < 0x80) {
    bytes[length++] = (char)c;
  } else {
    if (c < 0x800) {
      bytes[length++] = (char)(0xC0 | c >> 6);
    } else {
      if (c < 0x10000) {
        bytes[length++] = (char)(0xE0 | c >> 12);
      } else {
        bytes[length++] = (char)(0xF0 | c >> 18);
        bytes[length++] = (char)(0x80 | (c >> 12 & 0x3F));
      }
      bytes[length++] = (char)(0x80 | (c >> 6 & 0x3F));
    }
    bytes[length++] = (char)(0x80 | (c & 0x3F));
  }
  panels_output_add(output, bytes, length);
}

void panels_write_row(struct panel_output *output, const struct panel_canvas *canvas, unsigned row, enum panel_look look, bool plain) {
  static const char *const codes[2][panel_style_count] = {
      {[panel_text] = "0", [panel_strong] = "0;1", [panel_faint] = "0;2", [panel_low] = "0", [panel_middle] = "0", [panel_high] = "0;1",
       [panel_gpu_memory] = "0", [panel_cpu] = "0", [panel_memory] = "0", [panel_key] = "0;1"},
      {[panel_text] = "0", [panel_strong] = "0;1", [panel_faint] = "0;90", [panel_low] = "0;32", [panel_middle] = "0;33", [panel_high] = "0;31",
       [panel_gpu_memory] = "0;35", [panel_cpu] = "0;36", [panel_memory] = "0;34", [panel_key] = "0;1;36"}};
  const struct panel_cell *cells = &canvas->cells[row * canvas->width];
  unsigned end = canvas->width, style = panel_text;
  bool selected = false;
  while (end && !cells[end - 1].arms && !cells[end - 1].selected && cells[end - 1].glyph == ' ')
    end--;
  for (unsigned column = 0; column < end; ++column) {
    const uint32_t glyph = panels_glyph(&cells[column], plain);
    if (look != panel_look_text && ((glyph != ' ' && cells[column].style != style) || cells[column].selected != selected)) {
      style = cells[column].style;
      selected = cells[column].selected;
      char code[24];
      panels_output_add(output, code, (size_t)snprintf(code, sizeof(code), "\033[%s%sm", codes[look == panel_look_color][style], selected ? ";7" : ""));
    }
    if (glyph)
      write_character(output, glyph);
  }
  if (look != panel_look_text && (style != panel_text || selected))
    panels_output_add(output, "\033[0m", 4);
}

void panels_write(FILE *output, const struct panel_canvas *canvas, enum panel_look look, bool plain) {
  struct panel_output text = {0};
  for (unsigned row = 0; row < canvas->rows; ++row) {
    panels_write_row(&text, canvas, row, look, plain);
    panels_output_add(&text, "\n", 1);
  }
#ifdef _WIN32
  if (text.data && nvtop_windows_console_write(fileno(output), text.data, text.length))
    text.length = 0;
#endif
  if (text.data)
    fwrite(text.data, 1, text.length, output);
  free(text.data);
}

void panels_history_add(struct panel_history *history, float gpu, float gpu_memory, const struct panel_host *host) {
  history->gpu[history->next] = gpu;
  history->gpu_memory[history->next] = gpu_memory;
  history->cpu[history->next] = host ? host->cpu : -1.f;
  history->memory[history->next] = host ? (float)host_memory_percent(host) : -1.f;
  history->next = (history->next + 1) % panels_history_size;
  if (history->count < panels_history_size)
    history->count++;
}

void panels_devices_load(struct list_head *devices, float *gpu, float *gpu_memory) {
  struct gpu_info *device;
  double load = 0., used = 0., total = 0.;
  unsigned loads = 0;
  list_for_each_entry(device, devices, list) {
    const struct gpuinfo_dynamic_info *now = &device->dynamic_info;
    if (GPUINFO_DYNAMIC_FIELD_VALID(now, gpu_util_rate)) {
      load += device_load(now);
      loads++;
    }
    if (GPUINFO_DYNAMIC_FIELD_VALID(now, used_memory) && GPUINFO_DYNAMIC_FIELD_VALID(now, total_memory)) {
      used += (double)now->used_memory;
      total += (double)now->total_memory;
    }
  }
  *gpu = loads ? (float)(load / loads) : -1.f;
  *gpu_memory = total > 0. ? (float)(100. * used / total) : -1.f;
}
