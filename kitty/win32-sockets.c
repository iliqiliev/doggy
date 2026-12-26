/*
 * Distributed under terms of the GPL3 license.
 */

// See win32-sockets.h. This file does not include compat/poll.h, as Winsock
// has its own struct pollfd.

#define WIN32_LEAN_AND_MEAN
#include "win32-sockets.h"
#include <winsock2.h>
#include <ws2tcpip.h>
#include <afunix.h>
#include <windows.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <limits.h>
#include <string.h>

// The flags of compat/poll.h
enum { K_POLLIN = 0x1, K_POLLPRI = 0x2, K_POLLOUT = 0x4, K_POLLERR = 0x8, K_POLLHUP = 0x10, K_POLLNVAL = 0x20 };
struct kitty_pollfd {
    int fd;
    short events, revents;
};

#define S(fd) ((SOCKET)(uintptr_t)(unsigned int)(fd))

static void
set_errno_from_wsa(int err) {
    switch (err) {
        case WSAEWOULDBLOCK: errno = EAGAIN; break;
        case WSAEINTR: errno = EINTR; break;
        case WSAEBADF:
        case WSAENOTSOCK: errno = ENOTSOCK; break;
        case WSAEINVAL: errno = EINVAL; break;
        case WSAEMFILE: errno = EMFILE; break;
        case WSAENOBUFS: errno = ENOBUFS; break;
        case WSAECONNABORTED: errno = ECONNABORTED; break;
        case WSAECONNRESET: errno = ECONNRESET; break;
        case WSAECONNREFUSED: errno = ECONNREFUSED; break;
        case WSAEADDRINUSE: errno = EADDRINUSE; break;
        case WSAEACCES: errno = EACCES; break;
        case WSAESHUTDOWN:
        case WSAENOTCONN: errno = EPIPE; break;
        default: errno = EIO; break;
    }
}

bool
win32_sockets_init(void) {
    static INIT_ONCE once = INIT_ONCE_STATIC_INIT;
    static bool ok = false;
    BOOL pending;
    if (InitOnceBeginInitialize(&once, 0, &pending, NULL) && pending) {
        WSADATA data;
        ok = WSAStartup(MAKEWORD(2, 2), &data) == 0;
        InitOnceComplete(&once, 0, NULL);
    }
    return ok;
}

int
win32_socket_accept(int listen_fd) {
    SOCKET s = accept(S(listen_fd), NULL, NULL);
    if (s == INVALID_SOCKET) {
        set_errno_from_wsa(WSAGetLastError());
        return -1;
    }
    // Not inherited by children
    SetHandleInformation((HANDLE)s, HANDLE_FLAG_INHERIT, 0);
    return (int)s;
}

ssize_t
win32_socket_recv(int fd, void *buf, size_t sz) {
    const int n = recv(S(fd), buf, sz > INT_MAX ? INT_MAX : (int)sz, 0);
    if (n == SOCKET_ERROR) {
        set_errno_from_wsa(WSAGetLastError());
        return -1;
    }
    return n;
}

ssize_t
win32_socket_send(int fd, const void *buf, size_t sz) {
    const int n = send(S(fd), buf, sz > INT_MAX ? INT_MAX : (int)sz, 0);
    if (n == SOCKET_ERROR) {
        set_errno_from_wsa(WSAGetLastError());
        return -1;
    }
    return n;
}

int
win32_socket_shutdown(int fd, int how) {
    if (shutdown(S(fd), how == 0 ? SD_RECEIVE : (how == 1 ? SD_SEND : SD_BOTH)) == SOCKET_ERROR) {
        set_errno_from_wsa(WSAGetLastError());
        return -1;
    }
    return 0;
}

int
win32_socket_close(int fd) {
    if (closesocket(S(fd)) == SOCKET_ERROR) {
        set_errno_from_wsa(WSAGetLastError());
        return -1;
    }
    return 0;
}

bool
win32_socket_set_nonblocking(int fd) {
    u_long on = 1;
    if (ioctlsocket(S(fd), FIONBIO, &on) == SOCKET_ERROR) {
        set_errno_from_wsa(WSAGetLastError());
        return false;
    }
    return true;
}

int
win32_socket_poll(struct pollfd *fds_, size_t count, int timeout_ms) {
    struct kitty_pollfd *fds = (struct kitty_pollfd *)fds_;
    WSAPOLLFD stack_buf[64];
    WSAPOLLFD *w = count <= 64 ? stack_buf : calloc(count, sizeof(WSAPOLLFD));
    if (!w) {
        errno = ENOMEM;
        return -1;
    }
    for (size_t i = 0; i < count; i++) {
        // Ignored when negative, as by poll(), which WSAPoll() does for INVALID_SOCKET
        w[i].fd = fds[i].fd < 0 ? INVALID_SOCKET : S(fds[i].fd);
        w[i].events = 0;
        w[i].revents = 0;
        if (fds[i].events & K_POLLIN) w[i].events |= POLLRDNORM;
        if (fds[i].events & K_POLLOUT) w[i].events |= POLLWRNORM;
    }
    const int ret = WSAPoll(w, (ULONG)count, timeout_ms);
    if (ret == SOCKET_ERROR) set_errno_from_wsa(WSAGetLastError());
    else {
        for (size_t i = 0; i < count; i++) {
            const short r = w[i].revents;
            fds[i].revents = 0;
            if (r & (POLLRDNORM | POLLRDBAND)) fds[i].revents |= K_POLLIN;
            if (r & POLLWRNORM) fds[i].revents |= K_POLLOUT;
            if (r & POLLERR) fds[i].revents |= K_POLLERR;
            if (r & POLLHUP) fds[i].revents |= K_POLLHUP;
            if (r & POLLNVAL) fds[i].revents |= K_POLLNVAL;
        }
    }
    if (w != stack_buf) free(w);
    return ret == SOCKET_ERROR ? -1 : ret;
}

int
win32_socket_wakeup_create(void) {
    if (!win32_sockets_init()) {
        errno = EIO;
        return -1;
    }
    // A UDP socket connected to itself on the loopback interface
    SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET) goto fail;
    struct sockaddr_in addr = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    int len = sizeof(addr);
    if (bind(s, (struct sockaddr *)&addr, sizeof(addr)) == SOCKET_ERROR) goto fail;
    if (getsockname(s, (struct sockaddr *)&addr, &len) == SOCKET_ERROR) goto fail;
    if (connect(s, (struct sockaddr *)&addr, sizeof(addr)) == SOCKET_ERROR) goto fail;
    u_long on = 1;
    if (ioctlsocket(s, FIONBIO, &on) == SOCKET_ERROR) goto fail;
    SetHandleInformation((HANDLE)s, HANDLE_FLAG_INHERIT, 0);
    return (int)s;
fail:
    set_errno_from_wsa(WSAGetLastError());
    if (s != INVALID_SOCKET) closesocket(s);
    return -1;
}

void
win32_socket_wakeup(int fd) {
    const char byte = 1;
    send(S(fd), &byte, 1, 0);
}

void
win32_socket_drain(int fd) {
    char buf[256];
    while (recv(S(fd), buf, sizeof(buf), 0) > 0);
}

bool
win32_socket_is_unix(int fd) {
    struct sockaddr_storage addr = {0};
    int sz = sizeof(addr);
    if (getsockname(S(fd), (struct sockaddr *)&addr, &sz) == SOCKET_ERROR) return true;
    return addr.ss_family == AF_UNIX;
}

static TOKEN_USER *
user_of_process(HANDLE process) {
    HANDLE token;
    if (!OpenProcessToken(process, TOKEN_QUERY, &token)) return NULL;
    DWORD sz = 0;
    GetTokenInformation(token, TokenUser, NULL, 0, &sz);
    TOKEN_USER *ans = sz ? malloc(sz) : NULL;
    if (ans && !GetTokenInformation(token, TokenUser, ans, sz, &sz)) {
        free(ans);
        ans = NULL;
    }
    CloseHandle(token);
    return ans;
}

bool
win32_socket_peer_is_same_user(int fd) {
    ULONG pid = 0;
    DWORD returned = 0;
    if (WSAIoctl(S(fd), SIO_AF_UNIX_GETPEERPID, NULL, 0, &pid, sizeof(pid), &returned, NULL, NULL) == SOCKET_ERROR || !pid) return false;
    HANDLE peer = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!peer) return false;
    TOKEN_USER *theirs = user_of_process(peer), *ours = user_of_process(GetCurrentProcess());
    CloseHandle(peer);
    const bool ans = theirs && ours && EqualSid(theirs->User.Sid, ours->User.Sid);
    free(theirs);
    free(ours);
    return ans;
}

int
win32_socket_send_all(int fd, const void *data, size_t sz) {
    const char *p = data;
    while (sz) {
        const ssize_t n = win32_socket_send(fd, p, sz);
        if (n < 0) return -1;
        p += n;
        sz -= n;
    }
    return 0;
}

int
win32_unix_connect(const char *path) {
    struct sockaddr_un addr = {.sun_family = AF_UNIX};
    if (strlen(path) >= sizeof(addr.sun_path)) {
        errno = ENAMETOOLONG;
        return -1;
    }
    if (!win32_sockets_init()) {
        errno = EIO;
        return -1;
    }
    memcpy(addr.sun_path, path, strlen(path) + 1);
    SOCKET s = socket(AF_UNIX, SOCK_STREAM, 0);
    if (s == INVALID_SOCKET) {
        set_errno_from_wsa(WSAGetLastError());
        return -1;
    }
    SetHandleInformation((HANDLE)s, HANDLE_FLAG_INHERIT, 0);
    if (connect(s, (struct sockaddr *)&addr, sizeof(addr)) == SOCKET_ERROR) {
        set_errno_from_wsa(WSAGetLastError());
        closesocket(s);
        return -1;
    }
    return (int)s;
}

void *
win32_lock_file(const char *path, bool *in_use) {
    *in_use = false;
    // Only one process can have the file open, as it is not shared
    HANDLE h = CreateFileA(path, GENERIC_WRITE, 0, NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, NULL);
    if (h != INVALID_HANDLE_VALUE) return h;
    switch (GetLastError()) {
        case ERROR_SHARING_VIOLATION:
        case ERROR_ACCESS_DENIED: // while the file of a process that exited is deleted
            *in_use = true;
            errno = EADDRINUSE;
            break;
        case ERROR_PATH_NOT_FOUND:
        case ERROR_FILE_NOT_FOUND: errno = ENOENT; break;
        default: errno = EIO; break;
    }
    return NULL;
}

void
win32_unlock_file(void *lock) {
    CloseHandle(lock);
}

static bool
is_listened_on(const struct sockaddr_un *addr) {
    SOCKET probe = socket(AF_UNIX, SOCK_STREAM, 0);
    if (probe == INVALID_SOCKET) return true;
    const bool ans = connect(probe, (const struct sockaddr *)addr, sizeof(*addr)) == 0 || WSAGetLastError() != WSAECONNREFUSED;
    closesocket(probe);
    return ans;
}

// Whether path is an AF_UNIX socket, a reparse point of its own kind, so that
// no other file is ever removed as a stale socket
static bool
is_unix_socket_file(const char *path) {
    WIN32_FIND_DATAA data;
    HANDLE h = FindFirstFileA(path, &data);
    if (h == INVALID_HANDLE_VALUE) return false;
    FindClose(h);
    return (data.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) && data.dwReserved0 == IO_REPARSE_TAG_AF_UNIX;
}

int
win32_unix_listen(const char *path, char *error_message, size_t error_message_sz) {
#define fail(...)                                               \
    {                                                           \
        snprintf(error_message, error_message_sz, __VA_ARGS__); \
        if (s != INVALID_SOCKET) closesocket(s);                \
        return -1;                                              \
    }
    SOCKET s = INVALID_SOCKET;
    struct sockaddr_un addr = {.sun_family = AF_UNIX};
    if (strlen(path) >= sizeof(addr.sun_path)) {
        errno = ENAMETOOLONG;
        fail("The socket path %s is too long", path);
    }
    if (!win32_sockets_init()) {
        errno = EIO;
        fail("Failed to initialize Winsock");
    }
    memcpy(addr.sun_path, path, strlen(path) + 1);
    s = socket(AF_UNIX, SOCK_STREAM, 0);
    if (s == INVALID_SOCKET) {
        set_errno_from_wsa(WSAGetLastError());
        fail("Failed to create an AF_UNIX socket with error: %d", WSAGetLastError());
    }
    if (bind(s, (struct sockaddr *)&addr, sizeof(addr)) == SOCKET_ERROR) {
        int err = WSAGetLastError();
        if (err == WSAEADDRINUSE && !is_unix_socket_file(path)) {
            errno = EADDRINUSE;
            fail("A file that is not a socket already exists at %s", path);
        }
        if (err == WSAEADDRINUSE && !is_listened_on(&addr) && DeleteFileA(path)) {
            // A socket left behind by a kitty that was killed
            if (bind(s, (struct sockaddr *)&addr, sizeof(addr)) != SOCKET_ERROR) err = 0;
            else err = WSAGetLastError();
        }
        if (err) {
            set_errno_from_wsa(err);
            if (err == WSAEADDRINUSE) fail("Another process is already listening on %s", path);
            fail("Failed to bind to %s with error: %d", path, err);
        }
    }
    if (listen(s, SOMAXCONN) == SOCKET_ERROR) {
        set_errno_from_wsa(WSAGetLastError());
        fail("Failed to listen on %s with error: %d", path, WSAGetLastError());
    }
    SetHandleInformation((HANDLE)s, HANDLE_FLAG_INHERIT, 0);
    return (int)s;
#undef fail
}
