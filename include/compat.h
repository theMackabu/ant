#pragma once

#if defined(__linux__) && !defined(_GNU_SOURCE)
  #define _GNU_SOURCE
#endif

#include <time.h>
#include <string.h>
#include <stdlib.h>

#ifndef PATH_MAX
  #ifdef _WIN32
  #define PATH_MAX MAX_PATH
#else
  #define PATH_MAX 4096
  #endif
#endif

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <windows.h>
#include <io.h>
#include <direct.h>

static inline char *compat_realpath_full(const char *path, char *resolved) {
  char *allocated = NULL;
  if (resolved == NULL) {
    resolved = malloc(MAX_PATH);
    if (resolved == NULL) return NULL;
    allocated = resolved;
  }
  DWORD len = GetFullPathNameA(path, MAX_PATH, resolved, NULL);
  if (len == 0 || len > MAX_PATH) {
    if (allocated != NULL) free(allocated);
    return NULL;
  }
  DWORD attr = GetFileAttributesA(resolved);
  if (attr == INVALID_FILE_ATTRIBUTES) {
    if (allocated != NULL) free(allocated);
    return NULL;
  }
  return resolved;
}

static inline char *compat_realpath_final(const char *path, char *resolved) {
  int wide_len = MultiByteToWideChar(CP_ACP, 0, path, -1, NULL, 0);
  if (wide_len <= 0) return NULL;

  wchar_t *wide_path = malloc((size_t)wide_len * sizeof(wchar_t));
  if (wide_path == NULL) return NULL;
  MultiByteToWideChar(CP_ACP, 0, path, -1, wide_path, wide_len);

  HANDLE handle = CreateFileW(
    wide_path, 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
    NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL
  );
  free(wide_path);
  if (handle == INVALID_HANDLE_VALUE) return NULL;

  char *out = NULL;
  wchar_t *final_path = NULL;
  DWORD flags = FILE_NAME_NORMALIZED | VOLUME_NAME_DOS;
  DWORD final_len = GetFinalPathNameByHandleW(handle, NULL, 0, flags);
  if (final_len == 0) goto done;

  final_path = malloc(((size_t)final_len + 1) * sizeof(wchar_t));
  if (final_path == NULL) goto done;
  DWORD written = GetFinalPathNameByHandleW(handle, final_path, final_len + 1, flags);
  if (written == 0 || written > final_len) goto done;

  wchar_t *start = final_path;
  if (wcsncmp(start, L"\\\\?\\UNC\\", 8) == 0) {
    start += 6;
    *start = L'\\';
  } else if (wcsncmp(start, L"\\\\?\\", 4) == 0) start += 4;

  BOOL lossy = FALSE;
  BOOL *lossy_out = GetACP() == CP_UTF8 ? NULL : &lossy;
  int out_len = WideCharToMultiByte(CP_ACP, 0, start, -1, NULL, 0, NULL, lossy_out);
  if (out_len <= 0 || lossy) goto done;

  if (resolved != NULL) {
    if (out_len > MAX_PATH) goto done;
    out = resolved;
  } else {
    out = malloc((size_t)out_len);
    if (out == NULL) goto done;
  }
  WideCharToMultiByte(CP_ACP, 0, start, -1, out, out_len, NULL, NULL);

done:
  free(final_path);
  CloseHandle(handle);
  return out;
}

static inline char *compat_realpath(const char *path, char *resolved) {
  char *out = compat_realpath_final(path, resolved);
  return out ? out : compat_realpath_full(path, resolved);
}

static inline time_t compat_timegm(struct tm *tm) { return _mkgmtime(tm); }
static inline int compat_usleep(unsigned int us) { Sleep((us + 999) / 1000); return 0; }
static inline unsigned int compat_sleep(unsigned int seconds) { Sleep(seconds * 1000); return 0; }

#include <process.h>
#define getpid _getpid
#ifndef getppid
#define getppid _getpid
#endif

static inline int compat_gettimeofday(struct timeval *tv, void *tz) {
  FILETIME ft;
  ULARGE_INTEGER ull;
  GetSystemTimeAsFileTime(&ft);
  
  ull.LowPart = ft.dwLowDateTime;
  ull.HighPart = ft.dwHighDateTime;
  ull.QuadPart -= 116444736000000000ULL;
  tv->tv_sec = (long)(ull.QuadPart / 10000000);
  tv->tv_usec = (long)((ull.QuadPart % 10000000) / 10);
  
  return 0;
}
#define gettimeofday compat_gettimeofday

static inline char *compat_strndup(const char *s, size_t n) {
  size_t len = strnlen(s, n);
  char *dup = malloc(len + 1);
  if (dup) { memcpy(dup, s, len); dup[len] = '\0'; }
  return dup;
}

static inline void *compat_memmem(const void *haystack, size_t h_len, const void *needle, size_t n_len) {
  const char *h = haystack;
  const char *last = h + h_len - n_len;
  const char *n = needle;
  char first;
  if (n_len == 0) return (void *)h;
  if (h_len < n_len) return NULL;
  if (n_len == 1) return memchr(haystack, *n, h_len);
  first = *n++;
  for (; h <= last; h++)
    if (*h == first && !memcmp(h + 1, n, n_len - 1)) return (void *)h;
  return NULL;
}

static inline char *compat_basename(char *path) {
  if (!path || !*path) return ".";
  char *p = path + strlen(path) - 1;
  while (p > path && (*p == '/' || *p == '\\')) *p-- = '\0';
  while (p > path && *p != '/' && *p != '\\') p--;
  return (p > path) ? p + 1 : path;
}

static inline char *compat_dirname(char *path) {
  if (!path || !*path) return ".";
  char *p = path + strlen(path) - 1;
  while (p > path && (*p == '/' || *p == '\\')) *p-- = '\0';
  while (p > path && *p != '/' && *p != '\\') p--;
  if (p == path) {
    if (*p == '/' || *p == '\\') return (*p == '/') ? "/" : "\\";
    return ".";
  }
  *p = '\0';
  return path;
}

static inline int compat_setenv(const char *name, const char *value, int overwrite) {
  if (!overwrite && getenv(name) != NULL) return 0;
  return _putenv_s(name, value);
}

static inline int compat_unsetenv(const char *name) {
  return _putenv_s(name, "");
}

#define realpath compat_realpath
#define timegm compat_timegm
#define usleep compat_usleep
#define sleep compat_sleep
#define strcasecmp _stricmp
#define strncasecmp _strnicmp
#define strndup compat_strndup
#define memmem compat_memmem
#define basename compat_basename
#define dirname compat_dirname
#define setenv compat_setenv
#define unsetenv compat_unsetenv
#define lstat stat

typedef unsigned int useconds_t;
typedef unsigned int uid_t;
typedef unsigned int gid_t;

#ifndef S_IFLNK
#define S_IFLNK 0120000
#endif

#ifndef S_ISLNK
#define S_ISLNK(m) (((m) & S_IFMT) == S_IFLNK)
#endif

#ifndef S_IFSOCK
#define S_IFSOCK 0140000
#endif

#ifndef S_IFBLK
#define S_IFBLK 0060000
#endif

#ifndef S_IFIFO
#define S_IFIFO 0010000
#endif

#else
#include <unistd.h>
#include <libgen.h>
#include <sys/time.h>
#include <strings.h>
#endif
