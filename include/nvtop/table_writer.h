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

#ifndef NVTOP_TABLE_WRITER_H__
#define NVTOP_TABLE_WRITER_H__

#include "list.h"
#include "nvtop/interface_options.h"

#include <stdbool.h>
#include <stdio.h>
#include <time.h>

struct panel_host;

struct nvtop_table_options {
  bool fahrenheit;
  bool hide_processes;
  const nvtop_interface_option *process_filter;
  const struct panel_host *host; // NULL: not shown
  unsigned width;                // columns
  bool color, plain;             // with ANSI colours; in ASCII
};

// Writes the state of the devices once, for people, as the live view shows it:
// what a device does not report is "-". now is the time in its title.
void print_table(FILE *output, const char *host, time_t now, struct list_head *devices,
                 const struct nvtop_table_options *options);

#endif // NVTOP_TABLE_WRITER_H__
