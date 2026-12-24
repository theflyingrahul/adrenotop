// The table of -T: what is not known, what does not fit, and the order

#include "../src/table_writer.c"

#include <assert.h>

static int checks, failures;

static void check(bool good, const char *what, const char *table) {
  checks++;
  if (!good) {
    failures++;
    printf("FAIL %s:\n%s\n", what, table);
  }
}

int main(void) {
  static struct gpu_vendor vendor = {.name = "test"};
  static char *commands[] = {
      "\"C:\\Program Files\\A b\\c.exe\" --flag C:\\x",
      "/usr/lib/a/b --path=/tmp/x",
      "WindowServer /not/a/path/of/it",
      "/bin/caf\xc3\xa9 \xff\x01 " "a very long command line that goes on and on and on past the end",
  };
  struct gpu_process processes[4] = {{0}};
  struct gpu_info device = {.vendor = &vendor, .processes = processes, .processes_count = 4};
  char *text = NULL;
  size_t size;
  LIST_HEAD(devices);
  list_add_tail(&device.list, &devices);

  for (unsigned i = 0; i < 4; ++i) {
    processes[i].pid = (pid_t)(100 + i);
    SET_GPUINFO_PROCESS(&processes[i], cmdline, commands[i]);
  }
  SET_GPUINFO_PROCESS(&processes[2], gpu_usage, 30);
  SET_GPUINFO_PROCESS(&processes[1], gpu_usage, 0);
  SET_GPUINFO_PROCESS(&processes[3], gpu_memory_usage, 5ull << 20);

  FILE *output = open_memstream(&text, &size);
  struct nvtop_table_options options = {0};
  print_table(output, "host", 0, &devices, &options);
  fclose(output);
  check(strstr(text, "GPU  N/A       Clock  N/A") && strstr(text, "Memory  N/A of N/A") &&
            strstr(text, "Temperature  N/A") && strstr(text, "Power  N/A") && strstr(text, "Fan  N/A"),
        "nothing known", text);
  check(strstr(text, "  c.exe --flag C:\\x\n") != NULL, "a quoted program", text);
  check(strstr(text, "  b --path=/tmp/x\n") != NULL, "a program with its directories", text);
  check(strstr(text, "  WindowServer /not/a/path/\n") != NULL, "a program without", text);
  check(strstr(text, "  caf\xc3\xa9 ?? a very long") != NULL, "bytes that are no text", text);
  const char *third = strstr(text, " 102 "), *second = strstr(text, " 101 "), *fourth = strstr(text, " 103 "),
             *first = strstr(text, " 100 ");
  check(third && second && fourth && first && third < second && second < fourth && fourth < first, "the order", text);
  for (const char *line = text; *line;) {
    const char *end = strchr(line, '\n');
    unsigned columns = 0;
    for (const char *c = line; c < end; ++c)
      columns += (*c & 0xC0) != 0x80;
    check(columns <= 80, "a line of at most 80 columns", text);
    line = end + 1;
  }
  free(text);

  SET_GPUINFO_DYNAMIC(&device.dynamic_info, gpu_util_rate, 37);
  SET_GPUINFO_DYNAMIC(&device.dynamic_info, gpu_clock_speed, 0);
  SET_GPUINFO_DYNAMIC(&device.dynamic_info, gpu_temp, 40);
  SET_GPUINFO_DYNAMIC(&device.dynamic_info, power_draw, 7449);
  SET_GPUINFO_DYNAMIC(&device.dynamic_info, used_memory, 1536ull << 20);
  SET_GPUINFO_DYNAMIC(&device.dynamic_info, total_memory, 32ull << 30);
  SET_GPUINFO_DYNAMIC(&device.dynamic_info, fan_rpm, 2900);
  options = (struct nvtop_table_options){.fahrenheit = true, .hide_processes = true};
  output = open_memstream(&text, &size);
  print_table(output, NULL, 0, &devices, &options);
  fclose(output);
  check(strstr(text, "GPU  37 %") && strstr(text, "Clock  0 MHz") && strstr(text, "Temperature  104 F") &&
            strstr(text, "Power  7.4 W") && strstr(text, "Memory  1.5 GiB of 32 GiB") && strstr(text, "Fan  2900 RPM"),
        "everything known", text);
  check(!strstr(text, "Command"), "no processes", text);
  free(text);
  printf("%d checks, %d failed\n", checks, failures);
  return failures != 0;
}
