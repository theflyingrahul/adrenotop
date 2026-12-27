// SPDX-License-Identifier: GPL-3.0-or-later
// The screen of adrenotop: the devices, their history and the processes as panels of one frame. It is composed here, into a canvas of cells,
// for the live view (panels_live.c) and for the table of -T (table_writer.c) alike. The arrangement is that of nvitop's main screen.

#ifndef NVTOP_PANELS_H__
#define NVTOP_PANELS_H__

#include "list.h"
#include "nvtop/extract_gpuinfo.h"
#include "nvtop/interface_options.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <time.h>

enum { panels_min_width = 66, panels_min_rows = 14, panels_history_size = 1024 };

enum panel_style {
  panel_text,
  panel_strong,
  panel_faint, // frames, labels, what is not known
  panel_low,   // a load, by how high it is
  panel_middle,
  panel_high,
  panel_gpu_memory,
  panel_cpu,
  panel_memory,
  panel_key,
  panel_style_count
};

struct panel_cell {
  uint32_t glyph;      // 0: the second column of the wide character before
  unsigned char arms;  // of a frame: which neighbours it reaches; the glyph is made of them
  unsigned char style; // enum panel_style
  bool selected;
};

struct panel_canvas {
  unsigned width, height;
  unsigned rows; // the ones in use
  struct panel_cell *cells;
};

// Percentages, the newest last; below 0: not known
struct panel_history {
  float gpu[panels_history_size], gpu_memory[panels_history_size], cpu[panels_history_size], memory[panels_history_size];
  unsigned count, next;
};

// The video unit beside the GPU, where the system has it as a device of its own (Linux)
enum panel_video_state { panel_video_unknown, panel_video_off, panel_video_on };
struct panel_video {
  enum panel_video_state state;
  char decoding[40], encoding[40]; // the programs that have it open, as "mpv" or "mpv +1"; empty: none that this user may see
};

struct panel_host {
  float cpu; // percent, below 0: not known
  unsigned long long memory_used, memory_total;
  float power; // watts that the whole machine takes, below 0: not known
  struct panel_video video;
};

enum panel_sort { panel_sort_gpu, panel_sort_gpu_memory, panel_sort_cpu, panel_sort_memory, panel_sort_pid, panel_sort_count };

struct panel_process {
  unsigned device;
  const struct gpu_process *process;
};

struct panels_view {
  const char *host_name;
  time_t now;
  struct list_head *devices;
  bool fahrenheit;
  const struct panel_host *host;          // NULL: none
  const struct panel_history *history;    // NULL: no graphs
  unsigned interval;                      // milliseconds between two values of the history
  const struct panel_process *processes;  // panels_processes(); NULL: no panel of them
  unsigned process_count;
  enum panel_sort sort;
  int selected;      // index in processes, below 0: none
  unsigned first;    // the first process in view
  bool keys;         // a last line with the keys
  bool help;         // the help in place of the processes
  const char *asked; // a question in place of the keys
};

// The processes that the filter lets through, sorted; free() it. NULL: no memory
struct panel_process *panels_processes(struct list_head *devices, const nvtop_interface_option *filter, enum panel_sort sort,
                                       unsigned *count);

// Composes the view: at most height rows, or as many as it takes with 0. The canvas is given back with panels_free(). false: no memory.
// view->first is moved so that the selected process is in view; *page is how many processes there is room for.
bool panels_compose(struct panel_canvas *canvas, struct panels_view *view, unsigned width, unsigned height, unsigned *page);
void panels_free(struct panel_canvas *canvas);

// The character of a cell; plain: in ASCII
uint32_t panels_glyph(const struct panel_cell *cell, bool plain);

// Text alone; with bold, faint and reversed; with colours as well, of ANSI terminals
enum panel_look { panel_look_text, panel_look_mono, panel_look_color };

// Writes the canvas as lines of text; one row of it, without the end of the line
void panels_write(FILE *output, const struct panel_canvas *canvas, enum panel_look look, bool plain);

// Text that grows; data is NULL once there was no memory for it
struct panel_output {
  char *data;
  size_t length, room;
};
void panels_output_add(struct panel_output *output, const char *text, size_t length);
void panels_write_row(struct panel_output *output, const struct panel_canvas *canvas, unsigned row, enum panel_look look, bool plain);

void panels_history_add(struct panel_history *history, float gpu, float gpu_memory, const struct panel_host *host);
// The load and the memory of the devices together, in percent, for the history
void panels_devices_load(struct list_head *devices, float *gpu, float *gpu_memory);

// panels_host.c: false if nothing is known. The load is that since the last call.
bool panels_host_read(struct panel_host *host);
// panels_video.c, called by it
void panels_video_read(struct panel_video *video);

// The program of a process without its directories, for a question about it
void panels_program_name(const struct gpu_process *process, char *name, size_t size);

#endif // NVTOP_PANELS_H__
