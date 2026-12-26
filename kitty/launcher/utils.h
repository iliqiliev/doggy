/*
 * utils.h
 * Copyright (C) 2025 Kovid Goyal <kovid at kovidgoyal.net>
 *
 * Distributed under terms of the GPL3 license.
 */

#pragma once
#include <stddef.h>
#include <stdlib.h>
#include <stdbool.h>
#ifndef _WIN32
#include <pwd.h>
#endif
#include <unistd.h>
#include <stdio.h>
#include <string.h>
#include <limits.h>
#include <errno.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <limits.h>


static const char *home = NULL;

static void
ensure_home_path(void) {
    if (home) return;
    home = getenv("HOME");
    if (!home || !home[0]) {
#ifdef _WIN32
        home = getenv("USERPROFILE");
#else
        struct passwd *pw = getpwuid(geteuid());
        if (pw) home = pw->pw_dir;
#endif
    }
    if (!home || !home[0]) {
        fprintf(stderr, "Fatal error: Cannot determine home directory\n");
        exit(1);
    }
}

#define safe_snprintf(buf, sz, fmt, ...)                                                                        \
    {                                                                                                           \
        int n = snprintf(buf, sz, fmt, __VA_ARGS__);                                                            \
        if (n < 0 || (size_t)n >= sz) {                                                                         \
            fprintf(stderr, "Out of buffer space calling sprintf for format: %s at line: %d\n", fmt, __LINE__); \
            exit(1);                                                                                            \
        }                                                                                                       \
    }

static const char *
home_path_for(const char *username) {
#ifdef _WIN32
    (void)username; // ~user is not expanded, as by Python on Windows
    return NULL;
#else
    struct passwd *pw = getpwnam(username);
    if (pw) return pw->pw_dir;
    return NULL;
#endif
}

static void
expand_tilde(const char *path, char *ans, size_t ans_sz) {
    if (path[0] != '~') {
        safe_snprintf(ans, ans_sz, "%s", path);
        return;
    }
    const char *prefix = NULL, *sep = "";
#ifdef _WIN32
    if (path[1] == '/' || path[1] == '\\' || path[1] == '\0') {
#else
    if (path[1] == '/' || path[1] == '\0') {
#endif
        // If the path is "~" or "~/something", get the current user's home directory
        ensure_home_path();
        prefix = home;
    } else {
        // If the path is "~user/something", get the specified user's home directory
        char *slash = (char *)strchr(path, '/'); // path is temporarily modified here and then restored
        if (slash) {
            *slash = 0;
            prefix = home_path_for(path + 1);
            *slash = '/';
        } else prefix = home_path_for(path + 1);
        if (prefix) path = slash ? slash - 1 : "a";
        else {
            prefix = "";
            path--;
        }
    }
    // Construct the expanded path
    safe_snprintf(ans, ans_sz, "%s%s%s", prefix, sep, path + 1);
}

#ifndef _WIN32
static size_t
clean_path(char *path) {
    char *write_ptr = path;
    char *read_ptr = path;
    while (*read_ptr) {
        if (read_ptr[0] != '/') {
            *write_ptr++ = *read_ptr++;
            continue;
        }
        // we have /
        if (read_ptr[1] == '/') {
            read_ptr++;
            continue;
        } // skip one slash of double slash
        if (read_ptr[1] != '.') {
            *write_ptr++ = *read_ptr++;
            continue;
        }
        // we have /.
        if (read_ptr[2] == '/' || !read_ptr[2]) {
            read_ptr += 2;
            continue;
        } // skip /./
        if (read_ptr[2] != '.') {
            *write_ptr++ = *read_ptr++;
            continue;
        }
        // we have /..
        if (read_ptr[3] == '/' || !read_ptr[3]) {
            read_ptr += 3;
            while (write_ptr > path) {
                write_ptr--;
                if (*write_ptr == '/') break;
            }
        } else *write_ptr++ = *read_ptr++;
    }
    // remove trailing slashes
    while (write_ptr > path + 1 && *(write_ptr - 1) == '/') write_ptr--;
    // Null-terminate the normalized path
    *write_ptr++ = '\0';
    return write_ptr - path - 1;
}
#endif

#ifdef _WIN32
// The C runtime does the same as lexical_absolute_path() below, also for paths
// with drive letters and backslashes, using the current directory of the drive
static size_t
lexical_absolute_path(const char *relative, char *output, size_t outsz) {
    if (!_fullpath(output, relative[0] ? relative : ".", outsz)) {
        fprintf(stderr, "Failed to make absolute path for: %s\n", relative);
        exit(1);
    }
    size_t ans = strlen(output);
    // remove trailing separators, except from the root of a drive
    while (ans > 3 && output[ans - 1] == '\\') output[--ans] = 0;
    return ans;
}
#else
static size_t
lexical_absolute_path(const char *relative, char *output, size_t outsz) {
    size_t rlen = strlen(relative);
    char *limit = output + outsz;
    char *write_ptr = output; // Points to the location to write normalized characters
#define _ensure_space(n)                                                                                      \
    if (write_ptr + n + 1 >= limit) {                                                                         \
        fprintf(stderr, "Out of buffer space making absolute path for: %s with cwd: %s\n", relative, output); \
        exit(1);                                                                                              \
    }
    if (relative[0] != '/') {
        if (!getcwd(output, outsz)) {
            perror("Getting the current working directory failed with error");
            exit(1);
        }
        size_t cwdlen = strlen(output);
        write_ptr = output + cwdlen;
        _ensure_space(cwdlen + rlen + 2);
        if (rlen && cwdlen && *(write_ptr - 1) != '/') *(write_ptr++) = '/';
    } else {
        _ensure_space(rlen + 2);
    }
#undef _ensure_space
    // Append the relative path
    memcpy(write_ptr, relative, rlen);
    *(write_ptr + rlen) = 0;
    size_t ans = clean_path(output);
    // Ensure the path is not empty
    if (output[0] == '\0') {
        output[0] = '/';
        output[1] = 0;
        ans = 1;
    }
    return ans;
}
#endif

static bool
makedirs_cleaned(char *path, int mode, struct stat *buffer) {
    if (stat(path, buffer) == 0) {
        if (S_ISDIR(buffer->st_mode)) return true;
        errno = ENOTDIR;
        return false;
    }
    if (errno == ENOTDIR) return false;
#ifdef _WIN32
    const char sep = '\\'; // the separator from lexical_absolute_path()
    (void)mode;
#define mkdir(path, mode) mkdir(path)
#else
    const char sep = '/';
#endif
    char *p = strrchr(path, sep);
    if (p && p > path) {
        p[0] = 0;
        bool parent_created = makedirs_cleaned(path, mode, buffer);
        p[0] = sep;
        if (!parent_created) return false;
    }
    // Now parent exists
    return mkdir(path, mode) == 0;
#ifdef _WIN32
#undef mkdir
#endif
}

static bool
makedirs(const char *path, int mode) {
    struct stat buffer;
    char pbuf[PATH_MAX];
    lexical_absolute_path(path, pbuf, sizeof(pbuf));
    return makedirs_cleaned(pbuf, mode, &buffer);
}

static bool
is_dir_ok_for_config(char *q) {
#ifdef _WIN32
#define SEP "\\"
#else
#define SEP "/"
#endif
    size_t len = strlen(q);
    memcpy(q + len, SEP "kitty", sizeof(SEP "kitty"));
    len += sizeof(SEP "kitty") - 1;
    memcpy(q + len, SEP "kitty.conf", sizeof(SEP "kitty.conf"));
#undef SEP
    if (access(q, F_OK) != 0) return false;
    q[len] = 0;
    return access(q, W_OK) == 0;
}

static bool
get_config_dir(char *output, size_t outputsz) {
    const char *q;
    char buf1[PATH_MAX], buf2[PATH_MAX];
#define expand(x, dest, sz)                    \
    {                                          \
        expand_tilde(x, buf1, sizeof(buf1));   \
        lexical_absolute_path(buf1, dest, sz); \
    }
    q = getenv("KITTY_CONFIG_DIRECTORY");
    if (q && q[0]) {
        expand(q, output, outputsz);
        return true;
    }
#define check_and_ret(x)                               \
    if (x && x[0]) {                                   \
        expand(x, output, outputsz);                   \
        if (is_dir_ok_for_config(output)) return true; \
    }
    q = getenv("XDG_CONFIG_HOME");
    check_and_ret(q);
    check_and_ret("~/.config");
#ifdef __APPLE__
    check_and_ret("~/Library/Preferences");
#endif
#ifdef _WIN32
    // The XDG directories are used on Windows too. As : is part of paths with
    // drive letters, XDG_CONFIG_DIRS is separated by ; as PATH is.
#define CONFIG_DIRS_SEP ";"
#define PATH_SEP "\\"
#else
#define CONFIG_DIRS_SEP ":"
#define PATH_SEP "/"
#endif
    q = getenv("XDG_CONFIG_DIRS");
    if (q && q[0]) {
        safe_snprintf(buf2, sizeof(buf2), "%s", q);
        char *s, *token = strtok_r(buf2, CONFIG_DIRS_SEP, &s);
        while (token) {
            check_and_ret(token);
            token = strtok_r(NULL, CONFIG_DIRS_SEP, &s);
        }
    }
    q = getenv("XDG_CONFIG_HOME");
    if (!q || !q[0]) q = "~/.config";
    expand(q, buf2, sizeof(buf2));
    safe_snprintf(output, outputsz, "%s" PATH_SEP "kitty", buf2);
#undef CONFIG_DIRS_SEP
#undef PATH_SEP
    if (makedirs(output, 0755)) return true;
    return false;
#undef expand
#undef check_and_ret
}


static ssize_t
safe_read_stream(void *ptr, size_t size, FILE *stream) {
    errno = 0;
    ssize_t total = 0, bytes_to_read = size;
    while (total < bytes_to_read) {
        size_t n = fread((char *)ptr + total, 1, bytes_to_read - total, stream);
        if (n > 0) total += n;
        else {
            if (!ferror(stream)) break; // eof
            if (errno != EINTR) return -1;
            clearerr(stream);
        }
    }
    return total;
}

static char *
read_full_file(const char *filename, size_t *sz) {
    FILE *file = NULL;
    errno = EINTR;
    while (file == NULL && errno == EINTR) file = fopen(filename, "rb");
    if (!file) return NULL;
    fseek(file, 0, SEEK_END);
    unsigned long file_size = ftell(file);
    rewind(file);
    char *buffer = (char *)malloc(file_size + 1); // +1 for the null terminator
    if (!buffer) {
        errno = EINTR;
        while (errno == EINTR && fclose(file) != 0);
        errno = ENOMEM;
        return NULL;
    }
    ssize_t q = safe_read_stream(buffer, file_size, file);
    int saved = errno;
    errno = EINTR;
    while (errno == EINTR && fclose(file) != 0);
    errno = saved;
    if (q < 0) {
        free(buffer);
        buffer = NULL;
        if (sz) *sz = 0;
    } else {
        if (sz) { *sz = q; }
        buffer[q] = 0;
    }
    return buffer;
}
