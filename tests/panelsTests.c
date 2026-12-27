// The table of -T: what is not known, what does not fit, and the order

// The composed screen at every size: nothing outside of it, lines of the frame that meet, the values where they belong

#include "nvtop/panels.h"

#include "nvtop/common.h"
#include "nvtop/interface_common.h"
#include "nvtop/table_writer.h"

#include <locale.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned checks, failures;

static void check(bool good, const char *what, const char *text) {
  checks++;
  if (!good && failures++ < 8)
    printf("FAILED: %s\n%s\n", what, text);
}

static struct gpu_vendor vendor = {.name = "made up"};
enum { most_devices = 4, most_processes = 40 };
static struct gpu_info devices_of[most_devices];
static struct gpu_process processes_of[most_devices][most_processes];

// What a device knows is a part of the bits in `known`
static void make_devices(struct list_head *devices, unsigned count, unsigned processes, unsigned known) {
  static const char *const names[] = {"Qualcomm(R) Adreno(TM) X2-85 GPU", "a", "\xE5\x9B\xBE\xE5\xBD\xA2 GPU of a very long name that goes on and on and on and on and on", ""};
  static const char *const commands[] = {"/usr/bin/firefox -contentproc", "\"C:\\Program Files\\A b\\c.exe\" --flag C:\\x", "WindowServer", "\xE4\xB8\xAD\xE6\x96\x87\xE7\xA8\x8B\xE5\xBA\x8F x",
                                         "/bin/caf\xC3\xA9 \xFF\x01 a very long command line that goes on and on and on past the end of every line that there is"};
  static char *const users[] = {"login", "N/A", "somebody_with_a_long_name"};
  INIT_LIST_HEAD(devices);
  for (unsigned d = 0; d < count; ++d) {
    struct gpu_info *device = &devices_of[d];
    memset(device, 0, sizeof(*device));
    memset(processes_of[d], 0, sizeof(processes_of[d]));
    device->vendor = &vendor;
    if (d & 1)
      snprintf(device->pdev, sizeof(device->pdev), "0000:0%u:00.0", d % 10);
    snprintf(device->static_info.device_name, sizeof(device->static_info.device_name), "%s", names[d]);
    SET_VALID(gpuinfo_device_name_valid, device->static_info.valid);
#define KNOWN(bit, ...) do { if (known >> (bit) & 1) SET_GPUINFO_DYNAMIC(&device->dynamic_info, __VA_ARGS__); } while (0)
    KNOWN(0, gpu_util_rate, 100 / (d + 1));
    KNOWN(1, gpu_clock_speed, 1700);
    KNOWN(2, gpu_clock_speed_max, 1700);
    KNOWN(3, gpu_temp, 104);
    KNOWN(4, power_draw, 123456);
    KNOWN(5, power_draw_max, 300000);
    KNOWN(6, used_memory, 1023ull << 20);
    KNOWN(7, total_memory, 128ull << 30);
    KNOWN(8, fan_rpm, 2900);
    KNOWN(4, mem_clock_speed, 1600);
    device->dynamic_info.engines_known = known >> 5 & 1;
    device->dynamic_info.engine_3d = 33.3f;
    device->dynamic_info.heat_limit = known >> 3 & 1 ? 60.f : 0.f;
    device->static_info.integrated_graphics = d == 0;
    device->processes = processes_of[d];
    device->processes_count = processes;
    for (unsigned p = 0; p < processes; ++p) {
      struct gpu_process *process = &processes_of[d][p];
      process->pid = (pid_t)(1000 * (d + 1) + p);
      SET_GPUINFO_PROCESS(process, cmdline, (char *)commands[p % 5]);
      SET_GPUINFO_PROCESS(process, user_name, users[p % 3]);
      if (p % 4) {
        SET_GPUINFO_PROCESS(process, gpu_usage, p % 4 == 1 ? 0 : 100 - p);
        SET_GPUINFO_PROCESS(process, gpu_memory_usage, (unsigned long long)p << 28);
        SET_GPUINFO_PROCESS(process, cpu_usage, p * 40);
        SET_GPUINFO_PROCESS(process, cpu_memory_res, (unsigned long)p << 22);
      }
    }
    list_add_tail(&device->list, devices);
  }
}

static char *text_of(const struct panel_canvas *canvas, bool color, bool plain) {
  char *text = NULL;
  size_t size;
  FILE *output = open_memstream(&text, &size);
  panels_write(output, canvas, color ? panel_look_color : panel_look_text, plain);
  fclose(output);
  return text;
}

static bool is_frame(const struct panel_canvas *canvas, unsigned row, unsigned column) {
  return canvas->cells[row * canvas->width + column].arms != 0;
}

// Every line of the frame goes on in the next cell, or a text lies over it; the outer lines are whole
static void check_frame(const struct panel_canvas *canvas, unsigned bottom, const char *what) {
  char *text = text_of(canvas, false, false);
  bool meets = true, outer = true, wide = true;
  for (unsigned row = 0; row < canvas->rows; ++row) {
    for (unsigned column = 0; column < canvas->width; ++column) {
      const struct panel_cell *cell = &canvas->cells[row * canvas->width + column];
      const unsigned char arms = cell->arms;
      if (arms & 8 && column + 1 < canvas->width && is_frame(canvas, row, column + 1) && !(cell[1].arms & 4))
        meets = false;
      if (arms & 2 && row + 1 < canvas->rows && is_frame(canvas, row + 1, column) && !(cell[canvas->width].arms & 1))
        meets = false;
      if ((arms & 8 && column + 1 >= canvas->width) || (arms & 4 && !column) || (arms & 2 && row + 1 >= canvas->rows) || (arms & 1 && !row))
        meets = false;
      // A character of the graphs or a letter beside the outer lines is fine, one in their place is not
      if (!cell->glyph && !arms && (!column || !cell[-1].glyph))
        wide = false; // the second half of no character
    }
    if (row >= 1 && row <= bottom && (!is_frame(canvas, row, 0) || !is_frame(canvas, row, canvas->width - 1)))
      outer = false;
  }
  check(meets, what, text);
  check(outer, "the frame is whole", text);
  check(wide, "halves of wide characters", text);
  free(text);
}

static void check_sizes(void) {
  static struct panel_history history;
  static struct panel_host host = {.cpu = 37.f, .memory_used = 14ull << 30, .memory_total = 32ull << 30};
  for (unsigned i = 0; i < 700; ++i)
    panels_history_add(&history, (float)(i * 7 % 101), i % 5 ? (float)(i % 100) : -1.f, &host);
  static const unsigned widths[] = {66, 67, 79, 80, 81, 91, 92, 99, 100, 101, 120, 133, 200, 317};
  for (unsigned devices_count = 0; devices_count <= most_devices; ++devices_count) {
    for (unsigned processes = 0; processes <= most_processes; processes = processes ? processes * 3 + 4 : 1) {
      LIST_HEAD(devices);
      make_devices(&devices, devices_count, processes, 0x1FF >> (processes % 9));
      for (unsigned w = 0; w < sizeof(widths) / sizeof(widths[0]); ++w) {
        for (unsigned height = 0; height <= 90; height = height ? height + 1 : panels_min_rows) {
          for (unsigned variant = 0; variant < 4; ++variant) {
            unsigned count, page = 0;
            host.video = (struct panel_video){.state = (enum panel_video_state)((height + w) % 3)};
            if (height & 4)
              snprintf(host.video.decoding, sizeof(host.video.decoding), "%s", height & 1 ? "\xE5\x9B\xBE\xE5\xBD\xA2\xE5\x9B\xBE\xE5\xBD\xA2 with a long name +12" : "mpv");
            if (height & 8)
              snprintf(host.video.encoding, sizeof(host.video.encoding), "%s", height & 2 ? "another program with a name +3" : "ffmpeg");
            struct panel_process *list = panels_processes(&devices, NULL, (enum panel_sort)(height % panel_sort_count), &count);
            struct panels_view view = {.host_name = "a-host", .devices = &devices, .host = variant == 3 ? NULL : &host, .history = variant && height ? &history : NULL,
                                       .interval = 1000, .processes = list, .process_count = count, .selected = variant == 1 ? (int)(height * 3) : -1,
                                       .keys = height != 0, .help = variant == 2, .first = variant == 3 ? 1000 : 0};
            struct panel_canvas canvas;
            check(panels_compose(&canvas, &view, widths[w], height, &page), "composed", "");
            check(!height || canvas.rows <= height, "not higher than the terminal", "");
            check_frame(&canvas, canvas.rows - 1 - (height != 0), "the lines of the frame meet");
            if (view.selected >= 0 && page)
              check((unsigned)view.selected >= view.first && (unsigned)view.selected < view.first + page, "the selected process is in view", "");
            if (count > page && page && height)
              check(view.first + page <= count, "no empty rows below", "");
            panels_free(&canvas);
            free(list);
          }
        }
      }
    }
  }
}

static char *table(struct list_head *devices, struct nvtop_table_options options) {
  char *text = NULL;
  size_t size;
  FILE *output = open_memstream(&text, &size);
  print_table(output, "host", 0, devices, &options);
  fclose(output);
  return text;
}

// panelsTests show COLUMNS ROWS: how it looks, with made-up values
static int show(unsigned width, unsigned height) {
  static const struct {
    unsigned pid, gpu, gpu_mib, cpu, mib;
    const char *user, *command;
  } programs[] = {{2640, 61, 412, 18, 890, "login", "/usr/lib/blender/blender --background scene.blend"},
                  {8632, 14, 687, 31, 1450, "login", "/usr/lib/firefox/firefox -contentproc -isForBrowser tab"},
                  {171, 6, 1240, 9, 310, "root", "/usr/bin/kwin_wayland --socket wayland-0"},
                  {4816, 3, 96, 2, 120, "login", "/usr/bin/konsole"},
                  {5120, 0, 140, 0, 260, "login", "/usr/bin/dolphin"},
                  {5333, 0, 44, 0, 98, "login", "/usr/bin/kdeconnectd"},
                  {5901, 0, 12, 1, 71, "login", "/usr/bin/pipewire"}};
  static struct panel_history history;
  LIST_HEAD(devices);
  make_devices(&devices, 1, 7, 0);
  struct gpu_info *device = &devices_of[0];
  for (unsigned i = 0; i < 7; ++i) {
    struct gpu_process *process = &processes_of[0][i];
    memset(process, 0, sizeof(*process));
    process->pid = (pid_t)programs[i].pid;
    SET_GPUINFO_PROCESS(process, cmdline, (char *)programs[i].command);
    SET_GPUINFO_PROCESS(process, user_name, (char *)programs[i].user);
    SET_GPUINFO_PROCESS(process, gpu_usage, programs[i].gpu);
    SET_GPUINFO_PROCESS(process, gpu_memory_usage, (unsigned long long)programs[i].gpu_mib << 20);
    SET_GPUINFO_PROCESS(process, cpu_usage, programs[i].cpu);
    SET_GPUINFO_PROCESS(process, cpu_memory_res, (unsigned long)programs[i].mib << 20);
  }
  struct panel_host load = {.memory_total = 32ull << 30, .power = 24.6f};
  for (unsigned i = 0; i < 400; ++i) {
    const unsigned slow = i / 9 * 37 % 60, wave = i % 80 < 40 ? i % 80 : 80 - i % 80;
    load.cpu = (float)(8 + slow / 3 + i * 13 % 11);
    load.memory_used = (12ull << 30) + ((unsigned long long)i << 23);
    panels_history_add(&history, (float)(i < 180 ? 5 + i * 7 % 9 : (i == 399 ? 58 : 30 + wave + slow / 2 + i * 5 % 7)), (float)(6 + i / 60), &load);
  }
  SET_GPUINFO_DYNAMIC(&device->dynamic_info, gpu_util_rate, 58);
  SET_GPUINFO_DYNAMIC(&device->dynamic_info, gpu_clock_speed, 1450);
  SET_GPUINFO_DYNAMIC(&device->dynamic_info, gpu_clock_speed_max, 1700);
  SET_GPUINFO_DYNAMIC(&device->dynamic_info, gpu_temp, 58);
  SET_GPUINFO_DYNAMIC(&device->dynamic_info, power_draw, 12400);
  SET_GPUINFO_DYNAMIC(&device->dynamic_info, fan_rpm, 2900);
  SET_GPUINFO_DYNAMIC(&device->dynamic_info, used_memory, 3890ull << 20);
  SET_GPUINFO_DYNAMIC(&device->dynamic_info, mem_clock_speed, 4200);
  device->dynamic_info.engines_known = true;
  device->dynamic_info.engine_3d = 58.f;
  device->dynamic_info.engine_compute = 3.2f;
  device->dynamic_info.heat_limit = 100.f;
  SET_GPUINFO_DYNAMIC(&device->dynamic_info, total_memory, 32ull << 30);
  unsigned count;
  struct panel_process *list = panels_processes(&devices, NULL, panel_sort_gpu, &count);
  struct panels_view view = {.host_name = "omnibook", .now = 1798268658, .devices = &devices, .host = &load, .history = &history, .interval = 1000,
                             .processes = list, .process_count = count, .selected = -1, .keys = true};
  struct panel_canvas canvas;
  if (!list || !panels_compose(&canvas, &view, width, height, NULL))
    return 1;
  panels_write(stdout, &canvas, panel_look_color, false);
  panels_free(&canvas);
  free(list);
  return 0;
}

int main(int argc, char **argv) {
  LIST_HEAD(devices);
  const struct panel_host host = {.cpu = 12.4f, .memory_used = 16ull << 30, .memory_total = 32ull << 30};
  if (!setlocale(LC_CTYPE, "C.UTF-8"))
    (void)setlocale(LC_CTYPE, "en_US.UTF-8");

  if (argc == 4 && strcmp(argv[1], "show") == 0)
    return show((unsigned)atoi(argv[2]), (unsigned)atoi(argv[3]));

  check_sizes();

  // What is known, and the units
  make_devices(&devices, 1, 5, 0x1FF);
  char *text = table(&devices, (struct nvtop_table_options){.width = 100, .host = &host, .fahrenheit = true});
  check(strstr(text, "Qualcomm Adreno X2-85 ") && !strstr(text, "(R)"), "the short name", text);
  check(strstr(text, "1700 / 1700 MHz") && strstr(text, "219 \xC2\xB0" "F") && strstr(text, "123.5 / 300 W") && strstr(text, "2900 RPM"), "the values", text);
  check(strstr(text, " 100 %") && strstr(text, "1.0 / 128 GiB") && strstr(text, " 12 %") && strstr(text, "16.0 / 32.0 GiB") && strstr(text, "GPU 1023 MiB") == NULL, "the loads", text);
  check(strstr(text, " c.exe --flag C:\\x") && strstr(text, " firefox -contentproc") && strstr(text, " WindowServer "), "programs without directories", text);
  const char *busiest = strstr(text, " 1002 "), *next = strstr(text, " 1003 "), *idle = strstr(text, " 1001 "), *unknown = strstr(text, " 1000 ");
  check(busiest && next && idle && unknown && busiest < next && next < idle && idle < unknown, "the busiest first", text);
  check(!strchr(text, '\033'), "no colours unless asked for", text);
  free(text);

  // Nothing known
  make_devices(&devices, 1, 1, 0);
  text = table(&devices, (struct nvtop_table_options){.width = 80});
  check(strstr(text, "GPU not known") && strstr(text, "MEM not known") && !strstr(text, "Computer"), "nothing known", text);
  free(text);

  // The video unit: with the first device, only where there is one, and without its programs while it is off
  static const struct {
    struct panel_video video;
    unsigned width;
    const char *shown;
  } videos[] = {{{panel_video_on, "mpv", "ffmpeg +1"}, 100, "\u2502 Video on  decode mpv  encode ffmpeg +1  "},
                {{panel_video_on, "mpv", ""}, 100, "\u2502 Video on  decode mpv   "},
                {{panel_video_on, "", "ffmpeg"}, 66, "\u2502 Video on  enc ffmpeg   "},
                {{panel_video_on, "gst-launch-1.0", "ffmpeg"}, 66, "\u2502 Video on  dec gst-l  enc ffmpe"},
                {{panel_video_on, "", ""}, 66, "\u2502 Video on  no program seen "},
                {{panel_video_off, "mpv", ""}, 100, "\u2502 Video off   "},
                {{panel_video_unknown, "mpv", ""}, 100, NULL}};
  for (unsigned i = 0; i < sizeof(videos) / sizeof(videos[0]); ++i) {
    struct panel_host with_video = host;
    with_video.video = videos[i].video;
    make_devices(&devices, 2, 1, 0);
    text = table(&devices, (struct nvtop_table_options){.width = videos[i].width, .host = &with_video});
    const char *video = strstr(text, "Video"), *second = strstr(text, " 1  a ");
    check(videos[i].shown ? strstr(text, videos[i].shown) && second && video < second && !strstr(second, "Video") : !video, "the video unit", text);
    check(videos[i].video.state == panel_video_on || !strstr(text, "mpv"), "no programs of a unit that is off", text);
    free(text);
  }

  // Without processes, with colours, in ASCII
  make_devices(&devices, 2, 3, 0x1FF);
  text = table(&devices, (struct nvtop_table_options){.width = 80, .hide_processes = true, .color = true, .plain = true});
  bool ascii = true;
  for (const char *c = text; *c; ++c)
    ascii = ascii && !(*c & 0x80);
  // (the second and third name have characters that ASCII has not)
  check(ascii && !strstr(text, "COMMAND") && strstr(text, "\033[0;"), "ASCII with colours", text);
  free(text);

  printf("%u checks, %u failed\n", checks, failures);
  return failures != 0;
}
