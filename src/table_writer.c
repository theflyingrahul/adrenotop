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

// The table of -T: the panels of the live view once, without its history

#include "nvtop/table_writer.h"

#include "nvtop/panels.h"

#include <stdlib.h>

void print_table(FILE *output, const char *host, time_t now, struct list_head *devices,
                 const struct nvtop_table_options *options) {
  unsigned count = 0;
  struct panel_process *processes = options->hide_processes || list_empty(devices)
                                        ? NULL
                                        : panels_processes(devices, options->process_filter, panel_sort_gpu, &count);
  struct panels_view view = {.host_name = host,
                             .now = now,
                             .devices = devices,
                             .fahrenheit = options->fahrenheit,
                             .host = options->host,
                             .processes = processes,
                             .process_count = count,
                             .selected = -1};
  const unsigned width = options->width < panels_min_width ? panels_min_width : options->width;
  struct panel_canvas canvas;
  if (panels_compose(&canvas, &view, width, 0, NULL)) {
    panels_write(output, &canvas, options->color ? panel_look_color : panel_look_text, options->plain);
    panels_free(&canvas);
  } else {
    fprintf(output, "Not enough memory\n");
  }
  free(processes);
}
