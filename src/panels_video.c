// SPDX-License-Identifier: GPL-3.0-or-later
// The video unit of a Snapdragon (Iris) on Linux: whether it has power, and which programs have its decoder and its encoder open. Its driver
// counts no load. Only files of sysfs and /proc are read: opening the unit's own devices would switch it on.

#include "nvtop/panels.h"

#ifdef __linux__
#include "nvtop/extract_gpuinfo_common.h"

#include <ctype.h>
#include <dirent.h>
#include <fcntl.h>
#include <limits.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <unistd.h>

enum { decoder, encoder, port_count };

struct port {
  bool there;
  dev_t node;
  unsigned programs;
  char program[24]; // the first of them
};

static bool read_line(const char *directory, const char *name, char *text, size_t size) {
  char path[PATH_MAX];
  snprintf(path, sizeof(path), "/sys/class/video4linux/%s/%s", directory, name);
  FILE *file = fopen(path, "r");
  if (!file)
    return false;
  const bool good = fgets(text, (int)size, file) != NULL;
  fclose(file);
  if (good)
    text[strcspn(text, "\n")] = '\0';
  return good;
}

static enum panel_video_state find_ports(struct port *ports) {
  static const char *const names[port_count] = {"qcom-iris-decoder", "qcom-iris-encoder"};
  enum panel_video_state state = panel_video_unknown;
  DIR *class = opendir("/sys/class/video4linux");
  if (!class)
    return state;
  const struct dirent *entry;
  while ((entry = readdir(class))) {
    char text[64];
    unsigned major_number, minor_number;
    if (entry->d_name[0] == '.' || !read_line(entry->d_name, "name", text, sizeof(text)))
      continue;
    const int port = !strcmp(text, names[decoder]) ? decoder : !strcmp(text, names[encoder]) ? encoder : port_count;
    if (port == port_count)
      continue;
    if (read_line(entry->d_name, "dev", text, sizeof(text)) && sscanf(text, "%u:%u", &major_number, &minor_number) == 2) {
      ports[port].there = true;
      ports[port].node = makedev(major_number, minor_number);
    }
    // Both ports are of the same unit
    if (!read_line(entry->d_name, "device/power/runtime_status", text, sizeof(text)))
      continue;
    if (!strcmp(text, "suspended"))
      state = panel_video_off;
    else if (!strcmp(text, "active") || !strcmp(text, "resuming") || !strcmp(text, "suspending"))
      state = panel_video_on;
  }
  closedir(class);
  return state;
}

static void read_program(int process, char *name, size_t size) {
  char command[512];
  const int file = openat(process, "cmdline", O_RDONLY | O_CLOEXEC);
  const ssize_t length = file < 0 ? 0 : read(file, command, sizeof(command) - 1);
  if (file >= 0)
    close(file);
  command[length > 0 ? length : 0] = '\0'; // (what comes behind the first argument has a 0 before it)
  struct gpu_process program = {0};
  if (command[0])
    SET_GPUINFO_PROCESS(&program, cmdline, command);
  panels_program_name(&program, name, size);
}

static void look_at_process(int process, struct port *ports) {
  bool holds[port_count] = {false};
  const int directory = openat(process, "fd", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
  DIR *files = directory < 0 ? NULL : fdopendir(directory);
  if (!files) { // another user's, without root
    if (directory >= 0)
      close(directory);
    return;
  }
  const struct dirent *entry;
  while ((entry = readdir(files))) {
    struct stat file;
    if (!isdigit((unsigned char)entry->d_name[0]) || fstatat(directory, entry->d_name, &file, 0) || !S_ISCHR(file.st_mode))
      continue;
    for (unsigned i = 0; i < port_count; ++i)
      holds[i] = holds[i] || (ports[i].there && file.st_rdev == ports[i].node);
  }
  closedir(files);
  for (unsigned i = 0; i < port_count; ++i) {
    if (holds[i] && !ports[i].programs++)
      read_program(process, ports[i].program, sizeof(ports[i].program));
  }
}

static void write_programs(const struct port *port, char *text, size_t size) {
  text[0] = '\0';
  if (port->programs > 1)
    snprintf(text, size, "%s +%u", port->program, port->programs - 1);
  else if (port->programs)
    snprintf(text, size, "%s", port->program);
}

void panels_video_read(struct panel_video *video) {
  struct port ports[port_count] = {0};
  *video = (struct panel_video){.state = find_ports(ports)};
  if (video->state != panel_video_on)
    return;
  DIR *processes = opendir("/proc");
  if (!processes)
    return;
  const struct dirent *entry;
  while ((entry = readdir(processes))) {
    if (!isdigit((unsigned char)entry->d_name[0]))
      continue;
    const int process = openat(dirfd(processes), entry->d_name, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (process < 0)
      continue; // it ended
    look_at_process(process, ports);
    close(process);
  }
  closedir(processes);
  write_programs(&ports[decoder], video->decoding, sizeof(video->decoding));
  write_programs(&ports[encoder], video->encoding, sizeof(video->encoding));
}

#else

void panels_video_read(struct panel_video *video) { *video = (struct panel_video){0}; }
#endif
