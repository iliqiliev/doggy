/*
 * Distributed under terms of the GPL3 license.
 */

#pragma once

// Only the types. There is no poll() as Windows cannot wait on pipes or files
// like this, code using it needs its own implementation for Windows.

struct pollfd {
    int fd;
    short events, revents;
};
typedef unsigned long nfds_t;
#define POLLIN 0x1
#define POLLPRI 0x2
#define POLLOUT 0x4
#define POLLERR 0x8
#define POLLHUP 0x10
#define POLLNVAL 0x20
