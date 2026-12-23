/*
 * Distributed under terms of the GPL3 license.
 *
 * Tests the design of the I/O thread of kitty on Windows, before it is written:
 * children run in the ConPTY that comes with kitty, each connected to kitty by
 * two overlapped named pipes, one for each direction. One duplex pipe does not
 * work, as ConPTY uses its end synchronously, and Windows does one synchronous
 * read or write at a time on a handle, so its pending read of input blocks its
 * writes of output. An I/O completion port tells when a pipe is readable,
 * using reads of zero bytes, and also delivers wakeups and the exits of
 * children. Not part of kitty itself.
 *
 * Build with: make -C windows, needs conpty\conpty.dll and conpty\OpenConsole.exe
 * next to it, from fetch-deps.py. Results are printed and also written to
 * pty-test.log in the current directory.
 *
 * pty-test.exe --shell [command line] instead runs cmd.exe, or the command, in
 * the same way and connects it to the console pty-test.exe is in, to try it.
 */

#define WIN32_LEAN_AND_MEAN
#define _CRT_RAND_S // for rand_s()
#include <windows.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define arraysz(x) (sizeof(x) / sizeof((x)[0]))

static FILE *logfile;
static int failures;

static void
out(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    fflush(stdout);
    if (logfile) {
        va_start(ap, fmt);
        vfprintf(logfile, fmt, ap);
        va_end(ap);
        fflush(logfile);
    }
}

static void
die(const char *what) {
    out("FATAL: %s failed with error: %lu\n", what, GetLastError());
    exit(1);
}

static void
check(bool ok, const char *name, const char *fmt, ...) {
    char details[512] = "";
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(details, sizeof(details), fmt, ap);
    va_end(ap);
    if (!ok) failures++;
    out("  %-44s %-5s %s\n", name, ok ? "ok" : "FAIL", details);
}

static double
now(void) {
    static LARGE_INTEGER freq;
    if (!freq.QuadPart) QueryPerformanceFrequency(&freq);
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return (double)t.QuadPart / (double)freq.QuadPart;
}

// ConPTY {{{
typedef HRESULT(WINAPI *CreateFunc)(COORD, HANDLE, HANDLE, DWORD, HPCON *);
typedef HRESULT(WINAPI *ResizeFunc)(HPCON, COORD);
typedef void(WINAPI *CloseFunc)(HPCON);
static struct {
    CreateFunc create;
    ResizeFunc resize;
    CloseFunc close;
} conpty;

static void
load_conpty(void) {
    WCHAR path[MAX_PATH + 32];
    const DWORD n = GetModuleFileNameW(NULL, path, MAX_PATH);
    if (!n || n >= MAX_PATH) die("GetModuleFileNameW()");
    WCHAR *sep = wcsrchr(path, L'\\');
    wcscpy(sep ? sep + 1 : path, L"conpty\\conpty.dll");
    // conpty.dll runs the OpenConsole.exe next to it
    HMODULE m = LoadLibraryExW(path, NULL, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!m) die("Loading conpty\\conpty.dll");
    conpty.create = (CreateFunc)(void *)GetProcAddress(m, "CreatePseudoConsole");
    conpty.resize = (ResizeFunc)(void *)GetProcAddress(m, "ResizePseudoConsole");
    conpty.close = (CloseFunc)(void *)GetProcAddress(m, "ClosePseudoConsole");
    if (!conpty.create || !conpty.resize || !conpty.close) die("Finding the functions of conpty.dll");
}
// }}}

// Children {{{
typedef struct {
    char *data;
    size_t len, capacity;
} Buffer;

static void
append(Buffer *b, const void *data, size_t n) {
    if (b->len + n + 1 > b->capacity) {
        b->capacity = (b->len + n + 1) * 2;
        if (!(b->data = realloc(b->data, b->capacity))) die("realloc()");
    }
    memcpy(b->data + b->len, data, n);
    b->len += n;
    b->data[b->len] = 0;
}

typedef struct Child {
    HANDLE pipe, input; // output of the child is read from pipe, its input is written to input
    HPCON pc;
    PROCESS_INFORMATION pi;
    HANDLE exit_wait;
    // A pending zero byte read means kitty wants to know when the pipe is readable
    OVERLAPPED zero_read, write, exited;
    bool zero_read_pending, write_pending, eof, has_exited, keep_output;
    bool relay; // output goes to the console of this program, see run_shell()
    DWORD exit_code;
    Buffer output, to_write;
    char write_buf[64 * 1024]; // must not move while a write is pending
    DWORD write_len;
    size_t bytes_read, readiness_events, reads, reads_pended, writes, writes_pended;
    double started_at, eof_at;
} Child;

static HANDLE iocp, host_in, host_out;
static size_t wakeups_received, stray_packets;

static void
create_pipe(HANDLE *ours, HANDLE *theirs, bool ours_reads, Child *c) {
    static LONG counter;
    WCHAR name[128];
    unsigned rnd = 0;
    rand_s(&rnd);
    swprintf(name, arraysz(name), L"\\\\.\\pipe\\kitty-pty-%lu-%ld-%08x", GetCurrentProcessId(), InterlockedIncrement(&counter), rnd);
    // One instance only, created first, and connected to at once by us, so
    // that no other program can connect to it
    *ours = CreateNamedPipeW(
        name,
        (ours_reads ? PIPE_ACCESS_INBOUND : PIPE_ACCESS_OUTBOUND) | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
        PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
        1,
        128 * 1024,
        128 * 1024,
        0,
        NULL);
    if (*ours == INVALID_HANDLE_VALUE) die("CreateNamedPipeW()");
    // ConPTY uses its end synchronously
    *theirs = CreateFileW(name, ours_reads ? GENERIC_WRITE : GENERIC_READ, 0, NULL, OPEN_EXISTING, 0, NULL);
    if (*theirs == INVALID_HANDLE_VALUE) die("CreateFileW() for the pipe");
    if (!ConnectNamedPipe(*ours, NULL) && GetLastError() != ERROR_PIPE_CONNECTED) die("ConnectNamedPipe()");
    if (!CreateIoCompletionPort(*ours, iocp, (ULONG_PTR)c, 0)) die("CreateIoCompletionPort() for the pipe");
    // I/O that completes at once is handled where it is started
    if (!SetFileCompletionNotificationModes(*ours, FILE_SKIP_COMPLETION_PORT_ON_SUCCESS | FILE_SKIP_SET_EVENT_ON_HANDLE))
        die("SetFileCompletionNotificationModes()");
}

static void CALLBACK
on_exit(void *data, BOOLEAN timed_out) {
    (void)timed_out;
    Child *c = data;
    PostQueuedCompletionStatus(iocp, 0, (ULONG_PTR)c, &c->exited);
}

static Child *
spawn(const WCHAR *cmdline, short cols, short rows) {
    Child *c = calloc(1, sizeof(Child));
    if (!c) die("calloc()");
    c->keep_output = true;
    HANDLE their_output, their_input;
    create_pipe(&c->pipe, &their_output, true, c);
    create_pipe(&c->input, &their_input, false, c);
    const HRESULT hr = conpty.create((COORD){cols, rows}, their_input, their_output, 0, &c->pc);
    CloseHandle(their_input);
    CloseHandle(their_output);
    if (FAILED(hr)) {
        out("CreatePseudoConsole() failed with error: 0x%lx\n", (unsigned long)hr);
        exit(1);
    }
    STARTUPINFOEXW si = {.StartupInfo.cb = sizeof(si)};
    si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    si.StartupInfo.hStdInput = si.StartupInfo.hStdOutput = si.StartupInfo.hStdError = INVALID_HANDLE_VALUE;
    SIZE_T sz = 0;
    InitializeProcThreadAttributeList(NULL, 1, 0, &sz);
    si.lpAttributeList = malloc(sz);
    if (!si.lpAttributeList || !InitializeProcThreadAttributeList(si.lpAttributeList, 1, 0, &sz)) die("InitializeProcThreadAttributeList()");
    if (!UpdateProcThreadAttribute(si.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE, c->pc, sizeof(c->pc), NULL, NULL))
        die("UpdateProcThreadAttribute()");
    WCHAR *cl = _wcsdup(cmdline);
    if (!CreateProcessW(NULL, cl, NULL, NULL, FALSE, EXTENDED_STARTUPINFO_PRESENT, NULL, NULL, &si.StartupInfo, &c->pi)) die("CreateProcessW()");
    free(cl);
    DeleteProcThreadAttributeList(si.lpAttributeList);
    free(si.lpAttributeList);
    if (!RegisterWaitForSingleObject(&c->exit_wait, c->pi.hProcess, on_exit, c, INFINITE, WT_EXECUTEONLYONCE)) die("RegisterWaitForSingleObject()");
    c->started_at = now();
    return c;
}

// Reads all the data that is available without waiting, as kitty reads after poll()
static void
read_available(Child *c) {
    char buf[64 * 1024];
    while (!c->eof) {
        DWORD avail = 0, n = 0;
        if (!PeekNamedPipe(c->pipe, NULL, 0, NULL, &avail, NULL)) {
            if (GetLastError() != ERROR_BROKEN_PIPE) out("PeekNamedPipe() failed with error: %lu\n", GetLastError());
            c->eof = true;
            c->eof_at = now();
            return;
        }
        if (!avail) return;
        OVERLAPPED ov = {0};
        const DWORD want = avail < sizeof(buf) ? avail : sizeof(buf);
        if (!ReadFile(c->pipe, buf, want, &n, &ov)) {
            if (GetLastError() != ERROR_IO_PENDING) die("ReadFile()");
            // Not expected, as the data is there. The packet it posts is ignored.
            c->reads_pended++;
            if (!GetOverlappedResult(c->pipe, &ov, &n, TRUE)) die("GetOverlappedResult() for a read");
        }
        c->reads++;
        c->bytes_read += n;
        if (c->relay) {
            DWORD written;
            WriteFile(host_out, buf, n, &written, NULL);
        } else if (c->keep_output) append(&c->output, buf, n);
    }
}

static void
want_readable(Child *c) {
    while (!c->zero_read_pending && !c->eof) {
        static char unused;
        memset(&c->zero_read, 0, sizeof(c->zero_read));
        if (ReadFile(c->pipe, &unused, 0, NULL, &c->zero_read)) {
            // Readable already
            c->readiness_events++;
            read_available(c);
        } else if (GetLastError() == ERROR_IO_PENDING) c->zero_read_pending = true;
        else if (GetLastError() == ERROR_BROKEN_PIPE) {
            c->eof = true;
            c->eof_at = now();
        } else die("ReadFile() of zero bytes");
    }
}

static void
write_some(Child *c) {
    while (!c->write_pending && c->to_write.len) {
        c->write_len = c->to_write.len < sizeof(c->write_buf) ? (DWORD)c->to_write.len : (DWORD)sizeof(c->write_buf);
        memcpy(c->write_buf, c->to_write.data, c->write_len);
        memset(&c->write, 0, sizeof(c->write));
        DWORD n = 0;
        c->writes++;
        if (WriteFile(c->input, c->write_buf, c->write_len, &n, &c->write)) {
            memmove(c->to_write.data, c->to_write.data + n, c->to_write.len - n);
            c->to_write.len -= n;
        } else if (GetLastError() == ERROR_IO_PENDING) {
            c->write_pending = true;
            c->writes_pended++;
        } else {
            out("WriteFile() failed with error: %lu\n", GetLastError());
            c->to_write.len = 0;
        }
    }
}

static void
send(Child *c, const char *text) {
    append(&c->to_write, text, strlen(text));
    write_some(c);
}

// Handles the events of one wait of the I/O thread
static void
process_events(DWORD timeout_ms) {
    OVERLAPPED_ENTRY entries[64];
    ULONG n = 0;
    if (!GetQueuedCompletionStatusEx(iocp, entries, arraysz(entries), &n, timeout_ms, FALSE)) {
        if (GetLastError() != WAIT_TIMEOUT) die("GetQueuedCompletionStatusEx()");
        return;
    }
    for (ULONG i = 0; i < n; i++) {
        OVERLAPPED_ENTRY *e = entries + i;
        Child *c = (Child *)e->lpCompletionKey;
        if (!e->lpOverlapped) {
            wakeups_received++;
            continue;
        }
        if (!c) {
            stray_packets++;
            continue;
        }
        if (e->lpOverlapped == &c->exited) {
            c->has_exited = true;
            GetExitCodeProcess(c->pi.hProcess, &c->exit_code);
        } else if (e->lpOverlapped == &c->zero_read) {
            c->zero_read_pending = false;
            c->readiness_events++;
            // A failed read of zero bytes means the other end was closed
            if (e->lpOverlapped->Internal != 0) {
                c->eof = true;
                c->eof_at = now();
            } else read_available(c);
        } else if (e->lpOverlapped == &c->write) {
            c->write_pending = false;
            const DWORD written = e->dwNumberOfBytesTransferred;
            memmove(c->to_write.data, c->to_write.data + written, c->to_write.len - written);
            c->to_write.len -= written;
            write_some(c);
        } else stray_packets++;
    }
}

// Runs the I/O loop, as the I/O thread of kitty would, until done() or the timeout
static bool
run(Child **children, size_t count, bool (*done)(Child *), double timeout) {
    const double end = now() + timeout;
    while (now() < end) {
        bool all_done = true;
        for (size_t i = 0; i < count; i++) {
            want_readable(children[i]);
            if (!done(children[i])) all_done = false;
        }
        if (all_done) return true;
        process_events(50);
    }
    return false;
}

static void
close_child(Child *c) {
    if (c->exit_wait) UnregisterWaitEx(c->exit_wait, INVALID_HANDLE_VALUE);
    if (c->pc) conpty.close(c->pc);
    CancelIoEx(c->pipe, NULL);
    CancelIoEx(c->input, NULL);
    // Wait for the cancelled I/O to finish, so that its packets do not refer to freed memory
    while (c->zero_read_pending || c->write_pending) {
        OVERLAPPED_ENTRY e;
        ULONG n;
        if (!GetQueuedCompletionStatusEx(iocp, &e, 1, &n, 1000, FALSE)) break;
        Child *k = (Child *)e.lpCompletionKey;
        if (k == c && e.lpOverlapped == &c->zero_read) c->zero_read_pending = false;
        else if (k == c && e.lpOverlapped == &c->write) c->write_pending = false;
    }
    CloseHandle(c->pipe);
    CloseHandle(c->input);
    CloseHandle(c->pi.hProcess);
    CloseHandle(c->pi.hThread);
    free(c->output.data);
    free(c->to_write.data);
    free(c);
}
// }}}

// Output is what ConPTY renders, so text has escape codes in it, which are removed to search it {{{
static char *
plain_text(const Child *c) {
    char *ans = malloc(c->output.len + 1), *p = ans;
    if (!ans) die("malloc()");
    for (size_t i = 0; i < c->output.len; i++) {
        const char ch = c->output.data[i];
        if (ch == 0x1b && i + 1 < c->output.len) {
            const char kind = c->output.data[++i];
            if (kind == '[') { // CSI
                while (++i < c->output.len && !(c->output.data[i] >= 0x40 && c->output.data[i] <= 0x7e));
            } else if (kind == ']' || kind == 'P' || kind == '_') { // OSC, DCS, APC
                while (++i < c->output.len && c->output.data[i] != 7 && !(c->output.data[i] == 0x1b && i + 1 < c->output.len && c->output.data[i + 1] == '\\'));
                if (i < c->output.len && c->output.data[i] == 0x1b) i++;
            }
            continue;
        }
        *p++ = ch;
    }
    *p = 0;
    return ans;
}

static bool
output_has(const Child *c, const char *text) {
    char *t = plain_text(c);
    const bool ans = strstr(t, text) != NULL;
    free(t);
    return ans;
}

// The number after text, skipping the spaces ConPTY may have turned into cursor movements
static long
number_after(const Child *c, const char *text) {
    char *t = plain_text(c), *p = strstr(t, text);
    long ans = -1;
    if (p) {
        p += strlen(text);
        while (*p == ' ' || *p == '\t') p++;
        if (*p >= '0' && *p <= '9') ans = strtol(p, NULL, 10);
    }
    free(t);
    return ans;
}
// }}}

// Tests {{{
static const char *want_text;

static bool
exited_and_drained(Child *c) {
    return c->has_exited && c->eof;
}

static bool
has_want_text(Child *c) {
    return output_has(c, want_text);
}

static bool
has_exited(Child *c) {
    return c->has_exited;
}

static void
test_output(void) {
    out("\nOutput, exit and end of file:\n");
    Child *c = spawn(L"cmd.exe /c echo hello from cmd && exit 7", 120, 40);
    // ConPTY keeps the pipe open after the child exits, until it is closed
    const bool exited = run(&c, 1, has_exited, 10);
    check(exited, "exit is reported through the port", "after %.0f ms", (now() - c->started_at) * 1000);
    check(c->exit_code == 7, "exit code", "%lu", c->exit_code);
    want_text = "hello from cmd";
    run(&c, 1, has_want_text, 2);
    check(output_has(c, "hello from cmd"), "output is read", "%zu bytes, %zu readiness events, %zu reads", c->bytes_read, c->readiness_events, c->reads);
    const double closed_at = now();
    conpty.close(c->pc);
    c->pc = NULL;
    const double close_took = now() - closed_at;
    run(&c, 1, exited_and_drained, 5);
    check(
        c->eof,
        "end of file after ClosePseudoConsole()",
        "after %.0f ms, ClosePseudoConsole() took %.0f ms",
        (c->eof_at - closed_at) * 1000,
        close_took * 1000);
    close_child(c);
}

static void
test_input_and_resize(void) {
    out("\nInput and resize:\n");
    Child *c = spawn(L"cmd.exe /q /k prompt $G", 120, 40);
    send(c, "echo typed %COMSPEC%\r");
    want_text = "typed C:\\WINDOWS\\system32\\cmd.exe";
    bool ok = run(&c, 1, has_want_text, 10);
    check(ok, "input reaches the child", "after %.0f ms", (now() - c->started_at) * 1000);
    if (FAILED(conpty.resize(c->pc, (COORD){97, 31}))) die("ResizePseudoConsole()");
    send(c, "mode con\r");
    want_text = "Code page:"; // after Columns:
    run(&c, 1, has_want_text, 10);
    const long cols = number_after(c, "Columns:"), lines = number_after(c, "Lines:");
    check(cols == 97, "resize: columns", "%ld", cols);
    // mode reports the lines of the screen buffer, not the window, so they are only shown
    out("  %-44s       %ld\n", "resize: lines reported by mode", lines);
    send(c, "exit 3\r");
    ok = run(&c, 1, has_exited, 10);
    check(ok && c->exit_code == 3, "exit command", "exit code: %lu", c->exit_code);
    check(c->writes_pended == 0, "small writes complete at once", "%zu of %zu pended", c->writes_pended, c->writes);
    close_child(c);
}

static void
test_close_while_running(void) {
    out("\nClosePseudoConsole() while the child is running:\n");
    Child *c = spawn(L"cmd.exe /q /k", 120, 40);
    run(&c, 1, has_exited, 1); // let it start
    const double t = now();
    conpty.close(c->pc);
    c->pc = NULL;
    const double took = now() - t;
    check(took < 1, "does not block", "%.0f ms", took * 1000);
    const bool ended = run(&c, 1, exited_and_drained, 10);
    check(ended, "child is ended and the pipe closed", "exit code: 0x%lx", c->exit_code);
    close_child(c);
}

static void
test_output_throughput(void) {
    out("\nOutput throughput:\n");
    // A child writing large blocks, as the throughput test of conpty-probe does
    WCHAR cmd[MAX_PATH + 64], exe[MAX_PATH];
    GetModuleFileNameW(NULL, exe, MAX_PATH);
    const int blocks = 256;
    swprintf(cmd, arraysz(cmd), L"\"%ls\" --write-blocks %d", exe, blocks);
    Child *c = spawn(cmd, 120, 40);
    c->keep_output = false;
    double t = now();
    bool done = run(&c, 1, has_exited, 60);
    double took = now() - t;
    check(
        done,
        "64 KB blocks",
        "%.0f MB in %.2f s, %.1f MB/s received, %.0f bytes per read",
        blocks * 64000 / 1e6,
        took,
        c->bytes_read / took / 1e6,
        c->reads ? (double)c->bytes_read / c->reads : 0.);
    check(c->reads_pended == 0, "reads of available data complete at once", "%zu of %zu pended", c->reads_pended, c->reads);
    close_child(c);

    // cmd writes the file a line at a time
    const char *path = "pty-test-output.txt";
    FILE *f = fopen(path, "wb");
    if (!f) die("Creating the output file");
    char line[128];
    for (int i = 0; i < 50000; i++) {
        snprintf(line, sizeof(line), "%07d The quick brown fox jumps over the lazy dog, then it does it again, and again. %07d\r\n", i, i);
        fputs(line, f);
    }
    const long size = ftell(f);
    fclose(f);
    c = spawn(L"cmd.exe /c type pty-test-output.txt", 120, 40);
    c->keep_output = false;
    t = now();
    done = run(&c, 1, has_exited, 60);
    took = now() - t;
    out("  %-44s %-5s %.0f MB in %.2f s, %.1f MB/s received, %.0f bytes per read\n",
        "cmd /c type",
        done ? "" : "FAIL",
        size / 1e6,
        took,
        c->bytes_read / took / 1e6,
        c->reads ? (double)c->bytes_read / c->reads : 0.);
    if (!done) failures++;
    close_child(c);
    DeleteFileA(path);
}

static void
test_input_throughput(void) {
    out("\nInput throughput, with the output it causes read at the same time:\n");
    Child *c = spawn(
        L"powershell.exe -NoProfile -NonInteractive -Command \"$n = 0; while (($l = [Console]::ReadLine()) -ne 'END') { $n += $l.Length }; "
        L"Write-Output ('TOTAL=' + $n)\"",
        120,
        40);
    const int num = 3000, len = 100;
    char line[128];
    memset(line, 'x', len);
    line[len] = '\r';
    line[len + 1] = 0;
    for (int i = 0; i < num; i++) append(&c->to_write, line, len + 1);
    const double t = now();
    write_some(c);
    send(c, "END\r");
    const bool exited = run(&c, 1, has_exited, 120);
    const double took = now() - t;
    want_text = "TOTAL=";
    run(&c, 1, has_want_text, 2);
    const long total = number_after(c, "TOTAL=");
    check(
        exited && total == (long)num * len,
        "child read all of it",
        "%ld of %d characters in %.2f s, %.0f KB/s",
        total,
        num * len,
        took,
        num * (len + 1) / took / 1e3);
    out("  %-44s       %zu of %zu writes pended\n", "large writes", c->writes_pended, c->writes);
    close_child(c);
}

static void
test_many_children(void) {
    // More than the 64 handles WaitForMultipleObjects() can wait for
    enum { N = 70 };
    out("\n%d children at once:\n", N);
    Child *children[N];
    WCHAR cmd[128];
    const double t = now();
    for (int i = 0; i < N; i++) {
        swprintf(cmd, arraysz(cmd), L"cmd.exe /c echo output of child %d", i);
        children[i] = spawn(cmd, 80, 24);
    }
    const bool all = run(children, N, has_exited, 60);
    for (int i = 0; i < N; i++) run(children + i, 1, has_want_text, 0); // collect remaining output
    run(children, N, has_exited, 1);
    int with_output = 0;
    char text[64];
    for (int i = 0; i < N; i++) {
        snprintf(text, sizeof(text), "output of child %d", i);
        if (output_has(children[i], text)) with_output++;
    }
    check(all, "all exits are reported", "in %.2f s", now() - t);
    check(with_output == N, "all outputs are read", "%d of %d", with_output, N);
    for (int i = 0; i < N; i++) close_child(children[i]);
}

static DWORD WINAPI
wake_thread(void *data) {
    (void)data;
    for (int i = 0; i < 5; i++) {
        Sleep(20);
        PostQueuedCompletionStatus(iocp, 0, 0, NULL);
    }
    return 0;
}

static void
test_wakeups(void) {
    out("\nWakeups from other threads:\n");
    wakeups_received = 0;
    HANDLE t = CreateThread(NULL, 0, wake_thread, NULL, 0, NULL);
    const double end = now() + 2;
    while (wakeups_received < 5 && now() < end) process_events(500);
    WaitForSingleObject(t, INFINITE);
    CloseHandle(t);
    check(wakeups_received == 5, "wakeups are received", "%zu of 5", wakeups_received);
}
// }}}

// Interactive mode {{{
static CRITICAL_SECTION input_lock;
static Buffer pending_input;

static DWORD WINAPI
read_host_input(void *data) {
    (void)data;
    char buf[4096];
    DWORD n;
    while (ReadFile(host_in, buf, sizeof(buf), &n, NULL) && n) {
        EnterCriticalSection(&input_lock);
        append(&pending_input, buf, n);
        LeaveCriticalSection(&input_lock);
        PostQueuedCompletionStatus(iocp, 0, 0, NULL); // wake up the I/O loop
    }
    return 0;
}

static COORD
host_size(void) {
    CONSOLE_SCREEN_BUFFER_INFO info;
    if (!GetConsoleScreenBufferInfo(host_out, &info)) return (COORD){120, 40};
    return (COORD){info.srWindow.Right - info.srWindow.Left + 1, info.srWindow.Bottom - info.srWindow.Top + 1};
}

static int
run_shell(const WCHAR *cmdline) {
    host_in = GetStdHandle(STD_INPUT_HANDLE);
    host_out = GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD in_mode = 0, out_mode = 0;
    GetConsoleMode(host_in, &in_mode);
    GetConsoleMode(host_out, &out_mode);
    const UINT in_cp = GetConsoleCP(), out_cp = GetConsoleOutputCP();
    SetConsoleCP(CP_UTF8);
    SetConsoleOutputCP(CP_UTF8);
    // Keys arrive as escape codes, without line editing, echo or handling of
    // Ctrl+C, as a terminal sends them. ConPTY turns on the win32 input mode
    // of this console, so that it gets all keys with their modifiers.
    SetConsoleMode(host_in, ENABLE_VIRTUAL_TERMINAL_INPUT);
    SetConsoleMode(host_out, ENABLE_PROCESSED_OUTPUT | ENABLE_VIRTUAL_TERMINAL_PROCESSING | DISABLE_NEWLINE_AUTO_RETURN);
    InitializeCriticalSection(&input_lock);
    COORD size = host_size();
    Child *c = spawn(cmdline, size.X, size.Y);
    c->relay = true;
    HANDLE t = CreateThread(NULL, 0, read_host_input, NULL, 0, NULL);
    if (!t) die("CreateThread()");
    CloseHandle(t);
    while (!c->eof) {
        want_readable(c);
        process_events(100);
        EnterCriticalSection(&input_lock);
        if (pending_input.len) {
            append(&c->to_write, pending_input.data, pending_input.len);
            pending_input.len = 0;
        }
        LeaveCriticalSection(&input_lock);
        write_some(c);
        const COORD s = host_size();
        if (c->pc && (s.X != size.X || s.Y != size.Y)) {
            size = s;
            conpty.resize(c->pc, size);
        }
        // The output pipe stays open until ConPTY is closed
        if (c->has_exited && c->pc) {
            conpty.close(c->pc);
            c->pc = NULL;
        }
    }
    while (!c->has_exited) process_events(100);
    const DWORD exit_code = c->exit_code;
    SetConsoleMode(host_in, in_mode);
    SetConsoleMode(host_out, out_mode);
    SetConsoleCP(in_cp);
    SetConsoleOutputCP(out_cp);
    printf("\r\n[pty-test: the child exited with code: %lu]\r\n", exit_code);
    return (int)exit_code;
}
// }}}

static int
write_blocks(int count) {
    static char block[64000];
    for (size_t i = 0; i < sizeof(block); i += 100) {
        memset(block + i, 'x', 98);
        block[i + 98] = '\r';
        block[i + 99] = '\n';
    }
    HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD n;
    for (int i = 0; i < count; i++) WriteFile(h, block, sizeof(block), &n, NULL);
    return 0;
}

int
main(int argc, char **argv) {
    if (argc == 3 && strcmp(argv[1], "--write-blocks") == 0) return write_blocks(atoi(argv[2]));
    if (argc >= 2 && strcmp(argv[1], "--shell") == 0) {
        load_conpty();
        if (!(iocp = CreateIoCompletionPort(INVALID_HANDLE_VALUE, NULL, 0, 1))) die("CreateIoCompletionPort()");
        const WCHAR *cmdline = wcsstr(GetCommandLineW(), L"--shell") + wcslen(L"--shell");
        while (*cmdline == L' ') cmdline++;
        return run_shell(*cmdline ? cmdline : L"cmd.exe");
    }
    SetConsoleOutputCP(CP_UTF8);
    logfile = fopen("pty-test.log", "wb");
    load_conpty();
    if (!(iocp = CreateIoCompletionPort(INVALID_HANDLE_VALUE, NULL, 0, 1))) die("CreateIoCompletionPort()");
    test_wakeups();
    test_output();
    test_input_and_resize();
    test_close_while_running();
    test_many_children();
    test_output_throughput();
    test_input_throughput();
    if (stray_packets) out("\nPackets for no known I/O: %zu\n", stray_packets);
    out(failures ? "\n%d checks failed\n" : "\nAll checks passed\n", failures);
    return failures ? 1 : 0;
}
