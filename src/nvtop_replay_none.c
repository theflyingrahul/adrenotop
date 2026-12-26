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

// Where the replay mode is not available

#include "nvtop/nvtop_modes.h"

#include <stdio.h>
#include <stdlib.h>

int run_replay_mode(const struct nvtop_cli_options *cli) {
  (void)cli;
  fprintf(stderr, "adrenotop: --replay is not available on this system\n");
  return EXIT_FAILURE;
}
