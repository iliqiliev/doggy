/*
 * Distributed under terms of the GPL3 license.
 */

#pragma once

// The parts of kitty that use the Windows API directly. They are kept in
// win32.c as windows.h cannot be included in the rest of kitty, its macros
// conflict with names used there.

#include <stdbool.h>
#include <stddef.h>

// Copies the data of a named shared memory object, as created with
// CreateFileMapping(), from offset into a buffer from malloc(). sz is how
// much is wanted, zero for everything after offset, at most max_to_read is
// copied. The size of the object is known only in whole pages, so the copy
// can end with zeros past its actual end. Sets errno on failure.
bool win32_read_shared_memory(const char *name, size_t offset, size_t sz, size_t max_to_read, char **data, size_t *data_sz);

// Event loops {{{
// The event loops of kitty wait in poll() for file descriptors. On Windows
// they wait in win32_poll() for ids given by the functions below, which are
// not file descriptors of the C runtime: the wakeup and signal sources of a
// loop and the pipes that connect kitty to its children. A loop waits on an
// I/O completion port, a pipe belongs to the first loop that polls it.

#include <poll.h>
#include <stdint.h>
#include <sys/types.h>

// Creates a loop, returning the ids of its wakeup and signal sources
bool win32_loop_create(int *wakeup_fd, int *signal_fd);
// Frees a loop, the pipes it polled must have been closed
void win32_loop_destroy(int wakeup_fd);
// Makes the wakeup source of a loop readable, from any thread
void win32_wakeup(int wakeup_fd);
// Empties a wakeup source, as reading from a wakeup fd does
void win32_drain(int fd);
// Delivers these signals to the loop with this signal source
void win32_handle_signals(int signal_fd, const int *signals, size_t count);
void win32_stop_handling_signals(int signal_fd);
// Delivers a signal to the loop that handles it, from any thread. For SIGCHLD
// pid is the child that exited and status its exit code. SIGINT, SIGTERM and
// SIGHUP are raised for the console control events.
void win32_raise_signal(int signo, pid_t pid, int status);
// Removes up to max signals from a signal source and returns them
size_t win32_read_signals(int signal_fd, siginfo_t *ans, size_t max);
// As poll() for the ids, which must include a source of exactly one loop. The
// timeout is in nanoseconds, negative to wait forever, rounded up to milliseconds.
int win32_poll(struct pollfd *fds, size_t count, int64_t timeout);
// Whether fd is one of the ids
bool win32_is_loop_fd(int fd);
// }}}

// Pipes to children {{{
// Creates the two pipes that connect kitty to a child running in ConPTY. The
// ends for ConPTY, which it uses synchronously, are returned, to be passed to
// CreatePseudoConsole() and then closed. The end for kitty is returned as an
// id, which works with the functions below as a non-blocking file descriptor
// does with read(), write() and close(). Returns -1 and sets errno on failure.
int win32_pty_pipes(void **conpty_input, void **conpty_output);
ssize_t win32_pipe_read(int fd, void *buf, size_t n);
ssize_t win32_pipe_write(int fd, const void *buf, size_t n);
int win32_pipe_close(int fd);
// }}}
