// SPDX-License-Identifier: GPL-3.0-or-later
// The live view: refreshes the devices, shows the panels of panels.c with ncurses and takes the keys

#ifndef NCURSES_WIDECHAR
#define NCURSES_WIDECHAR 1 // mvaddnwstr()
#endif
#ifndef _XOPEN_SOURCE_EXTENDED
#define _XOPEN_SOURCE_EXTENDED 1
#endif

#include "nvtop/hostname.h"
#include "nvtop/nvtop_modes.h"
#include "nvtop/panels.h"
#include "nvtop/terminal.h"
#include "nvtop/time.h"

#include <ncurses.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <wchar.h>

#ifndef SIGKILL
#define SIGKILL 9 // (Windows: ends the program in any case)
#endif

struct live {
  const struct nvtop_cli_options *cli;
  struct list_head *devices;
  struct panel_host host;
  struct panel_history history;
  enum panel_sort sort;
  int interval; // milliseconds
  bool plain, graphs, help;
  // The selected process is known by its number: its place in the list changes
  bool has_selection;
  pid_t selected;
  unsigned first, page;
  bool asking;
  char question[160];
};

static attr_t attributes[panel_style_count];

static void set_up_colors(bool color) {
  static const struct {
    enum panel_style style;
    short foreground;
    attr_t with;
  } styles[] = {{panel_strong, -1, A_BOLD},           {panel_faint, 8, A_NORMAL},          {panel_low, COLOR_GREEN, A_NORMAL},
                {panel_middle, COLOR_YELLOW, A_NORMAL}, {panel_high, COLOR_RED, A_NORMAL},   {panel_gpu_memory, COLOR_MAGENTA, A_NORMAL},
                {panel_cpu, COLOR_CYAN, A_NORMAL},      {panel_memory, COLOR_BLUE, A_NORMAL}, {panel_key, COLOR_CYAN, A_BOLD}};
  color = color && has_colors() && start_color() == OK && use_default_colors() == OK;
  for (unsigned i = 0; i < sizeof(styles) / sizeof(styles[0]); ++i) {
    attributes[styles[i].style] = styles[i].with;
    if (color && styles[i].foreground < COLORS && styles[i].foreground >= 0 && init_pair((short)(i + 1), styles[i].foreground, -1) == OK)
      attributes[styles[i].style] |= (attr_t)COLOR_PAIR(i + 1);
    else if (styles[i].style == panel_faint)
      attributes[panel_faint] = A_DIM;
  }
}

static void show(const struct panel_canvas *canvas, bool plain) {
  for (unsigned row = 0; row < canvas->height; ++row) {
    const struct panel_cell *cells = &canvas->cells[row * canvas->width];
    move((int)row, 0);
    clrtoeol();
    for (unsigned column = 0; column < canvas->width;) {
      wchar_t text[256];
      unsigned length = 0;
      const unsigned from = column;
      const unsigned char style = cells[column].style;
      const bool selected = cells[column].selected;
      for (; column < canvas->width && length + 3 < sizeof(text) / sizeof(text[0]) && cells[column].style == style &&
             cells[column].selected == selected;
           ++column) {
        const uint32_t glyph = panels_glyph(&cells[column], plain);
#ifdef _WIN32
        if (glyph > 0xFFFF) {
          text[length++] = (wchar_t)(0xD7C0 + (glyph >> 10));
          text[length++] = (wchar_t)(0xDC00 | (glyph & 0x3FF));
          continue;
        }
#endif
        if (glyph)
          text[length++] = (wchar_t)glyph;
      }
      attrset(attributes[style] | (selected ? A_REVERSE : 0));
      mvaddnwstr((int)row, (int)from, text, (int)length);
    }
  }
  attrset(A_NORMAL);
}

static int selected_index(const struct live *live, const struct panel_process *processes, unsigned count) {
  for (unsigned i = 0; live->has_selection && i < count; ++i) {
    if (processes[i].process->pid == live->selected)
      return (int)i;
  }
  return -1;
}

static void draw(struct live *live, const struct panel_process *processes, unsigned count) {
  int rows, columns;
  getmaxyx(stdscr, rows, columns);
  if (rows < panels_min_rows || columns < panels_min_width) {
    erase();
    mvprintw(0, 0, "adrenotop needs %d columns", (int)panels_min_width);
    mvprintw(1, 0, "and %d rows (q: quit)", (int)panels_min_rows);
    refresh();
    return;
  }
  struct panels_view view = {.host_name = local_hostname(),
                             .now = time(NULL),
                             .devices = live->devices,
                             .fahrenheit = live->cli->use_fahrenheit,
                             .host = &live->host,
                             .history = live->graphs ? &live->history : NULL,
                             .interval = (unsigned)live->interval,
                             .processes = processes,
                             .process_count = count,
                             .sort = live->sort,
                             .selected = selected_index(live, processes, count),
                             .first = live->first,
                             .keys = true,
                             .help = live->help,
                             .asked = live->asking ? live->question : NULL};
  struct panel_canvas canvas;
  if (panels_compose(&canvas, &view, (unsigned)columns, (unsigned)rows, &live->page)) {
    show(&canvas, live->plain);
    panels_free(&canvas);
  }
  live->first = view.first;
  refresh();
}

static void select_index(struct live *live, const struct panel_process *processes, unsigned count, long index) {
  live->has_selection = count != 0;
  if (count)
    live->selected = processes[index < 0 ? 0 : index >= (long)count ? count - 1 : (unsigned long)index].process->pid;
}

static void ask(struct live *live, const struct panel_process *processes, unsigned count) {
  const int index = selected_index(live, processes, count);
  char name[60];
  if (index < 0)
    return;
  panels_program_name(processes[index].process, name, sizeof(name));
#ifdef _WIN32
  snprintf(live->question, sizeof(live->question), "End %s (%lld)?  y: yes, what it has not saved is lost   any other key: no", name,
           (long long)live->selected);
#else
  snprintf(live->question, sizeof(live->question), "End %s (%lld)?  y: yes   9: by force   any other key: no", name, (long long)live->selected);
#endif
  live->asking = true;
}

static void take_key(struct live *live, int key, const struct panel_process *processes, unsigned count) {
  if (live->asking) {
    if (key == ERR || key == KEY_RESIZE)
      return;
    live->asking = false;
    // Only a process that is still in the list: its number can be another program's by now
    if ((key == 'y' || key == 'Y' || key == '9') && live->selected > 0 && selected_index(live, processes, count) >= 0)
      (void)kill(live->selected, key == '9' ? SIGKILL : SIGTERM);
    return;
  }
  const int index = selected_index(live, processes, count);
  switch (key) {
  case 'q':
  case 'Q':
  case KEY_F(10):
    signal_exit = 1;
    break;
  case 27:
    if (!live->help && !live->has_selection)
      signal_exit = 1;
    if (!live->help)
      live->has_selection = false;
    live->help = false;
    break;
  case 'h':
  case '?':
  case KEY_F(1):
    live->help = !live->help;
    break;
  case 'g':
    live->graphs = !live->graphs;
    break;
  case 's':
  case '>':
    live->sort = (live->sort + 1) % panel_sort_count;
    break;
  case 'S':
  case '<':
    live->sort = (live->sort + panel_sort_count - 1) % panel_sort_count;
    break;
  case '+':
    live->interval = live->interval > 500 ? live->interval / 2 : 250;
    live->history = (struct panel_history){0}; // its values would stand at wrong times
    break;
  case '-':
    live->interval = live->interval < 5000 ? live->interval * 2 : 10000;
    live->history = (struct panel_history){0};
    break;
  case 'k':
  case KEY_F(9):
    ask(live, processes, count);
    break;
  case KEY_UP:
    select_index(live, processes, count, index < 0 ? (long)live->first : index - 1);
    break;
  case KEY_DOWN:
    select_index(live, processes, count, index < 0 ? (long)live->first : index + 1);
    break;
  case KEY_PPAGE:
    select_index(live, processes, count, (index < 0 ? 0 : index) - (long)live->page);
    break;
  case KEY_NPAGE:
    select_index(live, processes, count, (index < 0 ? 0 : index) + (long)live->page);
    break;
  case KEY_HOME:
    select_index(live, processes, count, 0);
    break;
  case KEY_END:
    select_index(live, processes, count, (long)count - 1);
    break;
  default:
    break;
  }
}

static void look_at_devices(struct live *live) {
  float gpu, gpu_memory;
  gpuinfo_refresh_dynamic_info(live->devices);
  gpuinfo_refresh_processes(live->devices);
  gpuinfo_utilisation_rate(live->devices);
  gpuinfo_fix_dynamic_info_from_process_info(live->devices);
  (void)panels_host_read(&live->host);
  panels_devices_load(live->devices, &gpu, &gpu_memory);
  panels_history_add(&live->history, gpu, gpu_memory, &live->host);
}

static void follow_size(void) {
#ifdef _WIN32
  if (nvtop_windows_console_resized())
    signal_resize_win = 1;
#endif
  if (!signal_resize_win && !signal_cont_received)
    return;
  signal_resize_win = 0;
  signal_cont_received = 0;
  endwin();
  refresh();
  clear();
}

int run_panels_mode(const struct nvtop_cli_options *cli) {
  static struct live live; // (the history is large for a stack)
  unsigned device_count = 0;
  LIST_HEAD(devices);
  if (!gpuinfo_init_info_extraction(&device_count, &devices))
    return EXIT_FAILURE;
  if (!device_count) {
    printf("No GPU to monitor.\n");
    return EXIT_SUCCESS;
  }
  struct gpu_info *device;
  list_for_each_entry(device, &devices, list) gpuinfo_set_device_monitored(device, true);
  gpuinfo_populate_static_infos(&devices);
  live = (struct live){.cli = cli,
                       .devices = &devices,
                       .host = {.cpu = -1.f},
                       .interval = cli->update_interval_set ? cli->update_interval : 1000,
                       .plain = !nvtop_locale_is_utf8() || nvtop_terminal_is_linux_console(),
                       .graphs = !cli->hide_plot};
  (void)panels_host_read(&live.host);

  initscr();
  set_up_colors(!cli->no_color && !getenv("NO_COLOR"));
  cbreak();
  noecho();
  keypad(stdscr, TRUE);
  curs_set(0);

  nvtop_time last, now;
  bool first = true;
  while (!signal_exit && !gpuinfo_exit_request()) {
    follow_size();
    nvtop_get_current_time(&now);
    double waited = first ? 0. : nvtop_difftime(last, now) * 1000.;
    // A load is that between two looks: the second one comes soon
    const int interval = live.history.count < 2 && live.interval > 250 ? 250 : live.interval;
    if (first || waited >= interval) {
      look_at_devices(&live);
      nvtop_get_current_time(&last);
      waited = 0.;
      first = false;
    }
    unsigned count = 0;
    struct panel_process *processes =
        cli->hide_processes ? NULL : panels_processes(&devices, &cli->process_filter, live.sort, &count);
    draw(&live, processes, count);
    const int pause = (live.history.count < 2 && live.interval > 250 ? 250 : live.interval) - (int)waited;
    timeout(pause > 1 ? pause : 1);
    const int key = getch();
    if (key != ERR)
      take_key(&live, key, processes, count);
    free(processes);
  }
  endwin();
  gpuinfo_shutdown_info_extraction(&devices);
  if (gpuinfo_exit_request()) {
    fprintf(stderr, "%s\n", gpuinfo_exit_request());
    return EXIT_FAILURE;
  }
  return EXIT_SUCCESS;
}
