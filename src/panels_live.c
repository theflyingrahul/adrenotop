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

/* ---- the terminal ---- */

#ifdef _WIN32
// ncurses has the console's old calls here: sixteen colours, and no way to leave the background as it is. The console takes the sequences of
// ANSI terminals since Windows 10; only the keys come from its own calls.
#include <windows.h>

static HANDLE console_in, console_out;
static DWORD mode_in, mode_out;
static enum panel_look look;

static bool terminal_begin(bool color) {
  console_in = GetStdHandle(STD_INPUT_HANDLE);
  console_out = GetStdHandle(STD_OUTPUT_HANDLE);
  if (!GetConsoleMode(console_in, &mode_in) || !GetConsoleMode(console_out, &mode_out) ||
      !SetConsoleMode(console_out, mode_out | ENABLE_PROCESSED_OUTPUT | ENABLE_VIRTUAL_TERMINAL_PROCESSING)) {
    fprintf(stderr, "adrenotop: the live view needs a console of Windows 10 or newer (-T prints a table)\n");
    return false;
  }
  // (without quick edit: a click would stop the output)
  (void)SetConsoleMode(console_in, ENABLE_PROCESSED_INPUT | ENABLE_WINDOW_INPUT | ENABLE_EXTENDED_FLAGS);
  look = color ? panel_look_color : panel_look_mono;
  (void)nvtop_windows_console_write(fileno(stdout), "\033[?1049h\033[?25l", 14);
  return true;
}

static void terminal_end(void) {
  (void)nvtop_windows_console_write(fileno(stdout), "\033[0m\033[?25h\033[?1049l", 18);
  (void)SetConsoleMode(console_out, mode_out);
  (void)SetConsoleMode(console_in, mode_in);
}

static void terminal_size(int *rows, int *columns) {
  CONSOLE_SCREEN_BUFFER_INFO info;
  *rows = 24;
  *columns = 80;
  if (GetConsoleScreenBufferInfo(console_out, &info)) {
    *rows = info.srWindow.Bottom - info.srWindow.Top + 1;
    *columns = info.srWindow.Right - info.srWindow.Left + 1;
  }
}

// What is on the screen: only rows that differ are sent
static struct panel_canvas on_screen;

static void terminal_write(const char *text, size_t length) { (void)nvtop_windows_console_write(fileno(stdout), text, length); }

static void terminal_show(const struct panel_canvas *canvas, bool plain) {
  struct panel_output text = {0};
  const bool same_size = on_screen.cells && on_screen.width == canvas->width && on_screen.height == canvas->height;
  const size_t row_bytes = canvas->width * sizeof(*canvas->cells);
  panels_output_add(&text, "\033[?2026h", 8); // all of it at once
  if (!same_size)
    panels_output_add(&text, "\033[0m\033[2J", 8);
  for (unsigned row = 0; row < canvas->height; ++row) {
    char place[16];
    if (same_size && !memcmp(&canvas->cells[row * canvas->width], &on_screen.cells[row * canvas->width], row_bytes))
      continue;
    panels_output_add(&text, place, (size_t)snprintf(place, sizeof(place), "\033[%u;1H", row + 1));
    panels_write_row(&text, canvas, row, look, plain);
    // Behind a full line the cursor is still on its last character: that one would be cleared
    const struct panel_cell *last = &canvas->cells[(row + 1) * canvas->width - 1];
    if (!last->arms && last->glyph == ' ' && !last->selected)
      panels_output_add(&text, "\033[K", 3);
  }
  panels_output_add(&text, "\033[?2026l", 8);
  if (text.data)
    terminal_write(text.data, text.length);
  free(text.data);
  if (!same_size) {
    panels_free(&on_screen);
    on_screen = (struct panel_canvas){.width = canvas->width, .height = canvas->height, .cells = malloc(row_bytes * canvas->height)};
  }
  if (on_screen.cells)
    memcpy(on_screen.cells, canvas->cells, row_bytes * canvas->height);
}

static void terminal_message(const char *first, const char *second) {
  char text[160];
  panels_free(&on_screen);
  terminal_write(text, (size_t)snprintf(text, sizeof(text), "\033[0m\033[2J\033[H%s\033[2;1H%s", first, second));
}

static int terminal_key(int milliseconds) {
  static const struct {
    WORD code;
    int key;
  } keys[] = {{VK_UP, KEY_UP}, {VK_DOWN, KEY_DOWN}, {VK_PRIOR, KEY_PPAGE}, {VK_NEXT, KEY_NPAGE}, {VK_HOME, KEY_HOME}, {VK_END, KEY_END},
              {VK_F1, KEY_F(1)}, {VK_F9, KEY_F(9)}, {VK_F10, KEY_F(10)}};
  const ULONGLONG end = GetTickCount64() + (ULONGLONG)milliseconds;
  while (!signal_exit) {
    const ULONGLONG now = GetTickCount64();
    INPUT_RECORD event;
    DWORD count;
    // (Ctrl+C comes on another thread: it is seen after a quarter of a second)
    const DWORD wait = now >= end ? 0 : end - now > 250 ? 250 : (DWORD)(end - now);
    if (WaitForSingleObject(console_in, wait) != WAIT_OBJECT_0) {
      if (now >= end)
        return ERR;
      continue;
    }
    if (!ReadConsoleInputW(console_in, &event, 1, &count) || !count)
      return ERR;
    if (event.EventType == WINDOW_BUFFER_SIZE_EVENT)
      return KEY_RESIZE;
    if (event.EventType != KEY_EVENT || !event.Event.KeyEvent.bKeyDown)
      continue;
    for (unsigned i = 0; i < sizeof(keys) / sizeof(keys[0]); ++i) {
      if (event.Event.KeyEvent.wVirtualKeyCode == keys[i].code)
        return keys[i].key;
    }
    if (event.Event.KeyEvent.uChar.UnicodeChar > 0 && event.Event.KeyEvent.uChar.UnicodeChar < 0x7F)
      return event.Event.KeyEvent.uChar.UnicodeChar;
  }
  return ERR;
}

static void terminal_follow_size(void) {}

#else

static attr_t attributes[panel_style_count];

static void set_up_colors(bool color) {
  static const struct {
    enum panel_style style;
    short foreground;
    attr_t with;
  } styles[] = {{panel_strong, -1, A_BOLD},           {panel_faint, 8, A_NORMAL},          {panel_low, COLOR_GREEN, A_NORMAL},
                {panel_middle, COLOR_YELLOW, A_NORMAL}, {panel_high, COLOR_RED, A_NORMAL},   {panel_gpu_memory, COLOR_MAGENTA, A_NORMAL},
                {panel_cpu, COLOR_CYAN, A_NORMAL},      {panel_memory, COLOR_BLUE, A_NORMAL}, {panel_key, COLOR_CYAN, A_BOLD}};
  color = color && has_colors() && start_color() == OK;
  // Without the terminal's own background there are still colours, on black
  const short background = color && use_default_colors() == OK ? -1 : COLOR_BLACK;
  for (unsigned i = 0; i < sizeof(styles) / sizeof(styles[0]); ++i) {
    attributes[styles[i].style] = styles[i].with;
    if (color && styles[i].foreground < COLORS && styles[i].foreground >= 0 &&
        init_pair((short)(i + 1), styles[i].foreground, background) == OK)
      attributes[styles[i].style] |= (attr_t)COLOR_PAIR(i + 1);
    else if (styles[i].style == panel_faint)
      attributes[panel_faint] = A_DIM;
  }
}

static bool terminal_begin(bool color) {
  initscr();
  set_up_colors(color);
  cbreak();
  noecho();
  keypad(stdscr, TRUE);
  curs_set(0);
  return true;
}

static void terminal_end(void) { endwin(); }

static void terminal_size(int *rows, int *columns) { getmaxyx(stdscr, *rows, *columns); }

static void terminal_show(const struct panel_canvas *canvas, bool plain) {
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
        if (glyph)
          text[length++] = (wchar_t)glyph;
      }
      attrset(attributes[style] | (selected ? A_REVERSE : 0));
      mvaddnwstr((int)row, (int)from, text, (int)length);
    }
  }
  attrset(A_NORMAL);
  refresh();
}

static void terminal_message(const char *first, const char *second) {
  erase();
  mvaddstr(0, 0, first);
  mvaddstr(1, 0, second);
  refresh();
}

static int terminal_key(int milliseconds) {
  timeout(milliseconds);
  return getch();
}

static void terminal_follow_size(void) {
  if (!signal_resize_win && !signal_cont_received)
    return;
  signal_resize_win = 0;
  signal_cont_received = 0;
  endwin();
  refresh();
  clear();
}
#endif

/* ---- the view ---- */

static int selected_index(const struct live *live, const struct panel_process *processes, unsigned count) {
  for (unsigned i = 0; live->has_selection && i < count; ++i) {
    if (processes[i].process->pid == live->selected)
      return (int)i;
  }
  return -1;
}

static void draw(struct live *live, const struct panel_process *processes, unsigned count) {
  int rows, columns;
  terminal_size(&rows, &columns);
  if (rows < panels_min_rows || columns < panels_min_width) {
    char first[48], second[48];
    snprintf(first, sizeof(first), "adrenotop needs %d columns", (int)panels_min_width);
    snprintf(second, sizeof(second), "and %d rows (q: quit)", (int)panels_min_rows);
    terminal_message(first, second);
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
    terminal_show(&canvas, live->plain);
    panels_free(&canvas);
  }
  live->first = view.first;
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
                       .host = {.cpu = -1.f, .power = -1.f},
                       .interval = cli->update_interval_set ? cli->update_interval : 1000,
                       .plain = !nvtop_locale_is_utf8() || nvtop_terminal_is_linux_console(),
                       .graphs = !cli->hide_plot};
  (void)panels_host_read(&live.host);

  if (!terminal_begin(!cli->no_color && !getenv("NO_COLOR"))) {
    gpuinfo_shutdown_info_extraction(&devices);
    return EXIT_FAILURE;
  }

  nvtop_time last, now;
  bool first = true;
  while (!signal_exit && !gpuinfo_exit_request()) {
    terminal_follow_size();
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
    const int key = terminal_key(pause > 1 ? pause : 1);
    if (key != ERR)
      take_key(&live, key, processes, count);
    free(processes);
  }
  terminal_end();
  gpuinfo_shutdown_info_extraction(&devices);
  if (gpuinfo_exit_request()) {
    fprintf(stderr, "%s\n", gpuinfo_exit_request());
    return EXIT_FAILURE;
  }
  return EXIT_SUCCESS;
}
