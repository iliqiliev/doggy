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
// Honored by open(): symbolic links and junctions are not followed, open()
// fails with ELOOP for them. A bit the C runtime does not use.
#define O_NOFOLLOW 0x10000000
// Honored by open(): the path must be a directory, which is opened as a file
// descriptor of its handle, for use with the *at() functions below. A bit the
// C runtime does not use.
#define O_DIRECTORY 0x20000000

typedef unsigned int uid_t;
typedef unsigned int gid_t;

int setenv(const char *name, const char *value, int overwrite);
int unsetenv(const char *name);
int mkostemp(char *name_template, int flags);
void explicit_bzero(void *s, size_t n);

// Symbolic links and junctions of Windows are symbolic links for lstat() and
// readlink(). readlink() gives their targets with / as the separator, since
// they are sent to programs that may be on other systems.
#include <sys/stat.h>
#ifndef S_IFLNK
#define S_IFLNK 0xA000
#endif
#undef S_ISLNK
#define S_ISLNK(m) (((m) & S_IFMT) == S_IFLNK)
int compat_lstat(const char *path, struct stat *st);
#define lstat(path, st) compat_lstat(path, st)
// stat() of the C runtime describes links themselves, this one follows them
int compat_stat(const char *path, struct stat *st);
#define stat(path, st) compat_stat(path, st)
ssize_t readlink(const char *path, char *buf, size_t sz);
// For struct dirent, which has no d_type on Windows
#define DT_UNKNOWN 0
#define DT_DIR 4
#define DT_REG 8
#define DT_LNK 10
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
// Sets the description of the calling thread, which debuggers show, as
// pthread_setname_np(pthread_self(), name) does. Returns 0 or an errno.
int set_current_thread_name(const char *name);

// The signals kitty handles that Windows does not have, with their values on
// Linux. They are not real signals, kitty delivers them to its own loops, see
// win32_raise_signal() in kitty/win32.c
#include <signal.h>
#define SIGHUP 1
#define SIGUSR1 10
#define SIGUSR2 12
#define SIGCHLD 17
union sigval {
    int sival_int;
    void *sival_ptr;
};
typedef struct {
    int si_signo, si_code, si_status;
    pid_t si_pid;
    uid_t si_uid;
    void *si_addr;
    union sigval si_value;
} siginfo_t;

// open() as POSIX code expects it: paths are UTF-8, files are binary unless
// _O_TEXT is given, and other processes can read, write, rename and delete
// the file while it is open. The open() of the C runtime allows none of these.
int compat_open(const char *path, int flags, ...);
#define open(...) compat_open(__VA_ARGS__)

// The *at() functions, with paths relative to directories opened with
// O_DIRECTORY. Directories are opened so that they cannot be renamed or
// removed while they are open, so their paths keep referring to them.
#define AT_FDCWD -100
int openat(int dirfd, const char *path, int flags, ...);
int mkdirat(int dirfd, const char *path, int mode);
int symlinkat(const char *target, int dirfd, const char *path);
// Like symlinkat() with the type of the target, 1 for a file and 2 for a
// directory, which Windows needs, or 0 to look at the target
int symlinkat_of_type(const char *target, int dirfd, const char *path, unsigned type);
