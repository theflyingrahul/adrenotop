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

// The modes that read the local devices: the interface, and the snapshots of
// -s and -l

#include "nvtop/extract_gpuinfo.h"
#include "nvtop/hostname.h"
#include "nvtop/interface.h"
#include "nvtop/interface_common.h"
#include "nvtop/interface_options.h"
#include "nvtop/json/nvtop_json.h"
#include "nvtop/nvtop_modes.h"
#include "nvtop/panels.h"
#include "nvtop/table_writer.h"
#include "nvtop/terminal.h"
#include "nvtop/time.h"

#include <fcntl.h>
#include <ncurses.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

#ifdef __linux__
#include <sys/resource.h>
#endif

static FILE *open_snapshot_output(void) {
  fflush(stdout);
  int fd = dup(STDOUT_FILENO);
  if (fd < 0)
    return NULL;
  FILE *output = fdopen(fd, "w");
  if (!output) {
    close(fd);
    return NULL;
  }
  // Keep diagnostics from SDKs on stderr, including logs from asynchronous
  // workers. Snapshot JSON uses the saved stream for the entire backend
  // lifetime; never switch stdout around individual queries or writes.
#ifndef _WIN32
  if (fcntl(fd, F_SETFD, FD_CLOEXEC) < 0) {
    fclose(output);
    return NULL;
  }
#endif
  if (dup2(STDERR_FILENO, STDOUT_FILENO) < 0) {
    fclose(output);
    return NULL;
  }
  return output;
}

static void close_snapshot_output(FILE *output) {
  if (!output)
    return;
  // Backends have stopped before restoring stdout. Flush any buffered SDK
  // diagnostics while their destination is still stderr.
  fflush(stdout);
  dup2(fileno(output), STDOUT_FILENO);
  fclose(output);
}

// Some backends keep many file descriptors open, e.g. Intel xe opens a perf
// counter per engine and per SR-IOV function, which can go past the usual soft
// limit of 1024. Raise the soft limit to the hard limit, which needs no
// privileges. On failure the limit is left as it was.
static void raise_open_files_limit(void) {
#ifdef __linux__
  struct rlimit limit;
  if (getrlimit(RLIMIT_NOFILE, &limit) == 0 && limit.rlim_cur < limit.rlim_max) {
    limit.rlim_cur = limit.rlim_max;
    (void)setrlimit(RLIMIT_NOFILE, &limit);
  }
#endif
}

// -T writes a table, -s one JSON text. -l writes a JSON text sequence (RFC 7464).
static void write_snapshot(FILE *output, const char *host, struct list_head *devices,
                           const struct nvtop_cli_options *cli) {
  if (cli->show_table) {
    struct panel_host host_load;
    const bool host_known = panels_host_read(&host_load);
    const int terminal = nvtop_terminal_columns(fileno(output));
    const struct nvtop_table_options options = {
        .fahrenheit = cli->use_fahrenheit,
        .hide_processes = cli->hide_processes,
        .process_filter = &cli->process_filter,
        .host = host_known ? &host_load : NULL,
        // Lines much longer than this are hard to follow
        .width = terminal <= 0 ? 100 : terminal > 120 ? 120 : (unsigned)terminal,
        .color = terminal > 0 && !cli->no_color && !getenv("NO_COLOR"),
        .plain = !nvtop_locale_is_utf8() || nvtop_terminal_is_linux_console()};
    print_table(output, host, time(NULL), devices, &options);
    return;
  }
  // As run_snapshot_mode waits between two snapshots of -l
  struct snapshot_time time =
      snapshot_time_now(cli->loop_snapshot ? (unsigned)(cli->update_interval_set ? cli->update_interval : 100) : 0);
  if (cli->loop_snapshot)
    print_snapshot_record(output, &time, host, devices, cli->hide_processes, &cli->process_filter);
  else
    print_snapshot(output, &time, host, devices, cli->hide_processes, &cli->process_filter);
}

// The table is for people, who want every value: the power and the clock of
// Apple GPUs take a second to measure
int run_table_mode(const struct nvtop_cli_options *cli) {
  struct nvtop_cli_options table = *cli;
  struct panel_host host;
  (void)panels_host_read(&host); // the load is that from here to the table
  if (!table.update_interval_set) {
    table.update_interval_set = true;
    table.update_interval = 1100;
  }
  return run_snapshot_mode(&table);
}

// Print the stats of the devices as JSON, once (-s) or at every interval (-l)
int run_snapshot_mode(const struct nvtop_cli_options *cli) {
  raise_open_files_limit();
  FILE *snapshot_output = open_snapshot_output();
  if (!snapshot_output) {
    perror("Cannot prepare snapshot output");
    return EXIT_FAILURE;
  }
  unsigned allDevCount = 0;
  LIST_HEAD(monitoredGpus);
  if (!gpuinfo_init_info_extraction(&allDevCount, &monitoredGpus)) {
    close_snapshot_output(snapshot_output);
    return EXIT_FAILURE;
  }
  if (allDevCount == 0) {
    // Keep the output valid JSON: a snapshot without devices
    write_snapshot(snapshot_output, local_hostname(), &monitoredGpus, cli);
    fprintf(stderr, "No GPU to monitor.\n");
    close_snapshot_output(snapshot_output);
    return EXIT_SUCCESS;
  }

  struct gpu_info *device;
  list_for_each_entry(device, &monitoredGpus, list) gpuinfo_set_device_monitored(device, true);
  gpuinfo_populate_static_infos(&monitoredGpus);

  // Always do a refresh followed by a short sleep to have valid cycle based
  // metrics
  gpuinfo_refresh_dynamic_info(&monitoredGpus);
  gpuinfo_refresh_processes(&monitoredGpus);
  gpuinfo_utilisation_rate(&monitoredGpus);
  // Default to 0.1 sec
  int update_interval = cli->update_interval_set ? cli->update_interval : 100;

  do {
#ifdef _WIN32
    nvtop_windows_sleep(update_interval);
#elif _POSIX_C_SOURCE >= 199309L
    struct timespec tv = {.tv_sec = update_interval / 1000, .tv_nsec = (update_interval % 1000) * 1000000};
    nanosleep(&tv, &tv);
#else
    int sec = update_interval / 1000;
    sleep(sec > 0 ? sec : 1);
#endif
    gpuinfo_refresh_dynamic_info(&monitoredGpus);
    if (gpuinfo_exit_request())
      break;
    gpuinfo_refresh_processes(&monitoredGpus);
    gpuinfo_utilisation_rate(&monitoredGpus);
    gpuinfo_fix_dynamic_info_from_process_info(&monitoredGpus);
    write_snapshot(snapshot_output, local_hostname(), &monitoredGpus, cli);
    // Deliver JSON to pipes before waiting for SDK workers during shutdown.
    fflush(snapshot_output);
  } while (cli->loop_snapshot && !signal_exit);

  gpuinfo_shutdown_info_extraction(&monitoredGpus);
  close_snapshot_output(snapshot_output);
  if (gpuinfo_exit_request()) {
    fprintf(stderr, "%s\n", gpuinfo_exit_request());
    return EXIT_FAILURE;
  }
  return EXIT_SUCCESS;
}

// The ncurses interface monitoring the local devices
int run_interactive_mode(const struct nvtop_cli_options *cli) {
  raise_open_files_limit();
  unsigned allDevCount = 0;
  LIST_HEAD(monitoredGpus);
  LIST_HEAD(nonMonitoredGpus);
  if (!gpuinfo_init_info_extraction(&allDevCount, &monitoredGpus))
    return EXIT_FAILURE;
  if (allDevCount == 0) {
    fprintf(stdout, "No GPU to monitor.\n");
    return EXIT_SUCCESS;
  }

  nvtop_interface_option allDevicesOptions;
  setup_interface_options(cli, allDevCount, &monitoredGpus, &allDevicesOptions);

  gpuinfo_populate_static_infos(&monitoredGpus);
  apply_system_memory_option(cli, allDevCount, &allDevicesOptions);
  interface_options_keep_command_line(allDevCount, &allDevicesOptions);
  unsigned numMonitoredGpus =
      interface_check_and_fix_monitored_gpus(allDevCount, &monitoredGpus, &nonMonitoredGpus, &allDevicesOptions);

  // Probe for NVLink and ECC support before layout computation
  nvtop_probe_nvlink_list(&monitoredGpus);
  nvtop_probe_ecc_list(&monitoredGpus);
  nvtop_probe_mem_temp_list(&monitoredGpus);

  struct nvtop_interface *interface =
      initialize_curses(allDevCount, numMonitoredGpus, interface_largest_gpu_name(&monitoredGpus), allDevicesOptions);
  timeout(interface_update_interval(interface));

  double time_slept = interface_update_interval(interface);
  while (!signal_exit) {
    handle_pending_resize(interface);
    interface_check_monitored_gpu_change(&interface, allDevCount, &numMonitoredGpus, &monitoredGpus, &nonMonitoredGpus);
    if (time_slept >= interface_update_interval(interface)) {
      gpuinfo_refresh_dynamic_info(&monitoredGpus);
      if (gpuinfo_exit_request())
        break;
      if (!interface_freeze_processes(interface)) {
        gpuinfo_refresh_processes(&monitoredGpus);
        gpuinfo_utilisation_rate(&monitoredGpus);
        gpuinfo_fix_dynamic_info_from_process_info(&monitoredGpus);
      } else {
        // Keep GPU allocations frozen with the kill menu's process list, while
        // still updating capacity from the current system memory availability.
        struct gpu_info *device;
        list_for_each_entry(device, &monitoredGpus, list) gpuinfo_fix_shared_memory_from_process_info(device);
      }
      save_current_data_to_ring(&monitoredGpus, interface);
      timeout(interface_update_interval(interface));
      time_slept = 0.;
    } else {
      int next_sleep = interface_update_interval(interface) - (int)time_slept;
      timeout(next_sleep);
    }
    draw_gpu_info_ncurses(numMonitoredGpus, &monitoredGpus, interface);

    nvtop_time time_before_sleep, time_after_sleep;
    nvtop_get_current_time(&time_before_sleep);
    int input_char = getch();
    nvtop_get_current_time(&time_after_sleep);
    time_slept += nvtop_difftime(time_before_sleep, time_after_sleep) * 1000;
    handle_input_key(input_char, interface);
  }

  clean_ncurses(interface, !gpuinfo_exit_request());
  gpuinfo_shutdown_info_extraction(&monitoredGpus);

  if (gpuinfo_exit_request()) {
    fprintf(stderr, "%s\n", gpuinfo_exit_request());
    return EXIT_FAILURE;
  }
  return EXIT_SUCCESS;
}
