/*
 * Distributed under terms of the GPL3 license.
 */

#define WIN32_LEAN_AND_MEAN
#define COBJMACROS
#include "win32.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <windows.h>
#include <tlhelp32.h>
#include <winternl.h>
#include <mmsystem.h>
#include <shellapi.h>
#include <aclapi.h>
#include <psapi.h>
#include <shobjidl.h>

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

static void set_error_message(const char *what, DWORD code);

bool
win32_memory_of_process(unsigned long pid, size_t *ans) {
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) {
        set_error_message("OpenProcess() failed", GetLastError());
        return false;
    }
    PROCESS_MEMORY_COUNTERS_EX pmc = {.cb = sizeof(pmc)};
    const BOOL ok = K32GetProcessMemoryInfo(h, (PROCESS_MEMORY_COUNTERS *)&pmc, sizeof(pmc));
    const DWORD err = GetLastError();
    CloseHandle(h);
    if (!ok) {
        set_error_message("GetProcessMemoryInfo() failed", err);
        return false;
    }
    *ans = pmc.PrivateUsage;
    return true;
}

bool
win32_kernel_object_owned_by_current_user(void *handle) {
    PSID owner = NULL;
    PSECURITY_DESCRIPTOR sd = NULL;
    if (GetSecurityInfo((HANDLE)handle, SE_KERNEL_OBJECT, OWNER_SECURITY_INFORMATION, &owner, NULL, NULL, NULL, &sd) != ERROR_SUCCESS) return false;
    bool ok = false;
    HANDLE token;
    if (owner && OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) {
        union {
            TOKEN_USER user;
            TOKEN_OWNER owner;
            char buf[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE];
        } info;
        DWORD len;
        if (GetTokenInformation(token, TokenUser, &info, sizeof(info), &len) && EqualSid(owner, info.user.User.Sid)) ok = true;
        else if (GetTokenInformation(token, TokenOwner, &info, sizeof(info), &len) && EqualSid(owner, info.owner.Owner)) ok = true;
        CloseHandle(token);
    }
    LocalFree(sd);
    return ok;
}

int
win32_encode_key_event(unsigned vk, unsigned scancode, bool extended, unsigned utf16_unit, bool down, unsigned repeat, char *output, size_t sz) {
    unsigned state = extended ? ENHANCED_KEY : 0;
#define S(key, flag) \
    if (GetKeyState(key) & 0x8000) state |= flag;
    S(VK_RMENU, RIGHT_ALT_PRESSED) S(VK_LMENU, LEFT_ALT_PRESSED) S(VK_RCONTROL, RIGHT_CTRL_PRESSED) S(VK_LCONTROL, LEFT_CTRL_PRESSED);
    S(VK_SHIFT, SHIFT_PRESSED);
#undef S
#define T(key, flag) \
    if (GetKeyState(key) & 1) state |= flag;
    T(VK_NUMLOCK, NUMLOCK_ON) T(VK_SCROLL, SCROLLLOCK_ON) T(VK_CAPITAL, CAPSLOCK_ON);
#undef T
    const int n = snprintf(output, sz, "\x1b[%u;%u;%u;%u;%u;%u_", vk, scancode, utf16_unit, down ? 1 : 0, state, repeat ? repeat : 1);
    return n > 0 && (size_t)n < sz ? n : 0;
}

void
win32_play_sound(const char *path) {
    WCHAR wpath[MAX_PATH * 2];
    if (path && MultiByteToWideChar(CP_UTF8, 0, path, -1, wpath, sizeof(wpath) / sizeof(wpath[0])) &&
        PlaySoundW(wpath, NULL, SND_FILENAME | SND_ASYNC | SND_NODEFAULT))
        return;
    MessageBeep(MB_OK);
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

static void CALLBACK
on_signal_event(void *signo, BOOLEAN timed_out) {
    (void)timed_out;
    win32_raise_signal((int)(intptr_t)signo, 0, 0);
}

// Lets other processes raise signo in kitty, by setting the event named
// Local\kitty-signal-<pid>-<signo>, as they send SIGUSR1 to kitty to make it
// reload its config on other platforms. Called with signals_lock held.
static void
watch_signal_event(int signo) {
    static HANDLE events[sizeof(signal_targets) / sizeof(signal_targets[0])];
    if (events[signo]) return;
    wchar_t name[64];
    swprintf(name, sizeof(name) / sizeof(name[0]), L"Local\\kitty-signal-%lu-%d", GetCurrentProcessId(), signo);
    HANDLE event = CreateEventW(NULL, FALSE, FALSE, name);
    if (!event) return;
    HANDLE wait;
    if (!RegisterWaitForSingleObject(&wait, event, on_signal_event, (void *)(intptr_t)signo, INFINITE, WT_EXECUTEDEFAULT)) {
        CloseHandle(event);
        return;
    }
    events[signo] = event;
}

void
win32_handle_signals(int signal_fd, const int *signals, size_t count) {
    AcquireSRWLockExclusive(&signals_lock);
    for (size_t i = 0; i < count; i++) {
        if (signals[i] > 0 && signals[i] < (int)(sizeof(signal_targets) / sizeof(signal_targets[0]))) {
            signal_targets[signals[i]] = signal_fd;
            if (signals[i] == SIGUSR1 || signals[i] == SIGUSR2) watch_signal_event(signals[i]);
        }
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
    void *pc;             // the ConPTY of the child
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
    swprintf(name, sizeof(name) / sizeof(name[0]), L"\\\\.\\pipe\\kitty-%lu-%ld-%08x", GetCurrentProcessId(), InterlockedIncrement(&counter), rnd);
    // One instance only, created first and connected to at once, so that no
    // other program can connect to it
    *ours = CreateNamedPipeW(
        name,
        (ours_reads ? PIPE_ACCESS_INBOUND : PIPE_ACCESS_OUTBOUND) | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
        PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
        1,
        1024 * 1024,
        1024 * 1024,
        0,
        NULL);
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

static void close_conpty(void *pc);

int
win32_pipe_close(int fd) {
    Pipe *p = lookup_kind(fd, PIPE);
    if (!p) return -1;
    remove_id(fd);
    // Closing the handles cancels pending I/O, its packets still arrive and
    // refer to the pipe, so it is freed once they have. The pipes are closed
    // first, so that ConPTY does not wait to write output nobody reads.
    CloseHandle(p->output);
    CloseHandle(p->input);
    if (p->pc) close_conpty(p->pc);
    p->pc = NULL;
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

// Children in ConPTY {{{
typedef HRESULT(WINAPI *CreatePseudoConsoleFunc)(COORD, HANDLE, HANDLE, DWORD, void **);
typedef HRESULT(WINAPI *ResizePseudoConsoleFunc)(void *, COORD);
typedef void(WINAPI *ClosePseudoConsoleFunc)(void *);
static struct {
    CreatePseudoConsoleFunc create;
    ResizePseudoConsoleFunc resize;
    ClosePseudoConsoleFunc close;
    DWORD error;
} conpty;
static INIT_ONCE conpty_once = INIT_ONCE_STATIC_INIT;
static _Thread_local char error_message[1024];

static void
set_error_message(const char *what, DWORD code) {
    WCHAR buf[512] = {0};
    if (!FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, NULL, code, 0, buf, sizeof(buf) / sizeof(buf[0]), NULL)) buf[0] = 0;
    for (size_t n = wcslen(buf); n && (buf[n - 1] == L'\r' || buf[n - 1] == L'\n' || buf[n - 1] == L'.'); n--) buf[n - 1] = 0;
    char msg[512] = {0};
    WideCharToMultiByte(CP_UTF8, 0, buf, -1, msg, sizeof(msg), NULL, NULL);
    snprintf(error_message, sizeof(error_message), "%s: %s (Windows error code: 0x%lx)", what, msg, (unsigned long)code);
}

const char *
win32_last_error_message(void) {
    return error_message;
}

static BOOL CALLBACK
load_conpty(INIT_ONCE *once, void *param, void **ctx) {
    (void)once;
    (void)param;
    (void)ctx;
    // kitty always uses its own copy of ConPTY, in a folder conpty next to the
    // module with this code. The ConPTY of Windows is too old in many of the
    // versions kitty supports, loses graphics, reorders output and is slow.
    WCHAR path[MAX_PATH + 32];
    HMODULE self = NULL;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCWSTR)(void *)load_conpty, &self)) {
        conpty.error = GetLastError();
        return TRUE;
    }
    const DWORD n = GetModuleFileNameW(self, path, MAX_PATH);
    if (!n || n >= MAX_PATH) {
        conpty.error = n ? ERROR_FILENAME_EXCED_RANGE : GetLastError();
        return TRUE;
    }
    WCHAR *sep = wcsrchr(path, L'\\');
    wcscpy(sep ? sep + 1 : path, L"conpty\\conpty.dll");
    // conpty.dll runs the OpenConsole.exe next to it
    HMODULE m = LoadLibraryExW(path, NULL, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!m) {
        conpty.error = GetLastError();
        return TRUE;
    }
    conpty.create = (CreatePseudoConsoleFunc)(void *)GetProcAddress(m, "CreatePseudoConsole");
    conpty.resize = (ResizePseudoConsoleFunc)(void *)GetProcAddress(m, "ResizePseudoConsole");
    conpty.close = (ClosePseudoConsoleFunc)(void *)GetProcAddress(m, "ClosePseudoConsole");
    if (!conpty.create || !conpty.resize || !conpty.close) {
        conpty.error = ERROR_PROC_NOT_FOUND;
        conpty.create = NULL;
    }
    return TRUE;
}

static DWORD WINAPI
close_conpty_in_pool(void *pc) {
    conpty.close(pc);
    return 0;
}

static void
close_conpty(void *pc) {
    if (!QueueUserWorkItem(close_conpty_in_pool, pc, WT_EXECUTEDEFAULT)) conpty.close(pc);
}

void
win32_pty_hangup(int pty_fd) {
    Pipe *p = lookup_kind(pty_fd, PIPE);
    if (p && p->pc) {
        close_conpty(p->pc);
        p->pc = NULL;
    }
}

bool
win32_pty_resize(int pty_fd, unsigned cols, unsigned rows) {
    Pipe *p = lookup_kind(pty_fd, PIPE);
    if (!p) return false;
    if (!p->pc) return true;
    const HRESULT hr = conpty.resize(p->pc, (COORD){(SHORT)(cols > 32767 ? 32767 : cols), (SHORT)(rows > 32767 ? 32767 : rows)});
    if (FAILED(hr)) {
        set_error_message("ResizePseudoConsole() failed", (DWORD)hr);
        errno = EINVAL;
        return false;
    }
    return true;
}

// Exited children, until reaped
typedef struct {
    HANDLE process;
    pid_t pid;
} Running;
static struct {
    pid_t pid;
    int status;
} exited[256];
static size_t num_exited;
static SRWLOCK exited_lock = SRWLOCK_INIT;

static void CALLBACK
on_child_exit(PTP_CALLBACK_INSTANCE instance, void *data, PTP_WAIT wait, TP_WAIT_RESULT result) {
    (void)instance;
    (void)result;
    Running *r = data;
    DWORD code = 0;
    GetExitCodeProcess(r->process, &code);
    // Reported as a POSIX wait status, as kitty decodes the statuses it gets
    // with os.waitstatus_to_exitcode() and the like, and programs report them
    // with OSC 7501. Larger codes, such as the NTSTATUS of a crash, mean
    // failure, which their low byte might not.
    const int status = (code > 255 ? 255 : (int)code) << 8;
    AcquireSRWLockExclusive(&exited_lock);
    if (num_exited < sizeof(exited) / sizeof(exited[0])) {
        exited[num_exited].pid = r->pid;
        exited[num_exited++].status = status;
    }
    ReleaseSRWLockExclusive(&exited_lock);
    win32_raise_signal(SIGCHLD, r->pid, status);
    CloseThreadpoolWait(wait); // freed once this callback returns
    CloseHandle(r->process);
    free(r);
}

bool
win32_watch_process(unsigned long pid, bool *already_gone) {
    *already_gone = false;
    HANDLE h = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) {
        const DWORD code = GetLastError();
        // There is no process with the pid, it exited and no handle to it is left
        if (code == ERROR_INVALID_PARAMETER) {
            *already_gone = true;
            return true;
        }
        set_error_message("OpenProcess() failed", code);
        errno = code == ERROR_ACCESS_DENIED ? EPERM : EINVAL;
        return false;
    }
    Running *r = calloc(1, sizeof(Running));
    PTP_WAIT wait = r ? CreateThreadpoolWait(on_child_exit, r, NULL) : NULL;
    if (!wait) {
        set_error_message("Failed to watch for the exit of the process", r ? GetLastError() : ERROR_OUTOFMEMORY);
        free(r);
        CloseHandle(h);
        errno = ENOMEM;
        return false;
    }
    r->process = h;
    r->pid = (pid_t)pid;
    SetThreadpoolWait(wait, h, NULL);
    return true;
}

pid_t
win32_reap_child(int *status) {
    pid_t ans = 0;
    AcquireSRWLockExclusive(&exited_lock);
    if (num_exited) {
        ans = exited[0].pid;
        *status = exited[0].status;
        memmove(exited, exited + 1, --num_exited * sizeof(exited[0]));
    }
    ReleaseSRWLockExclusive(&exited_lock);
    return ans;
}

static WCHAR *
to_wide(const char *s) {
    const int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, -1, NULL, 0);
    if (n <= 0) return NULL;
    WCHAR *ans = malloc(n * sizeof(WCHAR));
    if (ans) MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, -1, ans, n);
    return ans;
}

typedef struct {
    WCHAR *data;
    size_t len, capacity;
    bool failed;
} WBuf;

static void
wappend(WBuf *b, const WCHAR *s, size_t n) {
    if (b->failed) return;
    if (b->len + n + 2 > b->capacity) {
        const size_t cap = (b->len + n + 2) * 2;
        WCHAR *d = realloc(b->data, cap * sizeof(WCHAR));
        if (!d) {
            b->failed = true;
            return;
        }
        b->data = d;
        b->capacity = cap;
    }
    memcpy(b->data + b->len, s, n * sizeof(WCHAR));
    b->len += n;
    b->data[b->len] = 0;
}

// Quotes an argument as CommandLineToArgvW() and the C runtime parse it
static void
append_quoted(WBuf *b, const WCHAR *arg) {
    if (*arg && !wcspbrk(arg, L" \t\n\v\"")) {
        wappend(b, arg, wcslen(arg));
        return;
    }
    wappend(b, L"\"", 1);
    for (const WCHAR *c = arg;; c++) {
        size_t backslashes = 0;
        while (*c == L'\\') {
            c++;
            backslashes++;
        }
        if (!*c) {
            // doubled, as the closing quote follows them
            for (size_t i = 0; i < backslashes * 2; i++) wappend(b, L"\\", 1);
            break;
        }
        if (*c == L'"') {
            for (size_t i = 0; i < backslashes * 2 + 1; i++) wappend(b, L"\\", 1);
        } else {
            for (size_t i = 0; i < backslashes; i++) wappend(b, L"\\", 1);
        }
        wappend(b, c, 1);
    }
    wappend(b, L"\"", 1);
}

// Batch files {{{
// CreateProcessW() runs batch files with cmd.exe, which interprets characters
// such as & and % in their arguments, so a file name or URL given to an
// editor that is a batch file, such as the code.cmd of VS Code, could run
// commands. So batch files are run with cmd.exe explicitly, with their
// arguments quoted for it, as Rust does, see make_bat_command_line() in
// library/std/src/sys/args/windows.rs.

static bool
is_batch_file(const WCHAR *path) {
    // Windows ignores the dots and spaces at the end of file names
    size_t n = wcslen(path);
    while (n && (path[n - 1] == L'.' || path[n - 1] == L' ')) n--;
    return n > 4 && (_wcsnicmp(path + n - 4, L".bat", 4) == 0 || _wcsnicmp(path + n - 4, L".cmd", 4) == 0);
}

static bool
append_batch_arg(WBuf *b, const WCHAR *arg) {
    if (wcspbrk(arg, L"\r\n")) {
        // cmd.exe ends the command line at them
        snprintf(error_message, sizeof(error_message), "Arguments of batch files cannot contain line breaks");
        return false;
    }
    const size_t len = wcslen(arg);
    // Quoted when empty, so that it is not dropped, and when it ends with a
    // backslash, for batch files that quote %~1 themselves
    bool quote = !len || arg[len - 1] == L'\\';
    for (const WCHAR *c = arg; *c && !quote; c++) {
        // All ASCII symbols are quoted, except those known to be safe
        if ((*c < 128 && !iswalnum(*c) && !wcschr(L"#$*+-./:?@\\_", *c)) || iswcntrl(*c)) quote = true;
    }
    if (quote) wappend(b, L"\"", 1);
    size_t backslashes = 0;
    for (const WCHAR *c = arg; *c; c++) {
        if (*c == L'\\') backslashes++;
        else {
            if (*c == L'"') {
                // The backslashes before a quote are doubled and the quote is doubled
                for (size_t i = 0; i < backslashes; i++) wappend(b, L"\\", 1);
                wappend(b, L"\"", 1);
            } else if (*c == L'%') {
                // %cd:~,% expands to nothing, which stops cmd.exe from
                // expanding a variable named by what follows
                wappend(b, L"%%cd:~,", 7);
            }
            backslashes = 0;
        }
        wappend(b, c, 1);
    }
    if (quote) {
        for (size_t i = 0; i < backslashes; i++) wappend(b, L"\\", 1);
        wappend(b, L"\"", 1);
    }
    return true;
}

// The command line that runs the batch file script with args, which ends
// with a NULL, and the path of cmd.exe as *application, to free(). Returns
// false with the error in win32_last_error_message() on failure.
static bool
batch_command_line(const WCHAR *script, const char *const *args, WBuf *cmdline, WCHAR **application) {
    // Windows file names cannot contain quotes or end with a backslash
    if (wcschr(script, L'"') || script[wcslen(script) - 1] == L'\\') {
        snprintf(error_message, sizeof(error_message), "The name of the batch file is not valid");
        return false;
    }
    WCHAR sysdir[MAX_PATH];
    const UINT n = GetSystemDirectoryW(sysdir, MAX_PATH - 16);
    if (!n || n >= MAX_PATH - 16) {
        set_error_message("GetSystemDirectoryW() failed", GetLastError());
        return false;
    }
    wcscpy(sysdir + n, L"\\cmd.exe");
    // /e:ON for the %cd:~,% above, the whole command is quoted once more
    static const WCHAR start[] = L"cmd.exe /e:ON /v:OFF /d /c \"\"";
    wappend(cmdline, start, wcslen(start));
    wappend(cmdline, script, wcslen(script));
    wappend(cmdline, L"\"", 1);
    for (const char *const *a = args; *a; a++) {
        WCHAR *w = to_wide(*a);
        if (!w) {
            set_error_message("An argument is not valid UTF-8", ERROR_NO_UNICODE_TRANSLATION);
            return false;
        }
        wappend(cmdline, L" ", 1);
        const bool ok = append_batch_arg(cmdline, w);
        free(w);
        if (!ok) return false;
    }
    wappend(cmdline, L"\"", 1);
    if (cmdline->failed || !(*application = _wcsdup(sysdir))) {
        set_error_message("Out of memory", ERROR_OUTOFMEMORY);
        return false;
    }
    return true;
}

bool
win32_batch_command_line(const char *program, const char *const *argv, wchar_t **application, wchar_t **cmdline) {
    *application = *cmdline = NULL;
    WCHAR *script = to_wide(program && *program ? program : argv[0]);
    if (!script) {
        set_error_message("The program is not valid UTF-8", ERROR_NO_UNICODE_TRANSLATION);
        return false;
    }
    bool ok = true;
    if (is_batch_file(script)) {
        WBuf b = {0};
        if ((ok = batch_command_line(script, argv + 1, &b, application))) *cmdline = b.data;
        else free(b.data);
    }
    free(script);
    return ok;
}
// }}}

// The parts of win32_spawn() that free memory on failure
typedef struct {
    WBuf cmdline, env;
    WCHAR *cwd, *exe;
    LPPROC_THREAD_ATTRIBUTE_LIST attrs;
    HANDLE their_input, their_output;
} SpawnData;

static void
free_spawn_data(SpawnData *d) {
    free(d->cmdline.data);
    free(d->env.data);
    free(d->cwd);
    free(d->exe);
    if (d->attrs) {
        DeleteProcThreadAttributeList(d->attrs);
        free(d->attrs);
    }
    if (d->their_input) CloseHandle(d->their_input);
    if (d->their_output) CloseHandle(d->their_output);
}

pid_t
win32_spawn(
    const char *exe,
    const char *const *argv,
    const char *cwd,
    const char *const *env,
    unsigned cols,
    unsigned rows,
    void *stdin_handle,
    void *extra_handle,
    bool inherit_cursor,
    int *pty_fd) {
    InitOnceExecuteOnce(&conpty_once, load_conpty, NULL, NULL);
    if (!conpty.create) {
        set_error_message("Failed to load conpty\\conpty.dll", conpty.error);
        errno = ENOENT;
        return -1;
    }
    if (!argv || !argv[0]) {
        snprintf(error_message, sizeof(error_message), "No command to run");
        errno = EINVAL;
        return -1;
    }
    SpawnData d = {0};
#define fail(msg, code, err)          \
    {                                 \
        set_error_message(msg, code); \
        free_spawn_data(&d);          \
        errno = err;                  \
        return -1;                    \
    }
    // cmd.exe as d.exe for batch files
    if (!win32_batch_command_line(exe, argv, &d.exe, &d.cmdline.data)) {
        free_spawn_data(&d);
        errno = EINVAL;
        return -1;
    }
    const bool is_batch = d.exe != NULL;
    for (const char *const *a = argv; *a && !is_batch; a++) {
        WCHAR *w = to_wide(*a);
        if (!w) fail("An argument is not valid UTF-8", ERROR_NO_UNICODE_TRANSLATION, EINVAL);
        if (a != argv) wappend(&d.cmdline, L" ", 1);
        append_quoted(&d.cmdline, w);
        free(w);
    }
    if (env) {
        for (const char *const *e = env; *e; e++) {
            WCHAR *w = to_wide(*e);
            if (!w) fail("An environment variable is not valid UTF-8", ERROR_NO_UNICODE_TRANSLATION, EINVAL);
            wappend(&d.env, w, wcslen(w) + 1); // with its terminating zero
            free(w);
        }
        wappend(&d.env, L"", 1); // the block ends with an empty string
    }
    if (cwd && *cwd && !(d.cwd = to_wide(cwd))) fail("The working directory is not valid UTF-8", ERROR_NO_UNICODE_TRANSLATION, EINVAL);
    if (!is_batch && exe && *exe && !(d.exe = to_wide(exe))) fail("The program is not valid UTF-8", ERROR_NO_UNICODE_TRANSLATION, EINVAL);
    if (d.cmdline.failed || d.env.failed) fail("Out of memory", ERROR_OUTOFMEMORY, ENOMEM);

    const int fd = win32_pty_pipes(&d.their_input, &d.their_output);
    if (fd < 0) fail("Failed to create the pipes for ConPTY", GetLastError(), errno);
    Pipe *p = lookup_kind(fd, PIPE);
    const HRESULT hr = conpty.create(
        (COORD){(SHORT)(cols > 32767 ? 32767 : cols), (SHORT)(rows > 32767 ? 32767 : rows)},
        d.their_input,
        d.their_output,
        inherit_cursor ? PSEUDOCONSOLE_INHERIT_CURSOR : 0,
        &p->pc);
    if (FAILED(hr)) {
        win32_pipe_close(fd);
        fail("CreatePseudoConsole() failed", (DWORD)hr, EIO);
    }
    // ConPTY has its own handles to the pipes now
    CloseHandle(d.their_input);
    CloseHandle(d.their_output);
    d.their_input = d.their_output = NULL;

    HANDLE inherited[2];
    DWORD num_inherited = 0;
    if (stdin_handle) inherited[num_inherited++] = stdin_handle;
    if (extra_handle) inherited[num_inherited++] = extra_handle;
    STARTUPINFOEXW si = {.StartupInfo.cb = sizeof(si)};
    // So that the child does not get the standard handles of kitty. When
    // no handles are inherited and all three are invalid, the child gets
    // handles to ConPTY for all of them. When handles are inherited it gets
    // them only for the NULL ones, the invalid ones stay invalid.
    si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    si.StartupInfo.hStdInput = si.StartupInfo.hStdOutput = si.StartupInfo.hStdError = INVALID_HANDLE_VALUE;
    if (num_inherited) {
        si.StartupInfo.hStdInput = stdin_handle;
        si.StartupInfo.hStdOutput = si.StartupInfo.hStdError = NULL;
    }
    const DWORD num_attrs = num_inherited ? 2 : 1;
    SIZE_T sz = 0;
    InitializeProcThreadAttributeList(NULL, num_attrs, 0, &sz);
    if (!(d.attrs = malloc(sz)) || !InitializeProcThreadAttributeList(d.attrs, num_attrs, 0, &sz)) {
        free(d.attrs);
        d.attrs = NULL;
        win32_pipe_close(fd);
        fail("InitializeProcThreadAttributeList() failed", GetLastError(), ENOMEM);
    }
    if (!UpdateProcThreadAttribute(d.attrs, 0, PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE, p->pc, sizeof(p->pc), NULL, NULL)) {
        win32_pipe_close(fd);
        fail("UpdateProcThreadAttribute() failed", GetLastError(), EIO);
    }
    // Of the handles of kitty, only these are inherited
    if (num_inherited && !UpdateProcThreadAttribute(d.attrs, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherited, num_inherited * sizeof(HANDLE), NULL, NULL)) {
        win32_pipe_close(fd);
        fail("UpdateProcThreadAttribute() failed", GetLastError(), EIO);
    }
    si.lpAttributeList = d.attrs;
    PROCESS_INFORMATION pi = {0};
    if (!CreateProcessW(
            d.exe,
            d.cmdline.data,
            NULL,
            NULL,
            num_inherited > 0,
            EXTENDED_STARTUPINFO_PRESENT | CREATE_UNICODE_ENVIRONMENT,
            env ? d.env.data : NULL,
            d.cwd,
            &si.StartupInfo,
            &pi)) {
        const DWORD code = GetLastError();
        win32_pipe_close(fd);
        char msg[256];
        snprintf(msg, sizeof(msg), "Failed to run %.200s", exe && *exe ? exe : argv[0]);
        fail(msg, code, code == ERROR_FILE_NOT_FOUND || code == ERROR_PATH_NOT_FOUND ? ENOENT : EIO);
    }
    CloseHandle(pi.hThread);
    Running *r = calloc(1, sizeof(Running));
    if (r) {
        r->process = pi.hProcess;
        r->pid = (pid_t)pi.dwProcessId;
    }
    // The handle is kept until the child exits, so that its id is not reused before it is reaped
    PTP_WAIT wait = r ? CreateThreadpoolWait(on_child_exit, r, NULL) : NULL;
    if (wait) SetThreadpoolWait(wait, pi.hProcess, NULL);
    else {
        const DWORD code = r ? GetLastError() : ERROR_OUTOFMEMORY;
        TerminateProcess(pi.hProcess, 1);
        CloseHandle(pi.hProcess);
        free(r);
        win32_pipe_close(fd);
        fail("Failed to watch for the exit of the child", code, EIO);
    }
#undef fail
    free_spawn_data(&d);
    *pty_fd = fd;
    return (pid_t)pi.dwProcessId;
}
// }}}

// Notifications {{{
#define NOTIFICATION_MESSAGE (WM_APP + 77)
static HWND notification_window = NULL;
static bool notification_icon_added = false;
static unsigned long long current_notification = 0;
static win32_notification_callback notification_callback = NULL;

static void
end_current_notification(int event) {
    const unsigned long long id = current_notification;
    current_notification = 0;
    if (id && notification_callback) notification_callback(id, event);
}

static LRESULT CALLBACK
notification_window_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
    if (msg == NOTIFICATION_MESSAGE) {
        switch (LOWORD(lparam)) { // with NOTIFYICON_VERSION_4
            case NIN_BALLOONUSERCLICK:
            case NIN_SELECT:
            case NIN_KEYSELECT: {
                // The click makes the shell the foreground process, which
                // Windows does not let kitty take the foreground from, unless
                // kitty shares its input state, while it focuses its window
                const DWORD me = GetCurrentThreadId();
                const HWND fg = GetForegroundWindow();
                const DWORD fg_thread = fg ? GetWindowThreadProcessId(fg, NULL) : 0;
                const bool attached = fg_thread && fg_thread != me && AttachThreadInput(me, fg_thread, TRUE);
                end_current_notification(WIN32_NOTIFICATION_ACTIVATED);
                if (attached) AttachThreadInput(me, fg_thread, FALSE);
            } break;
            case NIN_BALLOONTIMEOUT: end_current_notification(WIN32_NOTIFICATION_CLOSED); break;
        }
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wparam, lparam);
}

static HICON
app_icon(bool large) {
    // The icon of kitty.exe, see windows/kitty.rc, loaded once, as every
    // notification uses it and each load would create another icon
    static HICON icons[2];
    if (!icons[large]) {
        const int sz = GetSystemMetrics(large ? SM_CXICON : SM_CXSMICON);
        icons[large] = LoadImageW(GetModuleHandleW(NULL), MAKEINTRESOURCEW(1), IMAGE_ICON, sz, sz, LR_DEFAULTCOLOR);
        if (!icons[large]) icons[large] = LoadIconW(NULL, (LPCWSTR)IDI_APPLICATION);
    }
    return icons[large];
}

static bool
ensure_notification_icon(void) {
    if (!notification_window) {
        const WNDCLASSEXW wc = {
            .cbSize = sizeof(wc), .lpfnWndProc = notification_window_proc, .hInstance = GetModuleHandleW(NULL), .lpszClassName = L"kitty-notifications"};
        if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
            set_error_message("RegisterClassExW() failed", GetLastError());
            return false;
        }
        notification_window = CreateWindowExW(0, wc.lpszClassName, L"kitty notifications", 0, 0, 0, 0, 0, HWND_MESSAGE, NULL, wc.hInstance, NULL);
        if (!notification_window) {
            set_error_message("CreateWindowExW() failed", GetLastError());
            return false;
        }
    }
    if (!notification_icon_added) {
        NOTIFYICONDATAW nid = {
            .cbSize = sizeof(nid),
            .hWnd = notification_window,
            .uID = 1,
            .uFlags = NIF_ICON | NIF_TIP | NIF_MESSAGE | NIF_SHOWTIP,
            .uCallbackMessage = NOTIFICATION_MESSAGE,
            .hIcon = app_icon(false)};
        wcscpy(nid.szTip, L"kitty");
        if (!Shell_NotifyIconW(NIM_ADD, &nid)) {
            set_error_message("Shell_NotifyIconW(NIM_ADD) failed", GetLastError());
            return false;
        }
        nid.uVersion = NOTIFYICON_VERSION_4;
        Shell_NotifyIconW(NIM_SETVERSION, &nid);
        notification_icon_added = true;
    }
    return true;
}

static void
utf8_to_wide_truncated(const char *src, WCHAR *dest, size_t dest_sz) {
    dest[0] = 0;
    if (!src || !src[0]) return;
    WCHAR *w = wide_from_utf8(src);
    if (!w) return;
    wcsncpy(dest, w, dest_sz - 1);
    dest[dest_sz - 1] = 0;
    // Do not leave half of a surrogate pair at the end
    const size_t n = wcslen(dest);
    if (n && n == dest_sz - 1 && IS_HIGH_SURROGATE(dest[n - 1])) dest[n - 1] = 0;
    free(w);
}

bool
win32_show_notification(unsigned long long id, const char *title, const char *body, bool silent, bool low_urgency, win32_notification_callback callback) {
    notification_callback = callback;
    if (!ensure_notification_icon()) return false;
    NOTIFYICONDATAW nid = {
        .cbSize = sizeof(nid),
        .hWnd = notification_window,
        .uID = 1,
        .uFlags = NIF_INFO,
        .dwInfoFlags = NIIF_USER | NIIF_LARGE_ICON,
        .hBalloonIcon = app_icon(true)};
    // Windows shows no balloon without text
    if (!body || !body[0]) {
        body = title;
        title = "";
    }
    utf8_to_wide_truncated(title, nid.szInfoTitle, sizeof(nid.szInfoTitle) / sizeof(nid.szInfoTitle[0]));
    utf8_to_wide_truncated(body, nid.szInfo, sizeof(nid.szInfo) / sizeof(nid.szInfo[0]));
    if (!nid.szInfo[0]) wcscpy(nid.szInfo, L" ");
    if (silent) nid.dwInfoFlags |= NIIF_NOSOUND;
    if (low_urgency) nid.dwInfoFlags |= NIIF_RESPECT_QUIET_TIME;
    if (!Shell_NotifyIconW(NIM_MODIFY, &nid)) {
        set_error_message("Shell_NotifyIconW(NIM_MODIFY) failed", GetLastError());
        return false;
    }
    if (current_notification != id) end_current_notification(WIN32_NOTIFICATION_CLOSED); // replaced
    current_notification = id;
    return true;
}

void
win32_remove_notification_icon(void) {
    if (notification_icon_added) {
        NOTIFYICONDATAW nid = {.cbSize = sizeof(nid), .hWnd = notification_window, .uID = 1};
        Shell_NotifyIconW(NIM_DELETE, &nid);
        notification_icon_added = false;
    }
    current_notification = 0;
}
// }}}

// Taskbar progress {{{
bool
win32_set_taskbar_progress(void *hwnd, int state, unsigned percent) {
    static ITaskbarList3 *taskbar = NULL;
    static bool failed = false;
    if (!taskbar && !failed) {
        // COM is initialized on the main thread by GLFW, for drag and drop
        HRESULT hr = CoCreateInstance(&CLSID_TaskbarList, NULL, CLSCTX_INPROC_SERVER, &IID_ITaskbarList3, (void **)&taskbar);
        if (SUCCEEDED(hr) && FAILED(hr = ITaskbarList3_HrInit(taskbar))) {
            ITaskbarList3_Release(taskbar);
            taskbar = NULL;
        }
        if (!taskbar) {
            failed = true;
            set_error_message("Creating the taskbar list failed", (DWORD)hr);
            return false;
        }
    }
    if (!taskbar) return false;
    static const TBPFLAG flags[] = {
        [WIN32_PROGRESS_NONE] = TBPF_NOPROGRESS,
        [WIN32_PROGRESS_NORMAL] = TBPF_NORMAL,
        [WIN32_PROGRESS_ERROR] = TBPF_ERROR,
        [WIN32_PROGRESS_INDETERMINATE] = TBPF_INDETERMINATE,
        [WIN32_PROGRESS_PAUSED] = TBPF_PAUSED};
    if (state < 0 || state >= (int)(sizeof(flags) / sizeof(flags[0]))) state = WIN32_PROGRESS_NONE;
    // Fails until the taskbar button of the window has been created
    HRESULT hr = ITaskbarList3_SetProgressState(taskbar, (HWND)hwnd, flags[state]);
    if (SUCCEEDED(hr) && (state == WIN32_PROGRESS_NORMAL || state == WIN32_PROGRESS_ERROR || state == WIN32_PROGRESS_PAUSED))
        hr = ITaskbarList3_SetProgressValue(taskbar, (HWND)hwnd, percent > 100 ? 100 : percent, 100);
    if (FAILED(hr)) {
        set_error_message("Setting the progress in the taskbar failed", (DWORD)hr);
        return false;
    }
    return true;
}
// }}}

// Process tree {{{
// The start of RTL_USER_PROCESS_PARAMETERS, most of which winternl.h leaves out
typedef struct {
    USHORT Flags, Length;
    ULONG TimeStamp;
    STRING DosPath;
} DriveLetterCurrentDirectory;

typedef struct {
    ULONG MaximumLength, Length, Flags, DebugFlags;
    HANDLE ConsoleHandle;
    ULONG ConsoleFlags;
    HANDLE StandardInput, StandardOutput, StandardError;
    UNICODE_STRING CurrentDirectoryPath;
    HANDLE CurrentDirectoryHandle;
    UNICODE_STRING DllPath, ImagePathName, CommandLine;
    PVOID Environment;
    ULONG StartingX, StartingY, CountX, CountY, CountCharsX, CountCharsY, FillAttribute, WindowFlags, ShowWindowFlags;
    UNICODE_STRING WindowTitle, DesktopInfo, ShellInfo, RuntimeData;
    DriveLetterCurrentDirectory CurrentDirectories[32];
    ULONG_PTR EnvironmentSize; // in bytes, since Windows 7
} ProcessParameters;

// The parameters of the process, from its PEB
static bool
read_process_parameters(HANDLE process, ProcessParameters *params) {
    PROCESS_BASIC_INFORMATION pbi;
    ULONG n;
    PVOID params_address = NULL;
    SIZE_T read;
    return NtQueryInformationProcess(process, ProcessBasicInformation, &pbi, sizeof(pbi), &n) >= 0 && pbi.PebBaseAddress &&
           ReadProcessMemory(process, (char *)pbi.PebBaseAddress + offsetof(PEB, ProcessParameters), &params_address, sizeof(params_address), &read) &&
           params_address && ReadProcessMemory(process, params_address, params, sizeof(*params), &read) && read == sizeof(*params);
}

static wchar_t *
read_remote_string(HANDLE process, const UNICODE_STRING *s) {
    if (!s->Buffer || !s->Length || s->Length > 65534) return NULL;
    wchar_t *ans = calloc(s->Length / sizeof(wchar_t) + 1, sizeof(wchar_t));
    SIZE_T n = 0;
    if (ans && (!ReadProcessMemory(process, s->Buffer, ans, s->Length, &n) || n != s->Length)) {
        free(ans);
        ans = NULL;
    }
    return ans;
}

wchar_t **
win32_split_command_line(const wchar_t *cmdline, int *argc) {
    LPWSTR *argv = CommandLineToArgvW(cmdline, argc);
    if (!argv) return NULL;
    // A copy, as LocalFree() is not for callers to know about
    size_t sz = (*argc + 1) * sizeof(wchar_t *);
    for (int i = 0; i < *argc; i++) sz += (wcslen(argv[i]) + 1) * sizeof(wchar_t);
    wchar_t **ans = malloc(sz);
    if (ans) {
        wchar_t *p = (wchar_t *)(ans + *argc + 1);
        for (int i = 0; i < *argc; i++) {
            ans[i] = p;
            wcscpy(p, argv[i]);
            p += wcslen(argv[i]) + 1;
        }
        ans[*argc] = NULL;
    }
    LocalFree(argv);
    return ans;
}

bool
win32_process_info(unsigned long pid, wchar_t **exe, wchar_t **cwd, wchar_t **cmdline) {
    if (exe) *exe = NULL;
    if (cwd) *cwd = NULL;
    if (cmdline) *cmdline = NULL;
    HANDLE process = OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ, FALSE, pid);
    if (!process && exe) process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process) {
        set_error_message("OpenProcess() failed", GetLastError());
        return false;
    }
    if (exe) {
        wchar_t buf[32768];
        DWORD sz = sizeof(buf) / sizeof(buf[0]);
        if (QueryFullProcessImageNameW(process, 0, buf, &sz)) *exe = _wcsdup(buf);
    }
    if (cwd || cmdline) {
        ProcessParameters params;
        if (read_process_parameters(process, &params)) {
            if (cwd && (*cwd = read_remote_string(process, &params.CurrentDirectoryPath))) {
                size_t len = wcslen(*cwd);
                if (len > 3 && ((*cwd)[len - 1] == L'\\' || (*cwd)[len - 1] == L'/')) (*cwd)[len - 1] = 0;
            }
            if (cmdline) *cmdline = read_remote_string(process, &params.CommandLine);
        }
    }
    CloseHandle(process);
    return true;
}

wchar_t *
win32_process_environment(unsigned long pid, size_t *len) {
    *len = 0;
    HANDLE process = OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ, FALSE, pid);
    if (!process) {
        set_error_message("OpenProcess() failed", GetLastError());
        return NULL;
    }
    wchar_t *ans = NULL;
    ProcessParameters params;
    if (!read_process_parameters(process, &params)) set_error_message("Failed to read the parameters of the process", GetLastError());
    else if (!params.Environment || params.EnvironmentSize < sizeof(wchar_t) || params.EnvironmentSize > 64 * 1024 * 1024)
        set_error_message("The process has no environment block", ERROR_INVALID_DATA);
    else if (!(ans = calloc(params.EnvironmentSize / sizeof(wchar_t) + 2, sizeof(wchar_t)))) set_error_message("Out of memory", ERROR_OUTOFMEMORY);
    else {
        SIZE_T read = 0;
        // The block can change while it is read, the double nul at its end is
        // added in case it was cut
        if (!ReadProcessMemory(process, params.Environment, ans, params.EnvironmentSize, &read) || !read) {
            set_error_message("Failed to read the environment of the process", GetLastError());
            free(ans);
            ans = NULL;
        } else *len = read / sizeof(wchar_t);
    }
    CloseHandle(process);
    return ans;
}

static bool
creation_time(DWORD pid, ULONGLONG *ans) {
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return false;
    FILETIME created, exited, kernel, user;
    const bool ok = GetProcessTimes(h, &created, &exited, &kernel, &user);
    CloseHandle(h);
    if (ok) *ans = ((ULONGLONG)created.dwHighDateTime << 32) | created.dwLowDateTime;
    return ok;
}

Win32Process *
win32_descendants(unsigned long root, size_t *num) {
    *num = 0;
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) {
        set_error_message("CreateToolhelp32Snapshot() failed", GetLastError());
        return NULL;
    }
    size_t count = 0, capacity = 0;
    PROCESSENTRY32W *all = NULL;
    PROCESSENTRY32W e = {.dwSize = sizeof(e)};
    for (BOOL ok = Process32FirstW(snapshot, &e); ok; ok = Process32NextW(snapshot, &e)) {
        if (count >= capacity) {
            capacity = capacity ? 2 * capacity : 512;
            PROCESSENTRY32W *n = realloc(all, capacity * sizeof(all[0]));
            if (!n) break;
            all = n;
        }
        all[count++] = e;
    }
    CloseHandle(snapshot);
    Win32Process *ans = calloc(count + 1, sizeof(Win32Process));
    DWORD *queue = malloc((count + 1) * sizeof(DWORD));
    ULONGLONG *created = malloc((count + 1) * sizeof(ULONGLONG));
    if (!ans || !queue || !created) {
        free(all);
        free(ans);
        free(queue);
        free(created);
        set_error_message("Out of memory", ERROR_OUTOFMEMORY);
        return NULL;
    }
    // Breadth first, so parents come before their children. The id of the
    // parent of a process can be that of a process that exited, then reused,
    // so children must have been created after their parents.
    size_t head = 0, tail = 0;
    if (creation_time(root, &created[0])) {
        queue[tail++] = root;
        while (head < tail) {
            const DWORD parent = queue[head];
            const ULONGLONG parent_created = created[head++];
            for (size_t i = 0; i < count && tail <= count; i++) {
                if (all[i].th32ParentProcessID != parent || all[i].th32ProcessID == parent) continue;
                ULONGLONG t;
                if (!creation_time(all[i].th32ProcessID, &t) || t < parent_created) continue;
                created[tail] = t;
                queue[tail++] = all[i].th32ProcessID;
                Win32Process *p = ans + (*num)++;
                p->pid = all[i].th32ProcessID;
                wcsncpy(p->name, all[i].szExeFile, sizeof(p->name) / sizeof(p->name[0]) - 1);
            }
        }
    }
    free(queue);
    free(created);
    free(all);
    return ans;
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
