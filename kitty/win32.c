/*
 * Distributed under terms of the GPL3 license.
 */

#define WIN32_LEAN_AND_MEAN
#include "win32.h"
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <windows.h>

// Declared by stdlib.h only with _CRT_RAND_S, which is too late to define when
// stdlib.h was already included, as it is by compat.h
errno_t __cdecl rand_s(unsigned int *ans);

static void
set_errno_from_last_error(void) {
    switch (GetLastError()) {
        case ERROR_BROKEN_PIPE:
        case ERROR_NO_DATA: errno = EPIPE; break;
        case ERROR_INVALID_HANDLE: errno = EBADF; break;
        case ERROR_FILE_NOT_FOUND:
        case ERROR_PATH_NOT_FOUND:
        case ERROR_INVALID_NAME: errno = ENOENT; break;
        case ERROR_ACCESS_DENIED: errno = EACCES; break;
        case ERROR_NOT_ENOUGH_MEMORY:
        case ERROR_OUTOFMEMORY: errno = ENOMEM; break;
        default: errno = EIO; break;
    }
}

static WCHAR *
wide_from_utf8(const char *s) {
    const int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, -1, NULL, 0);
    WCHAR *ans = n > 0 ? malloc(n * sizeof(WCHAR)) : NULL;
    if (!ans || !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, -1, ans, n)) {
        free(ans);
        errno = n > 0 ? ENOMEM : EINVAL;
        return NULL;
    }
    return ans;
}

bool
win32_read_shared_memory(const char *name, size_t offset, size_t sz, size_t max_to_read, char **data, size_t *data_sz) {
    *data = NULL;
    *data_sz = 0;
    WCHAR *wname = wide_from_utf8(name);
    if (!wname) return false;
    HANDLE mapping = OpenFileMappingW(FILE_MAP_READ, FALSE, wname);
    free(wname);
    if (!mapping) {
        set_errno_from_last_error();
        return false;
    }
    // Mapping all of it rather than from offset, as that would have to be a
    // multiple of the allocation granularity
    const char *view = MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, 0);
    if (!view) set_errno_from_last_error();
    CloseHandle(mapping); // the view keeps the object alive
    if (!view) return false;
    // A view is one region, as all its pages have the same protection
    MEMORY_BASIC_INFORMATION mbi;
    const size_t total = VirtualQuery(view, &mbi, sizeof(mbi)) ? mbi.RegionSize : 0;
    const size_t available = offset < total ? total - offset : 0;
    if (!sz || sz > available) sz = available;
    if (sz > max_to_read) sz = max_to_read;
    bool ok = true;
    if ((*data = malloc(sz ? sz : 1))) {
        if (sz) memcpy(*data, view + offset, sz);
        *data_sz = sz;
    } else {
        errno = ENOMEM;
        ok = false;
    }
    UnmapViewOfFile(view);
    return ok;
}

// Ids {{{
// Ids are offset from the file descriptors of the C runtime, so that using
// one as the other fails rather than doing something else
#define FD_BASE 0x10000
#define MAX_IDS 4096

typedef enum { FREE, WAKEUP, SIGNALS, PIPE } Kind;
typedef struct Loop Loop;
typedef struct Pipe Pipe;
typedef struct {
    Kind kind;
    void *obj;
} Entry;

static Entry ids[MAX_IDS];
static SRWLOCK ids_lock = SRWLOCK_INIT;

static int
add_id(Kind kind, void *obj) {
    int ans = -1;
    AcquireSRWLockExclusive(&ids_lock);
    for (int i = 0; i < MAX_IDS; i++) {
        if (ids[i].kind == FREE) {
            ids[i] = (Entry){kind, obj};
            ans = FD_BASE + i;
            break;
        }
    }
    ReleaseSRWLockExclusive(&ids_lock);
    if (ans < 0) errno = EMFILE;
    return ans;
}

static void
remove_id(int fd) {
    AcquireSRWLockExclusive(&ids_lock);
    if (fd >= FD_BASE && fd < FD_BASE + MAX_IDS) ids[fd - FD_BASE] = (Entry){FREE, NULL};
    ReleaseSRWLockExclusive(&ids_lock);
}

static Entry
lookup(int fd) {
    Entry ans = {FREE, NULL};
    AcquireSRWLockShared(&ids_lock);
    if (fd >= FD_BASE && fd < FD_BASE + MAX_IDS) ans = ids[fd - FD_BASE];
    ReleaseSRWLockShared(&ids_lock);
    return ans;
}

static void *
lookup_kind(int fd, Kind kind) {
    const Entry e = lookup(fd);
    if (e.kind != kind) {
        errno = EBADF;
        return NULL;
    }
    return e.obj;
}

bool
win32_is_loop_fd(int fd) {
    return lookup(fd).kind != FREE;
}
// }}}

// Loops and signals {{{
struct Loop {
    HANDLE iocp;
    int wakeup_fd, signal_fd;
    // A wakeup packet was posted and not yet received, so that wakeups are not queued up
    volatile LONG wakeup_posted, signals_posted;
    bool woken; // a wakeup was received and not drained
    CRITICAL_SECTION signals_lock;
    siginfo_t signals[64];
    size_t num_signals;
    size_t pipes_closing; // closed with I/O pending, freed when it completes
};

static int signal_targets[32]; // the signal source each signal is delivered to
static SRWLOCK signals_lock = SRWLOCK_INIT;
static bool ctrl_handler_installed;

bool
win32_loop_create(int *wakeup_fd, int *signal_fd) {
    Loop *l = calloc(1, sizeof(Loop));
    if (!l) {
        errno = ENOMEM;
        return false;
    }
    if (!(l->iocp = CreateIoCompletionPort(INVALID_HANDLE_VALUE, NULL, 0, 1))) {
        set_errno_from_last_error();
        free(l);
        return false;
    }
    InitializeCriticalSection(&l->signals_lock);
    l->wakeup_fd = add_id(WAKEUP, l);
    l->signal_fd = add_id(SIGNALS, l);
    if (l->wakeup_fd < 0 || l->signal_fd < 0) {
        if (l->wakeup_fd >= 0) remove_id(l->wakeup_fd);
        if (l->signal_fd >= 0) remove_id(l->signal_fd);
        CloseHandle(l->iocp);
        DeleteCriticalSection(&l->signals_lock);
        free(l);
        return false;
    }
    *wakeup_fd = l->wakeup_fd;
    *signal_fd = l->signal_fd;
    return true;
}

void
win32_wakeup(int wakeup_fd) {
    Loop *l = lookup_kind(wakeup_fd, WAKEUP);
    if (l && !InterlockedExchange(&l->wakeup_posted, 1)) PostQueuedCompletionStatus(l->iocp, 0, (ULONG_PTR)wakeup_fd, NULL);
}

void
win32_drain(int fd) {
    Loop *l = lookup_kind(fd, WAKEUP);
    if (l) l->woken = false;
}

static BOOL WINAPI
on_console_ctrl(DWORD event) {
    int signo;
    switch (event) {
        case CTRL_C_EVENT:
        case CTRL_BREAK_EVENT: signo = SIGINT; break;
        case CTRL_CLOSE_EVENT: signo = SIGHUP; break;
        default: signo = SIGTERM; break; // logoff and shutdown
    }
    AcquireSRWLockShared(&signals_lock);
    const bool handled = signal_targets[signo] != 0;
    ReleaseSRWLockShared(&signals_lock);
    if (handled) win32_raise_signal(signo, 0, 0);
    return handled;
}

void
win32_handle_signals(int signal_fd, const int *signals, size_t count) {
    AcquireSRWLockExclusive(&signals_lock);
    for (size_t i = 0; i < count; i++) {
        if (signals[i] > 0 && signals[i] < (int)(sizeof(signal_targets) / sizeof(signal_targets[0]))) signal_targets[signals[i]] = signal_fd;
    }
    const bool install = !ctrl_handler_installed;
    ctrl_handler_installed = true;
    ReleaseSRWLockExclusive(&signals_lock);
    if (install) SetConsoleCtrlHandler(on_console_ctrl, TRUE);
}

void
win32_stop_handling_signals(int signal_fd) {
    AcquireSRWLockExclusive(&signals_lock);
    for (size_t i = 0; i < sizeof(signal_targets) / sizeof(signal_targets[0]); i++) {
        if (signal_targets[i] == signal_fd) signal_targets[i] = 0;
    }
    ReleaseSRWLockExclusive(&signals_lock);
}

void
win32_raise_signal(int signo, pid_t pid, int status) {
    if (signo <= 0 || signo >= (int)(sizeof(signal_targets) / sizeof(signal_targets[0]))) return;
    AcquireSRWLockShared(&signals_lock);
    const int fd = signal_targets[signo];
    ReleaseSRWLockShared(&signals_lock);
    Loop *l = fd ? lookup_kind(fd, SIGNALS) : NULL;
    if (!l) return;
    EnterCriticalSection(&l->signals_lock);
    if (l->num_signals < sizeof(l->signals) / sizeof(l->signals[0])) {
        l->signals[l->num_signals++] = (siginfo_t){.si_signo = signo, .si_pid = pid, .si_status = status};
    }
    LeaveCriticalSection(&l->signals_lock);
    if (!InterlockedExchange(&l->signals_posted, 1)) PostQueuedCompletionStatus(l->iocp, 0, (ULONG_PTR)fd, NULL);
}

size_t
win32_read_signals(int signal_fd, siginfo_t *ans, size_t max) {
    Loop *l = lookup_kind(signal_fd, SIGNALS);
    if (!l) return 0;
    EnterCriticalSection(&l->signals_lock);
    const size_t n = l->num_signals < max ? l->num_signals : max;
    memcpy(ans, l->signals, n * sizeof(siginfo_t));
    memmove(l->signals, l->signals + n, (l->num_signals - n) * sizeof(siginfo_t));
    l->num_signals -= n;
    LeaveCriticalSection(&l->signals_lock);
    return n;
}

static size_t
pending_signals(Loop *l) {
    EnterCriticalSection(&l->signals_lock);
    const size_t ans = l->num_signals;
    LeaveCriticalSection(&l->signals_lock);
    return ans;
}
// }}}

// Pipes {{{
struct Pipe {
    HANDLE output, input; // the output of the child is read from output, its input written to input
    Loop *loop;           // the loop the handles are bound to, NULL until first polled
    // A pending read of zero bytes completes when output is available
    OVERLAPPED zero_read, read, write;
    bool zero_read_pending, write_pending, readable, eof, write_failed, closed;
    size_t stray_reads; // reads that did not complete at once, their packets are ignored
    // Data to be written to the child. The first write_in_flight bytes are being
    // written and must not move, more can be added after them.
    char write_buf[64 * 1024];
    DWORD write_used, write_in_flight;
};

static bool
create_pipe(HANDLE *ours, HANDLE *theirs, bool ours_reads) {
    static volatile LONG counter;
    WCHAR name[128];
    unsigned rnd = 0;
    rand_s(&rnd);
    swprintf(
        name, sizeof(name) / sizeof(name[0]), L"\\\\.\\pipe\\kitty-%lu-%ld-%08x", GetCurrentProcessId(), InterlockedIncrement(&counter), rnd);
    // One instance only, created first and connected to at once, so that no
    // other program can connect to it
    *ours = CreateNamedPipeW(
        name, (ours_reads ? PIPE_ACCESS_INBOUND : PIPE_ACCESS_OUTBOUND) | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
        PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, 1, 128 * 1024, 128 * 1024, 0, NULL);
    if (*ours == INVALID_HANDLE_VALUE) {
        set_errno_from_last_error();
        return false;
    }
    *theirs = CreateFileW(name, ours_reads ? GENERIC_WRITE : GENERIC_READ, 0, NULL, OPEN_EXISTING, 0, NULL);
    if (*theirs == INVALID_HANDLE_VALUE) {
        set_errno_from_last_error();
        CloseHandle(*ours);
        return false;
    }
    return true;
}

int
win32_pty_pipes(void **conpty_input, void **conpty_output) {
    Pipe *p = calloc(1, sizeof(Pipe));
    if (!p) {
        errno = ENOMEM;
        return -1;
    }
    HANDLE their_input, their_output;
    if (!create_pipe(&p->output, &their_output, true)) {
        free(p);
        return -1;
    }
    if (!create_pipe(&p->input, &their_input, false)) {
        CloseHandle(p->output);
        CloseHandle(their_output);
        free(p);
        return -1;
    }
    const int fd = add_id(PIPE, p);
    if (fd < 0) {
        CloseHandle(p->output);
        CloseHandle(p->input);
        CloseHandle(their_output);
        CloseHandle(their_input);
        free(p);
        return -1;
    }
    *conpty_input = their_input;
    *conpty_output = their_output;
    return fd;
}

static bool
bind_pipe(Pipe *p, Loop *l) {
    // Packets for pipes have the pipe as key and their OVERLAPPED, those for
    // wakeups and signals have the id of the source and no OVERLAPPED
    HANDLE handles[] = {p->output, p->input};
    for (int i = 0; i < 2; i++) {
        if (!CreateIoCompletionPort(handles[i], l->iocp, (ULONG_PTR)p, 0) ||
            !SetFileCompletionNotificationModes(handles[i], FILE_SKIP_COMPLETION_PORT_ON_SUCCESS | FILE_SKIP_SET_EVENT_ON_HANDLE)) {
            set_errno_from_last_error();
            return false;
        }
    }
    p->loop = l;
    return true;
}

static void
want_readable(Pipe *p) {
    if (p->zero_read_pending || p->readable || p->eof) return;
    static char unused;
    memset(&p->zero_read, 0, sizeof(p->zero_read));
    if (ReadFile(p->output, &unused, 0, NULL, &p->zero_read)) p->readable = true; // no packet, as it completed at once
    else if (GetLastError() == ERROR_IO_PENDING) p->zero_read_pending = true;
    else p->eof = true; // ERROR_BROKEN_PIPE, ConPTY was closed
}

static void
start_writes(Pipe *p) {
    while (!p->write_pending && p->write_used && !p->write_failed) {
        p->write_in_flight = p->write_used;
        memset(&p->write, 0, sizeof(p->write));
        DWORD n = 0;
        if (WriteFile(p->input, p->write_buf, p->write_in_flight, &n, &p->write)) {
            // completed at once, without a packet
            memmove(p->write_buf, p->write_buf + n, p->write_used - n);
            p->write_used -= n;
            p->write_in_flight = 0;
        } else if (GetLastError() == ERROR_IO_PENDING) {
            if (p->loop) p->write_pending = true;
            else {
                // Not bound to a loop yet, so there will be no packet to say when it is done
                if (!GetOverlappedResult(p->input, &p->write, &n, TRUE)) p->write_failed = true;
                memmove(p->write_buf, p->write_buf + n, p->write_used - n);
                p->write_used -= n;
                p->write_in_flight = 0;
            }
        } else p->write_failed = true;
        if (p->write_failed) p->write_used = p->write_in_flight = 0;
    }
}

static void
free_pipe(Pipe *p) {
    free(p);
}

ssize_t
win32_pipe_read(int fd, void *buf, size_t n) {
    Pipe *p = lookup_kind(fd, PIPE);
    if (!p) return -1;
    if (p->eof) return 0;
    DWORD avail = 0, got = 0;
    if (!PeekNamedPipe(p->output, NULL, 0, NULL, &avail, NULL)) {
        p->eof = true; // ERROR_BROKEN_PIPE, ConPTY was closed
        p->readable = false;
        return 0;
    }
    if (!avail) {
        p->readable = false;
        errno = EAGAIN;
        return -1;
    }
    const DWORD want = avail < n ? avail : (DWORD)(n > 0x40000000 ? 0x40000000 : n);
    memset(&p->read, 0, sizeof(p->read));
    if (!ReadFile(p->output, buf, want, &got, &p->read)) {
        if (GetLastError() != ERROR_IO_PENDING) {
            set_errno_from_last_error();
            return -1;
        }
        // Not expected, as the data is there
        if (p->loop) p->stray_reads++;
        if (!GetOverlappedResult(p->output, &p->read, &got, TRUE)) {
            set_errno_from_last_error();
            return -1;
        }
    }
    p->readable = got < avail;
    return got;
}

ssize_t
win32_pipe_write(int fd, const void *buf, size_t n) {
    Pipe *p = lookup_kind(fd, PIPE);
    if (!p) return -1;
    if (p->write_failed) {
        errno = EPIPE;
        return -1;
    }
    const size_t space = sizeof(p->write_buf) - p->write_used;
    if (!space) {
        errno = EAGAIN;
        return -1;
    }
    const size_t m = n < space ? n : space;
    memcpy(p->write_buf + p->write_used, buf, m);
    p->write_used += m;
    start_writes(p);
    return m;
}

int
win32_pipe_close(int fd) {
    Pipe *p = lookup_kind(fd, PIPE);
    if (!p) return -1;
    remove_id(fd);
    // Closing the handles cancels pending I/O, its packets still arrive and
    // refer to the pipe, so it is freed once they have
    CloseHandle(p->output);
    CloseHandle(p->input);
    if (p->zero_read_pending || p->write_pending || p->stray_reads) {
        p->closed = true;
        p->loop->pipes_closing++;
    } else free_pipe(p);
    return 0;
}

static void
on_pipe_packet(Pipe *p, const OVERLAPPED_ENTRY *e) {
    const bool ok = e->lpOverlapped->Internal == 0;
    if (e->lpOverlapped == &p->zero_read) {
        p->zero_read_pending = false;
        if (ok) p->readable = true;
        else p->eof = true;
    } else if (e->lpOverlapped == &p->write) {
        p->write_pending = false;
        if (ok) {
            const DWORD n = e->dwNumberOfBytesTransferred;
            memmove(p->write_buf, p->write_buf + n, p->write_used - n);
            p->write_used -= n;
            p->write_in_flight = 0;
            if (!p->closed) start_writes(p);
        } else {
            p->write_failed = true;
            p->write_used = p->write_in_flight = 0;
        }
    } else if (e->lpOverlapped == &p->read && p->stray_reads) p->stray_reads--;
    if (p->closed && !p->zero_read_pending && !p->write_pending && !p->stray_reads) {
        p->loop->pipes_closing--;
        free_pipe(p);
    }
}
// }}}

// Polling {{{
static void
on_packets(Loop *l, DWORD timeout_ms) {
    OVERLAPPED_ENTRY entries[64];
    ULONG n = 0;
    if (!GetQueuedCompletionStatusEx(l->iocp, entries, sizeof(entries) / sizeof(entries[0]), &n, timeout_ms, FALSE)) return;
    for (ULONG i = 0; i < n; i++) {
        const OVERLAPPED_ENTRY *e = entries + i;
        if (e->lpOverlapped) on_pipe_packet((Pipe *)e->lpCompletionKey, e);
        else if ((int)e->lpCompletionKey == l->wakeup_fd) {
            InterlockedExchange(&l->wakeup_posted, 0);
            l->woken = true;
        } else if ((int)e->lpCompletionKey == l->signal_fd) InterlockedExchange(&l->signals_posted, 0);
    }
}

static int
poll_result(Loop *l, struct pollfd *fds, size_t count) {
    int ans = 0;
    for (size_t i = 0; i < count; i++) {
        struct pollfd *f = fds + i;
        f->revents = 0;
        if (f->fd < 0) continue;
        const Entry e = lookup(f->fd);
        switch (e.kind) {
            case FREE: f->revents = POLLNVAL; break;
            case WAKEUP:
                if (e.obj != l) f->revents = POLLNVAL;
                else if (l->woken) f->revents = POLLIN & f->events;
                break;
            case SIGNALS:
                if (e.obj != l) f->revents = POLLNVAL;
                else if (pending_signals(l)) f->revents = POLLIN & f->events;
                break;
            case PIPE: {
                Pipe *p = e.obj;
                if (p->loop != l) f->revents = POLLNVAL;
                else {
                    if ((f->events & POLLIN) && (p->readable || p->eof)) f->revents |= POLLIN;
                    if (p->eof) f->revents |= POLLHUP;
                    if ((f->events & POLLOUT) && !p->write_failed && p->write_used < sizeof(p->write_buf)) f->revents |= POLLOUT;
                    if (p->write_failed) f->revents |= POLLERR;
                }
                break;
            }
        }
        if (f->revents) ans++;
    }
    return ans;
}

int
win32_poll(struct pollfd *fds, size_t count, int64_t timeout) {
    Loop *l = NULL;
    for (size_t i = 0; i < count && !l; i++) {
        const Entry e = lookup(fds[i].fd);
        if (e.kind == WAKEUP || e.kind == SIGNALS) l = e.obj;
    }
    if (!l) {
        errno = EINVAL;
        return -1;
    }
    for (size_t i = 0; i < count; i++) {
        if (fds[i].fd < 0) continue;
        const Entry e = lookup(fds[i].fd);
        if (e.kind != PIPE) continue;
        Pipe *p = e.obj;
        if (!p->loop && !bind_pipe(p, l)) return -1;
        if (p->loop == l && (fds[i].events & POLLIN)) want_readable(p);
    }
    int ready = poll_result(l, fds, count);
    DWORD ms = 0;
    if (!ready) ms = timeout < 0 ? INFINITE : (DWORD)((timeout + 999999) / 1000000);
    // Packets are collected even when something is ready, so that they do not pile up
    on_packets(l, ms);
    return poll_result(l, fds, count);
}

void
win32_loop_destroy(int wakeup_fd) {
    Loop *l = lookup_kind(wakeup_fd, WAKEUP);
    if (!l) return;
    win32_stop_handling_signals(l->signal_fd);
    remove_id(l->wakeup_fd);
    remove_id(l->signal_fd);
    // Wait for the packets of closed pipes, which refer to them
    for (int i = 0; i < 50 && l->pipes_closing; i++) on_packets(l, 100);
    CloseHandle(l->iocp);
    DeleteCriticalSection(&l->signals_lock);
    free(l);
}
// }}}
