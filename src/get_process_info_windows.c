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

#include "nvtop/get_process_info.h"

#include <windows.h>

#include <psapi.h>
#include <stdio.h>
#include <string.h>
#include <tlhelp32.h>
#include <winternl.h>

static char *utf8_from_wide(const WCHAR *wide, int length) {
  int size = WideCharToMultiByte(CP_UTF8, 0, wide, length, NULL, 0, NULL, NULL);
  if (size <= 0)
    return NULL;
  char *string = malloc((size_t)size + 1);
  if (!string)
    return NULL;
  WideCharToMultiByte(CP_UTF8, 0, wide, length, string, size, NULL, NULL);
  string[size] = '\0';
  // The control characters as spaces, as ncurses would interpret them
  for (char *c = string; *c; ++c) {
    if ((unsigned char)*c < 0x20 || *c == 0x7F)
      *c = ' ';
  }
  return string;
}

void get_username_from_pid(pid_t pid, char **buffer) {
  *buffer = NULL;
  HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, (DWORD)pid);
  if (!process)
    return;
  HANDLE token;
  if (OpenProcessToken(process, TOKEN_QUERY, &token)) {
    union {
      TOKEN_USER user;
      unsigned char bytes[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE];
    } info;
    DWORD size;
    WCHAR name[256], domain[256];
    DWORD name_length = ARRAYSIZE(name), domain_length = ARRAYSIZE(domain);
    SID_NAME_USE use;
    if (GetTokenInformation(token, TokenUser, &info, sizeof(info), &size) &&
        LookupAccountSidW(NULL, info.user.User.Sid, name, &name_length, domain, &domain_length, &use))
      *buffer = utf8_from_wide(name, (int)name_length);
    CloseHandle(token);
  }
  CloseHandle(process);
}

// The name of a program that this user may not look into, such as dwm.exe
static char *program_name(pid_t pid) {
  char *name = NULL;
  HANDLE all = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
  if (all == INVALID_HANDLE_VALUE)
    return NULL;
  PROCESSENTRY32W entry = {.dwSize = sizeof(entry)};
  for (BOOL more = Process32FirstW(all, &entry); more && !name; more = Process32NextW(all, &entry)) {
    if (entry.th32ProcessID == (DWORD)pid)
      name = utf8_from_wide(entry.szExeFile, (int)wcslen(entry.szExeFile));
  }
  CloseHandle(all);
  return name;
}

// The command line as the kernel has it (Windows 8.1 and later)
#define NVTOP_PROCESS_COMMAND_LINE_INFORMATION 60
typedef NTSTATUS(NTAPI *query_process)(HANDLE, PROCESSINFOCLASS, PVOID, ULONG, PULONG);

void get_command_from_pid(pid_t pid, char **buffer) {
  *buffer = NULL;
  if (pid == 4) {
    *buffer = strdup("System");
    return;
  }
  HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, (DWORD)pid);
  if (!process) {
    *buffer = program_name(pid);
    return;
  }
  HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
  query_process query = ntdll ? (query_process)(void (*)(void))GetProcAddress(ntdll, "NtQueryInformationProcess") : NULL;
  ULONG size = 0;
  if (query)
    query(process, (PROCESSINFOCLASS)NVTOP_PROCESS_COMMAND_LINE_INFORMATION, NULL, 0, &size);
  if (size) {
    UNICODE_STRING *line = calloc(1, size + sizeof(WCHAR));
    if (line && query(process, (PROCESSINFOCLASS)NVTOP_PROCESS_COMMAND_LINE_INFORMATION, line, size, &size) >= 0 &&
        line->Length)
      *buffer = utf8_from_wide(line->Buffer, line->Length / (int)sizeof(WCHAR));
    free(line);
  }
  if (!*buffer) {
    WCHAR path[MAX_PATH];
    DWORD length = ARRAYSIZE(path);
    if (QueryFullProcessImageNameW(process, 0, path, &length))
      *buffer = utf8_from_wide(path, (int)length);
  }
  CloseHandle(process);
}

static double seconds(FILETIME time) {
  return (double)((unsigned long long)time.dwHighDateTime << 32 | time.dwLowDateTime) / 1e7;
}

bool get_process_info(pid_t pid, struct process_cpu_usage *usage) {
  HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, (DWORD)pid);
  if (!process)
    return false;
  FILETIME created, exited, kernel, user;
  PROCESS_MEMORY_COUNTERS_EX memory = {.cb = sizeof(memory)};
  const bool known = GetProcessTimes(process, &created, &exited, &kernel, &user) &&
                     GetProcessMemoryInfo(process, (PROCESS_MEMORY_COUNTERS *)&memory, sizeof(memory));
  CloseHandle(process);
  if (!known)
    return false;
  nvtop_get_current_time(&usage->timestamp);
  usage->total_user_time = seconds(user);
  usage->total_kernel_time = seconds(kernel);
  usage->virtual_memory = memory.PrivateUsage;
  usage->resident_memory = memory.WorkingSetSize;
  return true;
}

int nvtop_windows_kill(pid_t pid, int signal) {
  (void)signal;
  HANDLE process = OpenProcess(PROCESS_TERMINATE, FALSE, (DWORD)pid);
  if (!process)
    return -1;
  const BOOL ended = TerminateProcess(process, 1);
  CloseHandle(process);
  return ended ? 0 : -1;
}

int nvtop_windows_console_resized(void) {
  static SHORT columns, rows;
  CONSOLE_SCREEN_BUFFER_INFO info;
  if (!GetConsoleScreenBufferInfo(GetStdHandle(STD_OUTPUT_HANDLE), &info))
    return 0;
  const SHORT now_columns = info.srWindow.Right - info.srWindow.Left + 1;
  const SHORT now_rows = info.srWindow.Bottom - info.srWindow.Top + 1;
  const int resized = columns && (now_columns != columns || now_rows != rows);
  columns = now_columns;
  rows = now_rows;
  return resized;
}

int nvtop_windows_console_columns(int file) {
  HANDLE console = (HANDLE)_get_osfhandle(file);
  CONSOLE_SCREEN_BUFFER_INFO info;
  DWORD mode;
  if (!GetConsoleMode(console, &mode) || !GetConsoleScreenBufferInfo(console, &info))
    return 0;
  (void)SetConsoleMode(console, mode | ENABLE_VIRTUAL_TERMINAL_PROCESSING);
  return info.srWindow.Right - info.srWindow.Left + 1;
}

void nvtop_windows_sleep(int milliseconds) { Sleep((DWORD)milliseconds); }

int nvtop_windows_console_write(int file, const char *text, size_t length) {
  HANDLE console = (HANDLE)_get_osfhandle(file);
  DWORD mode, written;
  if (!GetConsoleMode(console, &mode))
    return 0;
  const int wide = MultiByteToWideChar(CP_UTF8, 0, text, (int)length, NULL, 0);
  WCHAR *characters = wide > 0 ? malloc((size_t)wide * sizeof(*characters)) : NULL;
  if (!characters)
    return 0;
  MultiByteToWideChar(CP_UTF8, 0, text, (int)length, characters, wide);
  // (a call takes some 32000 characters at most; not between the halves of one)
  int done = 0;
  while (done < wide) {
    int part = wide - done > 16000 ? 16000 : wide - done;
    if (done + part < wide && characters[done + part] >= 0xDC00 && characters[done + part] < 0xE000)
      part--;
    if (!WriteConsoleW(console, characters + done, (DWORD)part, &written, NULL) || !written)
      break;
    done += (int)written;
  }
  free(characters);
  return 1;
}

void nvtop_windows_console_utf8(void) { SetConsoleOutputCP(CP_UTF8); }

int nvtop_windows_rename(const char *from, const char *to) {
  return MoveFileExA(from, to, MOVEFILE_REPLACE_EXISTING) ? 0 : -1;
}

int wcwidth(wchar_t character) {
  WORD type;
  if (character < 0x20 || (character >= 0x7F && character < 0xA0))
    return character ? -1 : 0;
  if (GetStringTypeW(CT_CTYPE3, &character, 1, &type)) {
    if (type & (C3_NONSPACING | C3_VOWELMARK) && !(type & C3_ALPHA))
      return 0;
    if (type & (C3_IDEOGRAPH | C3_FULLWIDTH))
      return 2;
  }
  return 1;
}

int nvtop_windows_hostname(char *name, size_t size) {
  DWORD length = (DWORD)size;
  return GetComputerNameExA(ComputerNameDnsHostname, name, &length) ? 0 : -1;
}

char *strcasestr(const char *string, const char *part) {
  const size_t length = strlen(part);
  for (; strlen(string) >= length; ++string) {
    if (!_strnicmp(string, part, length))
      return (char *)string;
  }
  return NULL;
}
