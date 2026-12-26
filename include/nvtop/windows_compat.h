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

// Included before every source on Windows (see src/CMakeLists.txt): the few
// POSIX calls of the shared sources that the C runtime there does not have

#ifndef NVTOP_WINDOWS_COMPAT_H__
#define NVTOP_WINDOWS_COMPAT_H__

#include <direct.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>

#define mkdir(path, mode) _mkdir(path)
#define setenv(name, value, overwrite) _putenv_s(name, value)

#ifndef S_IRGRP
#define S_IRGRP 0
#define S_IXGRP 0
#endif
#ifndef S_IROTH
#define S_IROTH 0
#define S_IXOTH 0
#endif

#define O_NOFOLLOW 0
#define O_NOCTTY 0
#define O_NONBLOCK 0
#define geteuid() 0 // As fstat has the owner of every file

#define realpath(path, resolved) _fullpath(resolved, path, _MAX_PATH)
#define index(string, character) strchr(string, character)

// Not through the define where <windows.h> declares the one of its sockets
int nvtop_windows_hostname(char *name, size_t size);
#ifndef NVTOP_WITH_WINDOWS_H
#define gethostname(name, size) nvtop_windows_hostname(name, size)
#endif
char *strcasestr(const char *string, const char *part);

// Replaces a file that exists, as POSIX has it
int nvtop_windows_rename(const char *from, const char *to);
#define rename(from, to) nvtop_windows_rename(from, to)
#define fchmod(fd, mode) 0

// The columns of a character of the interface: get_process_info_windows.c
int wcwidth(wchar_t character);

// The output of the console is UTF-8 from now on
void nvtop_windows_console_utf8(void);

// Ends the process, whatever the signal: get_process_info_windows.c
int nvtop_windows_kill(pid_t pid, int signal);
#define kill(pid, signal) nvtop_windows_kill(pid, signal)

// The columns of the console that the file is, which takes ANSI colours from
// now on; 0 if it is none
int nvtop_windows_console_columns(int file);

void nvtop_windows_sleep(int milliseconds);

// Writes UTF-8 to the console that the file is, in one piece: through the C
// library every character is a call of its own. 0 if it is none
int nvtop_windows_console_write(int file, const char *text, size_t length);

// Whether the console has another size than at the last call
int nvtop_windows_console_resized(void);

#endif // NVTOP_WINDOWS_COMPAT_H__
