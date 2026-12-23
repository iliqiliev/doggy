/*
 * Distributed under terms of the GPL3 license.
 */

#pragma once

// Sockets on Windows, for the talk thread of kitty, used as those of POSIX
// are: as ints, with the functions setting errno on failure. The sockets of
// Windows are handles, whose values fit in an int.

#include <stdbool.h>
#include <stddef.h>
#include <sys/types.h>

struct pollfd; // of compat/poll.h, which Winsock has its own version of

bool win32_sockets_init(void);
int win32_socket_accept(int listen_fd);
ssize_t win32_socket_recv(int fd, void *buf, size_t sz);
ssize_t win32_socket_send(int fd, const void *buf, size_t sz);
// how is 0 for reading, 1 for writing and 2 for both, as SHUT_RD, SHUT_WR and SHUT_RDWR
int win32_socket_shutdown(int fd, int how);
int win32_socket_close(int fd);
bool win32_socket_set_nonblocking(int fd);
// As poll(), for sockets only, with the flags of compat/poll.h
int win32_socket_poll(struct pollfd *fds, size_t count, int timeout_ms);
// A socket that becomes readable when win32_socket_wakeup() is called for it,
// from any thread, until it is drained, for waking up a loop polling sockets
int win32_socket_wakeup_create(void);
void win32_socket_wakeup(int fd);
void win32_socket_drain(int fd);
// Is this an AF_UNIX socket? Fails closed, as peer_credentials_are_available()
bool win32_socket_is_unix(int fd);
// Is the process at the other end of this connected AF_UNIX socket running as
// the same user as this one?
bool win32_socket_peer_is_same_user(int fd);
// Listens on a new AF_UNIX socket at path, in UTF-8, replacing a socket there
// that no process listens on. Returns -1 with errno set and the error in
// error_message on failure.
int win32_unix_listen(const char *path, char *error_message, size_t error_message_sz);
