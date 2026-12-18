/*
 * Distributed under terms of the GPL3 license.
 */

#pragma once

// Included before everything else when building for Windows, provides the parts
// of POSIX that kitty uses and that MinGW-w64 lacks. Implemented in compat.c.
// Must not include windows.h, as its macros conflict with names used in kitty.

#include <errno.h>
#include <fcntl.h>
#include <locale.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

// open() in the C runtime translates line endings unless told not to
#define O_CLOEXEC (_O_NOINHERIT | _O_BINARY)
#define O_NONBLOCK 0
#define O_NOFOLLOW 0
#define O_DIRECTORY 0

typedef unsigned int uid_t;
typedef unsigned int gid_t;

int setenv(const char *name, const char *value, int overwrite);
int unsetenv(const char *name);
int mkostemp(char *name_template, int flags);
char *strndup(const char *s, size_t n);
char *stpcpy(char *dest, const char *src);
void *memmem(const void *haystack, size_t hlen, const void *needle, size_t nlen);
void *memrchr(const void *s, int c, size_t n);
ssize_t pread(int fd, void *buf, size_t count, off_t offset);
ssize_t pwrite(int fd, const void *buf, size_t count, off_t offset);
int fsync(int fd);
void arc4random_buf(void *buf, size_t n);

// Memory from posix_memalign() must be released with free_aligned(), not free()
int posix_memalign(void **ans, size_t alignment, size_t size);
void free_aligned(void *p);

typedef _locale_t locale_t;
#define LC_ALL_MASK LC_ALL
#define LC_NUMERIC_MASK LC_NUMERIC
#define newlocale(category, name, base) _create_locale(category, name)
#define freelocale _free_locale
#define strtod_l _strtod_l
long sysconf(int name);
#define _SC_PAGESIZE 30
