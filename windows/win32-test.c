/*
 * Tests for kitty/win32.c, build with make -C windows and run on Windows or in Wine
 *
 * Distributed under terms of the GPL3 license.
 */

#define WIN32_LEAN_AND_MEAN
#include "../kitty/win32.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>

static int failures;
#define check(x)                                                  \
    if (!(x)) {                                                   \
        failures++;                                               \
        fprintf(stderr, "Check failed at line %d: %s\n", __LINE__, #x); \
    }

// Event loops {{{
static double
now(void) {
    static LARGE_INTEGER freq;
    if (!freq.QuadPart) QueryPerformanceFrequency(&freq);
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return (double)t.QuadPart / (double)freq.QuadPart;
}

static int test_wakeup_fd;

static DWORD WINAPI
wake_later(void *data) {
    (void)data;
    Sleep(30);
    for (int i = 0; i < 10; i++) win32_wakeup(test_wakeup_fd);
    return 0;
}

static DWORD WINAPI
raise_later(void *data) {
    (void)data;
    Sleep(30);
    win32_raise_signal(SIGCHLD, 1234, 3);
    win32_raise_signal(SIGUSR1, 1, 1); // not handled, lost
    win32_raise_signal(SIGINT, 0, 0);
    return 0;
}

static HANDLE conpty_input, conpty_output; // the ends of ConPTY, played by the test

static DWORD WINAPI
child_writes_later(void *data) {
    Sleep(30);
    DWORD n;
    WriteFile(conpty_output, data, (DWORD)strlen(data), &n, NULL);
    return 0;
}

static volatile LONG64 child_read_total, child_read_sum;

static DWORD WINAPI
child_reads(void *data) {
    (void)data;
    unsigned char buf[16384];
    DWORD n;
    while (ReadFile(conpty_input, buf, sizeof(buf), &n, NULL) && n) {
        for (DWORD i = 0; i < n; i++) child_read_sum += buf[i];
        child_read_total += n;
    }
    return 0;
}

static void
test_loops(void) {
    int wakeup_fd, signal_fd;
    check(win32_loop_create(&wakeup_fd, &signal_fd));
    test_wakeup_fd = wakeup_fd;
    struct pollfd fds[3] = {{.fd = wakeup_fd, .events = POLLIN}, {.fd = signal_fd, .events = POLLIN}, {.fd = -1}};

    // Timeouts and wakeups
    double t = now();
    check(win32_poll(fds, 2, 50 * 1000000LL) == 0 && now() - t >= 0.045);
    HANDLE th = CreateThread(NULL, 0, wake_later, NULL, 0, NULL);
    t = now();
    check(win32_poll(fds, 2, -1) == 1 && fds[0].revents == POLLIN && now() - t < 1);
    WaitForSingleObject(th, INFINITE);
    CloseHandle(th);
    check(win32_poll(fds, 2, 0) == 1); // stays readable until drained
    win32_drain(wakeup_fd);
    check(win32_poll(fds, 2, 0) == 0); // the 10 wakeups were coalesced

    // Signals
    const int handled[] = {SIGCHLD, SIGINT};
    win32_handle_signals(signal_fd, handled, 2);
    th = CreateThread(NULL, 0, raise_later, NULL, 0, NULL);
    check(win32_poll(fds, 2, 2000 * 1000000LL) == 1 && fds[1].revents == POLLIN);
    WaitForSingleObject(th, INFINITE);
    CloseHandle(th);
    siginfo_t si[8];
    const size_t n = win32_read_signals(signal_fd, si, 8);
    check(n == 2 && si[0].si_signo == SIGCHLD && si[0].si_pid == 1234 && si[0].si_status == 3 && si[1].si_signo == SIGINT);
    check(win32_poll(fds, 2, 0) == 0);

    // Output of a child
    int fd = win32_pty_pipes((void **)&conpty_input, (void **)&conpty_output);
    check(fd >= 0x10000);
    fds[2] = (struct pollfd){.fd = fd, .events = POLLIN};
    check(win32_poll(fds, 3, 20 * 1000000LL) == 0);
    th = CreateThread(NULL, 0, child_writes_later, "hello", 0, NULL);
    check(win32_poll(fds, 3, 2000 * 1000000LL) == 1 && fds[2].revents == POLLIN);
    char buf[64] = {0};
    check(win32_pipe_read(fd, buf, sizeof(buf)) == 5 && memcmp(buf, "hello", 5) == 0);
    errno = 0;
    check(win32_pipe_read(fd, buf, sizeof(buf)) == -1 && errno == EAGAIN);
    WaitForSingleObject(th, INFINITE);
    CloseHandle(th);

    // Input of a child, more than fits in the pipe and kitty's buffer, so
    // writing stops until the child reads
    unsigned char block[4096];
    for (size_t i = 0; i < sizeof(block); i++) block[i] = (unsigned char)(i * 7);
    LONG64 written = 0, sum = 0;
    fds[2].events = POLLOUT;
    for (int i = 0; i < 100; i++) {
        const ssize_t w = win32_pipe_write(fd, block, sizeof(block));
        if (w < 0) break;
        for (ssize_t k = 0; k < w; k++) sum += block[k];
        written += w;
    }
    check(written > 0 && written < 100 * (LONG64)sizeof(block)); // it filled up
    check(win32_poll(fds, 3, 10 * 1000000LL) == 0);               // not writable
    th = CreateThread(NULL, 0, child_reads, NULL, 0, NULL);
    const LONG64 target = 64 * 1024 * 1024;
    const double start = now(), end = start + 10;
    while (written < target && now() < end) {
        if (win32_poll(fds, 3, 1000 * 1000000LL) > 0 && (fds[2].revents & POLLOUT)) {
            ssize_t w;
            while (written < target && (w = win32_pipe_write(fd, block, sizeof(block))) > 0) {
                for (ssize_t k = 0; k < w; k++) sum += block[k];
                written += w;
            }
        }
    }
    // Let the last writes finish, polling for nothing but their packets
    fds[2].events = 0;
    for (int i = 0; i < 100 && child_read_total < written; i++) win32_poll(fds, 3, 20 * 1000000LL);
    const double took = now() - start;
    check(written >= target && child_read_total == written && child_read_sum == sum);
    printf("input of a child: %lld bytes in %.2f s, %.0f MB/s\n", written, took, written / took / 1e6);

    // End of output, when ConPTY is closed
    CloseHandle(conpty_output);
    fds[2].events = POLLIN;
    check(win32_poll(fds, 3, 2000 * 1000000LL) == 1 && (fds[2].revents & POLLHUP));
    check(win32_pipe_read(fd, buf, sizeof(buf)) == 0);
    // Closing the end of kitty ends child_reads(), closing the end of the
    // child would not, as it is blocked in ReadFile() for it
    check(win32_pipe_close(fd) == 0);
    check(WaitForSingleObject(th, 2000) == WAIT_OBJECT_0);
    CloseHandle(th);
    CloseHandle(conpty_input);
    fds[2].events = POLLIN;
    check(win32_poll(fds, 3, 0) == 1 && fds[2].revents == POLLNVAL);

    // Closing a pipe with a read pending, it is freed when its packet arrives
    fd = win32_pty_pipes((void **)&conpty_input, (void **)&conpty_output);
    fds[2] = (struct pollfd){.fd = fd, .events = POLLIN};
    check(win32_poll(fds, 3, 0) == 0);
    check(win32_pipe_close(fd) == 0);
    CloseHandle(conpty_input);
    CloseHandle(conpty_output);
    fds[2].fd = -1;
    win32_poll(fds, 3, 10 * 1000000LL);
    win32_loop_destroy(wakeup_fd);
    check(!win32_is_loop_fd(wakeup_fd) && !win32_is_loop_fd(signal_fd));
    fds[0].fd = 12345;
    errno = 0;
    check(win32_poll(fds, 1, 0) == -1 && errno == EINVAL);
}
// }}}

int
main(void) {
    // The way a client creates the object, it must stay open until kitty has read it
    const char payload[] = "xxxPIXELDATAyyyyy";
    const size_t psz = sizeof(payload) - 1;
    HANDLE m = CreateFileMappingW(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0, (DWORD)psz, L"Local\\kitty-win32-test-Здравей");
    check(m != NULL);
    char *view = MapViewOfFile(m, FILE_MAP_WRITE, 0, 0, psz);
    check(view != NULL);
    memcpy(view, payload, psz);
    UnmapViewOfFile(view);
    const char *name = "Local\\kitty-win32-test-Здравей";

    char *data;
    size_t sz;
    check(win32_read_shared_memory(name, 3, 9, 1000, &data, &sz) && sz == 9 && memcmp(data, "PIXELDATA", 9) == 0);
    free(data);
    // All of it, the size is rounded up to whole pages
    check(win32_read_shared_memory(name, 0, 0, 1u << 30, &data, &sz) && sz >= psz && sz % 4096 == 0 && memcmp(data, payload, psz) == 0);
    free(data);
    check(win32_read_shared_memory(name, 0, 0, 5, &data, &sz) && sz == 5 && memcmp(data, "xxxPI", 5) == 0);
    free(data);
    // Asking for more than there is gives what there is, offsets past the end nothing
    check(win32_read_shared_memory(name, 4090, 100, 1000, &data, &sz) && sz == 6);
    free(data);
    check(win32_read_shared_memory(name, 100000, 10, 1000, &data, &sz) && sz == 0);
    free(data);
    // Reading does not destroy it
    check(win32_read_shared_memory(name, 3, 5, 1000, &data, &sz) && sz == 5 && memcmp(data, "PIXEL", 5) == 0);
    free(data);
    CloseHandle(m); // the last handle, the object is gone
    errno = 0;
    check(!win32_read_shared_memory(name, 0, 0, 1000, &data, &sz) && errno == ENOENT && !data);
    check(!win32_read_shared_memory("\xff invalid UTF-8", 0, 0, 1000, &data, &sz) && errno == EINVAL);

    test_loops();
    printf(failures ? "%d checks failed\n" : "win32: all checks passed\n", failures);
    return failures ? 1 : 0;
}
