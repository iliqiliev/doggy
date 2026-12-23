/*
 * conpty-probe.c
 *
 * Distributed under terms of the GPL3 license.
 *
 * Reports which escape codes survive a trip through ConPTY, in both directions,
 * to find out what a Windows port of kitty can rely on. Not part of kitty itself.
 *
 * Build with: make -C windows
 * Usage: conpty-probe.exe [--no-brush] [path\to\conpty.dll ...]
 *
 * The ConPTY built into Windows is always tested, followed by every conpty.dll
 * specified on the command line, or if there are none, conpty\conpty.dll next
 * to this program, if it exists. Results are printed and also written, along
 * with everything received from ConPTY, to conpty-probe.log in the current directory.
 */

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdbool.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#define arraysz(x) (sizeof(x) / sizeof((x)[0]))
#define ESC "\x1b"
#define ST "\x1b\\"

static FILE *logfile;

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

// Growable byte buffer {{{
typedef struct {
    char *data;
    size_t len, capacity;
} Buffer;

static void
append(Buffer *b, const char *data, size_t len) {
    if (b->len + len + 1 > b->capacity) {
        b->capacity = 2 * (b->len + len + 1);
        b->data = realloc(b->data, b->capacity);
        if (!b->data) die("realloc()");
    }
    memcpy(b->data + b->len, data, len);
    b->len += len;
    b->data[b->len] = 0;
}

static void
append_str(Buffer *b, const char *s) {
    append(b, s, strlen(s));
}

static const char *
find(const char *haystack, size_t hlen, const char *needle) {
    const size_t nlen = strlen(needle);
    for (size_t i = 0; i + nlen <= hlen; i++) {
        if (memcmp(haystack + i, needle, nlen) == 0) return haystack + i;
    }
    return NULL;
}

static void
escaped(FILE *f, const char *data, size_t len) {
    for (size_t i = 0; i < len; i++) {
        unsigned char ch = data[i];
        if (ch == 0x1b) fputs("\\e", f);
        else if (ch == '\n') fputs("\\n\n", f);
        else if (ch == '\\') fputs("\\\\", f);
        else if (ch < 32 || ch == 127) fprintf(f, "\\x%02x", ch);
        else fputc(ch, f);
    }
}
// }}}

// What is tested {{{
typedef struct {
    const char *name, *payload;
    const char *token; // present in the output if the escape code arrived, but was changed on the way
    bool needed;       // needed by the config this port targets
} OutputTest;

static const OutputTest output_tests[] = {
    {"true color", ESC "[38;2;11;22;33mtc" ESC "[m", "2;11;22;33", true},
    {"curly underline", ESC "[4:3mcu" ESC "[m", "4:3", true},
    {"underline color", ESC "[4m" ESC "[58:2::44:55:66muc" ESC "[m", "44:55:66", true},
    {"wide + ZWJ emoji", "\xf0\x9f\x91\xa9\xe2\x80\x8d\xf0\x9f\x92\xbb", "\xf0\x9f\x91\xa9", true},
    {"hyperlink (OSC 8)", ESC "]8;;https://example.com/probe" ST "link" ESC "]8;;" ST, "https://example.com/probe", true},
    {"window title (OSC 2)", ESC "]2;probe-title" ST, "probe-title", true},
    {"cwd (OSC 7)", ESC "]7;file://host/C:/probe-osc7" ST, "probe-osc7", true},
    {"cwd (OSC 9;9)", ESC "]9;9;C:/probe-osc99" ST, "probe-osc99", false},
    {"prompt marks (OSC 133)", ESC "]133;A;probe=1" ST, "133;A", true},
    {"prompt marks (OSC 633)", ESC "]633;P;Cwd=C:/probe-osc633" ST, "probe-osc633", false},
    {"clipboard (OSC 52)", ESC "]52;c;cHJvYmUtNTI=" ST, "cHJvYmUtNTI=", true},
    {"cursor shape", ESC "[5 q", "[5 q", true},
    {"synchronized update", ESC "[?2026h" ESC "[?2026l", "2026", false},
    {"mouse tracking on", ESC "[?1002h", "1002", true},
    {"SGR mouse mode on", ESC "[?1006h", "1006", true},
    {"mouse tracking off", ESC "[?1006l" ESC "[?1002l", "1002l", true},
    {"bracketed paste on", ESC "[?2004h", "2004h", true},
    {"theme change reports on", ESC "[?2031h" ESC "[?2031l", "2031", true},
    {"alternate screen", ESC "[?1049h" ESC "[?1049l", "1049h", true},
    {"kitty keyboard protocol", ESC "[>5u" ESC "[<u", "[>5u", false},
    {"kitty graphics", ESC "_Ga=T,f=24,s=1,v=1,i=77,q=2;cHJi" ST, "i=77", false},
    {"kitty text sizing (OSC 66)", ESC "]66;s=2;probe66" ST, "66;s=2", false},
    {"kitty notifications (OSC 99)", ESC "]99;i=1;probe99" ST, "99;i=1", false},
};
#define ORDER_BEFORE "ord-before"
#define ORDER_MARK "probe-order"
#define ORDER_AFTER "ord-after"
#define GRAPHICS_CHUNK 4096
#define GRAPHICS_CHUNKS 64

typedef struct {
    const char *name, *query;
    const char *reply_from_terminal; // the reply the fake terminal sends, distinct from what ConPTY would itself use
    const char *token;               // identifies a reply that is from the fake terminal
    bool needed;
} QueryTest;

// Longer queries must precede those that they contain
static const QueryTest query_tests[] = {
    {"background color (OSC 11)", ESC "]11;?" ST, ESC "]11;rgb:1212/3434/5656" ST, "1212/3434/5656", true},
    {"light/dark theme (CSI ?996n)", ESC "[?996n", ESC "[?997;1n", "?997;1n", true},
    {"terminal version (XTVERSION)", ESC "[>0q", ESC "P>|kitty(probe)" ST, "kitty(probe)", false},
    {"kitty keyboard (CSI ?u)", ESC "[?u", ESC "[?5u", "?5u", false},
    {"kitty graphics", ESC "_Gi=31,s=1,v=1,a=q,t=d,f=24;AAAA" ST, ESC "_Gi=31;OK" ST, "i=31;OK", false},
    {"cell size (CSI 16t)", ESC "[16t", ESC "[6;21;11t", "6;21;11t", false},
    {"device attributes (DA1)", ESC "[c", ESC "[?62;4;52;777c", "777c", false},
};

typedef struct {
    const char *name, *payload;
    const char *expected; // in the format generated by describe_event()
    bool needed;
} InputTest;

static const InputTest input_tests[] = {
    {"plain text", "a", "a", true},
    {"unicode text", "\xc3\xa9\xd0\xb6", "\xc3\xa9\xd0\xb6", true},
    {"arrow key", ESC "[A", "\\e[A", true},
    {"mouse click (SGR)", ESC "[<0;5;6M", "\\e[<0;5;6M", true},
    {"mouse wheel (SGR)", ESC "[<64;5;6M", "\\e[<64;5;6M", true},
    {"horizontal wheel (SGR)", ESC "[<66;5;6M", "\\e[<66;5;6M", false},
    {"bracketed paste", ESC "[200~pasted" ESC "[201~", "\\e[200~pasted\\e[201~", true},
    {"focus in", ESC "[I", "\\e[I", true},
    {"ctrl+enter (kitty keyboard)", ESC "[13;5u", "\\e[13;5u", false},
};
// Win32 input mode keys are read without ENABLE_VIRTUAL_TERMINAL_INPUT, as native programs do
static const InputTest native_input_tests[] = {
    {"ctrl+enter (win32 input)", ESC "[13;28;10;1;8;1_" ESC "[13;28;10;0;8;1_", "<vk=13 ctrl>", true},
    {"ctrl+space (win32 input)", ESC "[32;57;0;1;8;1_" ESC "[32;57;0;0;8;1_", "<vk=32 ctrl>", true},
    {"ctrl+shift+a (win32 input)", ESC "[65;30;1;1;24;1_" ESC "[65;30;1;0;24;1_", "<vk=65 ctrl shift>", true},
};
// }}}

// Child, runs inside ConPTY {{{
static HANDLE child_stdin, child_stdout;
static FILE *report;

static void
child_write(const char *data, size_t len) {
    while (len) {
        DWORD written = 0;
        if (!WriteFile(child_stdout, data, (DWORD)len, &written, NULL) || !written) exit(3);
        data += written;
        len -= written;
    }
}

static void
child_print(const char *s) {
    child_write(s, strlen(s));
}

static void
describe_event(Buffer *b, const INPUT_RECORD *r, bool native) {
    char buf[128];
    if (r->EventType == KEY_EVENT) {
        const KEY_EVENT_RECORD *k = &r->Event.KeyEvent;
        if (!k->bKeyDown) return;
        if (native) {
            const DWORD s = k->dwControlKeyState;
            snprintf(
                buf,
                sizeof(buf),
                "<vk=%u%s%s%s>",
                k->wVirtualKeyCode,
                s & (LEFT_CTRL_PRESSED | RIGHT_CTRL_PRESSED) ? " ctrl" : "",
                s & SHIFT_PRESSED ? " shift" : "",
                s & (LEFT_ALT_PRESSED | RIGHT_ALT_PRESSED) ? " alt" : "");
            append_str(b, buf);
            return;
        }
        const WCHAR ch = k->uChar.UnicodeChar;
        if (!ch) return; // modifier keys
        if (ch == 0x1b) append_str(b, "\\e");
        else if (ch < 32 || ch == 127) {
            snprintf(buf, sizeof(buf), "<%u>", ch);
            append_str(b, buf);
        } else {
            static WCHAR high_surrogate = 0;
            if (ch >= 0xd800 && ch < 0xdc00) {
                high_surrogate = ch;
                return;
            }
            const WCHAR pair[2] = {high_surrogate, ch};
            const bool is_pair = high_surrogate != 0;
            high_surrogate = 0;
            const int n = WideCharToMultiByte(CP_UTF8, 0, is_pair ? pair : &ch, is_pair ? 2 : 1, buf, sizeof(buf), NULL, NULL);
            append(b, buf, n);
        }
    } else if (r->EventType == MOUSE_EVENT) {
        const MOUSE_EVENT_RECORD *m = &r->Event.MouseEvent;
        snprintf(buf, sizeof(buf), "<mouse x=%d y=%d buttons=%lx flags=%lx>", m->dwMousePosition.X, m->dwMousePosition.Y, m->dwButtonState, m->dwEventFlags);
        append_str(b, buf);
    }
}

static Buffer
read_events(DWORD first_timeout, bool native) {
    Buffer b = {0};
    append_str(&b, "");
    DWORD timeout = first_timeout;
    while (WaitForSingleObject(child_stdin, timeout) == WAIT_OBJECT_0) {
        INPUT_RECORD records[64];
        DWORD n = 0;
        if (!ReadConsoleInputW(child_stdin, records, arraysz(records), &n)) break;
        const size_t before = b.len;
        for (DWORD i = 0; i < n; i++) describe_event(&b, records + i, native);
        // Ignore key releases, focus and resize events when waiting for the first useful event
        if (b.len != before) timeout = 150;
    }
    return b;
}

static void
run_input_tests(size_t count, bool native, HANDLE ready, HANDLE sent) {
    for (size_t i = 0; i < count; i++) {
        FlushConsoleInputBuffer(child_stdin);
        SetEvent(ready);
        WaitForSingleObject(sent, 5000);
        Buffer b = read_events(1000, native);
        fprintf(report, "%s\n", b.data);
        free(b.data);
    }
}

static int
child_main(const WCHAR *report_path, const WCHAR *event_name) {
    child_stdin = CreateFileW(L"CONIN$", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    child_stdout = CreateFileW(L"CONOUT$", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (child_stdin == INVALID_HANDLE_VALUE || child_stdout == INVALID_HANDLE_VALUE) return 2;
    report = _wfopen(report_path, L"wb");
    if (!report) return 2;
    WCHAR name[128];
    _snwprintf(name, arraysz(name), L"%ls-ready", event_name);
    HANDLE ready = OpenEventW(EVENT_ALL_ACCESS, FALSE, name);
    _snwprintf(name, arraysz(name), L"%ls-sent", event_name);
    HANDLE sent = OpenEventW(EVENT_ALL_ACCESS, FALSE, name);
    if (!ready || !sent) return 2;

    SetConsoleOutputCP(CP_UTF8);
    SetConsoleCP(CP_UTF8);
    SetConsoleMode(child_stdout, ENABLE_PROCESSED_OUTPUT | ENABLE_WRAP_AT_EOL_OUTPUT | ENABLE_VIRTUAL_TERMINAL_PROCESSING | DISABLE_NEWLINE_AUTO_RETURN);
    SetConsoleMode(child_stdin, ENABLE_EXTENDED_FLAGS | ENABLE_VIRTUAL_TERMINAL_INPUT);

    for (size_t i = 0; i < arraysz(output_tests); i++) {
        child_print(output_tests[i].payload);
        child_print("\r\n");
        Sleep(30);
    }
    // In one write, so that ConPTY gets a chance to reorder it
    child_print(ORDER_BEFORE ESC "]7;file://host/" ORDER_MARK ST ORDER_AFTER "\r\n");
    Sleep(100);

    // The size of a realistic image, to check for corruption and truncation
    static char chunk[GRAPHICS_CHUNK + 1];
    memset(chunk, 'Q', GRAPHICS_CHUNK);
    for (int i = 0; i < GRAPHICS_CHUNKS; i++) {
        char header[64];
        snprintf(header, sizeof(header), i ? ESC "_Gm=%d;" : ESC "_Ga=t,f=24,s=256,v=256,i=78,q=2,m=%d;", i + 1 < GRAPHICS_CHUNKS);
        child_print(header);
        child_write(chunk, GRAPHICS_CHUNK);
        child_print(ST);
    }
    Sleep(200);

    for (size_t i = 0; i < arraysz(query_tests); i++) {
        FlushConsoleInputBuffer(child_stdin);
        child_print(query_tests[i].query);
        Buffer b = read_events(1000, false);
        fprintf(report, "%s\n", b.data);
        free(b.data);
    }

    child_print(ESC "[?1003h" ESC "[?1006h" ESC "[?2004h" ESC "[?1004h");
    Sleep(100);
    run_input_tests(arraysz(input_tests), false, ready, sent);
    child_print(ESC "[?1003l" ESC "[?1006l" ESC "[?2004l" ESC "[?1004l");
    SetConsoleMode(child_stdin, ENABLE_EXTENDED_FLAGS | ENABLE_WINDOW_INPUT);
    Sleep(100);
    run_input_tests(arraysz(native_input_tests), true, ready, sent);

    // Throughput
    static char line[101];
    memset(line, 'x', 98);
    line[98] = '\r';
    line[99] = '\n';
    Buffer block = {0};
    for (int i = 0; i < 640; i++) append(&block, line, 100);
    LARGE_INTEGER freq, start, end;
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&start);
    const int blocks = 256;
    for (int i = 0; i < blocks; i++) child_write(block.data, block.len);
    QueryPerformanceCounter(&end);
    const double secs = (double)(end.QuadPart - start.QuadPart) / (double)freq.QuadPart;
    fprintf(report, "%.1f\n", (double)block.len * blocks / (1024. * 1024.) / secs);
    fclose(report);
    return 0;
}
// }}}

// Parent, acts as the terminal {{{
typedef HRESULT(WINAPI *CreateFunc)(COORD, HANDLE, HANDLE, DWORD, HPCON *);
typedef void(WINAPI *CloseFunc)(HPCON);

typedef struct {
    CreateFunc create;
    CloseFunc close;
} ConPTYApi;

typedef struct {
    HPCON pc;
    HANDLE to_child, from_child, reader;
    PROCESS_INFORMATION pi;
    CRITICAL_SECTION lock;
    Buffer received;
    size_t answered_upto;
    ConPTYApi api;
} Session;

static void
send_to_child(Session *s, const char *data) {
    DWORD written;
    WriteFile(s->to_child, data, (DWORD)strlen(data), &written, NULL);
}

static void
answer_queries(Session *s) {
    // Called with the lock held
    while (s->answered_upto < s->received.len) {
        const char *p = s->received.data + s->answered_upto;
        const size_t left = s->received.len - s->answered_upto;
        if (*p != 0x1b) {
            s->answered_upto++;
            continue;
        }
        bool matched = false, partial = false;
#define match(query, reply)                                                 \
    if (!matched) {                                                         \
        const size_t n = strlen(query);                                     \
        if (left >= n && memcmp(p, query, n) == 0) {                        \
            send_to_child(s, reply);                                        \
            s->answered_upto += n;                                          \
            matched = true;                                                 \
        } else if (left < n && memcmp(p, query, left) == 0) partial = true; \
    }
        for (size_t i = 0; i < arraysz(query_tests); i++) match(query_tests[i].query, query_tests[i].reply_from_terminal);
        match(ESC "]11;?\x07", ESC "]11;rgb:1212/3434/5656" ST);
        match(ESC "[0c", ESC "[?62;4;52;777c");
        match(ESC "[6n", ESC "[1;1R");
#undef match
        if (matched) continue;
        if (partial) return;
        s->answered_upto++;
    }
}

static DWORD WINAPI
reader_thread(void *data) {
    Session *s = data;
    static char buf[256 * 1024];
    DWORD n;
    while (ReadFile(s->from_child, buf, sizeof(buf), &n, NULL) && n) {
        EnterCriticalSection(&s->lock);
        append(&s->received, buf, n);
        answer_queries(s);
        LeaveCriticalSection(&s->lock);
    }
    return 0;
}

static bool
start_session(Session *s, const ConPTYApi *api, WCHAR *cmdline) {
    memset(s, 0, sizeof(*s));
    s->api = *api;
    InitializeCriticalSection(&s->lock);
    append_str(&s->received, "");
    HANDLE pty_in, pty_out;
    if (!CreatePipe(&pty_in, &s->to_child, NULL, 0) || !CreatePipe(&s->from_child, &pty_out, NULL, 0)) die("CreatePipe()");
    const HRESULT hr = api->create((COORD){120, 40}, pty_in, pty_out, 0, &s->pc);
    CloseHandle(pty_in);
    CloseHandle(pty_out);
    if (FAILED(hr)) {
        out("CreatePseudoConsole() failed with error: 0x%lx\n", (unsigned long)hr);
        return false;
    }
    s->reader = CreateThread(NULL, 0, reader_thread, s, 0, NULL);
    if (!s->reader) die("CreateThread()");

    STARTUPINFOEXW si = {.StartupInfo.cb = sizeof(si)};
    // Without this the child uses our stdio handles if they are redirected
    si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    si.StartupInfo.hStdInput = si.StartupInfo.hStdOutput = si.StartupInfo.hStdError = INVALID_HANDLE_VALUE;
    SIZE_T sz = 0;
    InitializeProcThreadAttributeList(NULL, 1, 0, &sz);
    si.lpAttributeList = malloc(sz);
    if (!si.lpAttributeList || !InitializeProcThreadAttributeList(si.lpAttributeList, 1, 0, &sz)) die("InitializeProcThreadAttributeList()");
    if (!UpdateProcThreadAttribute(si.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE, s->pc, sizeof(s->pc), NULL, NULL))
        die("UpdateProcThreadAttribute()");
    const BOOL ok = CreateProcessW(NULL, cmdline, NULL, NULL, FALSE, EXTENDED_STARTUPINFO_PRESENT, NULL, NULL, &si.StartupInfo, &s->pi);
    if (!ok) out("Failed to run: %ls with error: %lu\n", cmdline, GetLastError());
    DeleteProcThreadAttributeList(si.lpAttributeList);
    free(si.lpAttributeList);
    return ok;
}

static void
end_session(Session *s, DWORD timeout) {
    if (s->pi.hProcess) {
        if (WaitForSingleObject(s->pi.hProcess, timeout) != WAIT_OBJECT_0) {
            out("The child did not exit in time, terminating it\n");
            TerminateProcess(s->pi.hProcess, 1);
        }
        CloseHandle(s->pi.hProcess);
        CloseHandle(s->pi.hThread);
    }
    Sleep(300); // Let the last frame be rendered
    if (s->pc) s->api.close(s->pc);
    if (s->reader) {
        if (WaitForSingleObject(s->reader, 5000) != WAIT_OBJECT_0) {
            out("The output pipe was not closed by ConPTY\n");
            CancelSynchronousIo(s->reader);
            WaitForSingleObject(s->reader, 1000);
        }
        CloseHandle(s->reader);
    }
    CloseHandle(s->to_child);
    CloseHandle(s->from_child);
}

static unsigned needed_failures;

static void
result(const char *name, const char *status, bool ok, bool needed, const char *detail) {
    if (!ok && needed) needed_failures++;
    out("  %-32s %-9s%s%s\n", name, status, !ok && needed ? " (NEEDED) " : " ", detail ? detail : "");
}

static char *
next_line(FILE *f, char *buf, size_t sz) {
    if (!f || !fgets(buf, (int)sz, f)) return NULL;
    buf[strcspn(buf, "\r\n")] = 0;
    return buf;
}

static void
log_received(const char *title, const Buffer *b) {
    // The throughput test and image data are not interesting
    const size_t limit = 256 * 1024;
    fprintf(logfile, "\n--- %s: %zu bytes received\n", title, b->len);
    size_t run = 0, start = 0, logged = 0;
    for (size_t i = 0; i <= b->len && logged < limit; i++) {
        const char ch = i < b->len ? b->data[i] : 0;
        if (i < b->len && (ch == 'x' || ch == 'Q') && i > start && b->data[i - 1] == ch) {
            run++;
            continue;
        }
        if (run > 32) {
            escaped(logfile, b->data + start, i - start - run);
            fprintf(logfile, "<%c repeated %zu more times>", b->data[i - 1], run);
        } else if (i > start) escaped(logfile, b->data + start, i - start);
        logged += i - start - (run > 32 ? run : 0);
        start = i;
        run = 0;
    }
    fprintf(logfile, "\n--- end\n\n");
    fflush(logfile);
}

static bool
test_escape_codes(const ConPTYApi *api) {
    WCHAR exe[MAX_PATH], tmp[MAX_PATH], report_path[MAX_PATH], event_name[64], name[128], cmdline[3 * MAX_PATH];
    GetModuleFileNameW(NULL, exe, arraysz(exe));
    GetTempPathW(arraysz(tmp), tmp);
    if (!GetTempFileNameW(tmp, L"kcp", 0, report_path)) die("GetTempFileName()");
    _snwprintf(event_name, arraysz(event_name), L"Local\\kitty-conpty-probe-%lu", GetCurrentProcessId());
    _snwprintf(name, arraysz(name), L"%ls-ready", event_name);
    HANDLE ready = CreateEventW(NULL, FALSE, FALSE, name);
    _snwprintf(name, arraysz(name), L"%ls-sent", event_name);
    HANDLE sent = CreateEventW(NULL, FALSE, FALSE, name);
    if (!ready || !sent) die("CreateEvent()");
    _snwprintf(cmdline, arraysz(cmdline), L"\"%ls\" --child \"%ls\" %ls", exe, report_path, event_name);

    static Session s;
    const bool started = start_session(&s, api, cmdline);
    if (started) {
        const size_t num = arraysz(input_tests) + arraysz(native_input_tests);
        for (size_t i = 0; i < num; i++) {
            HANDLE handles[] = {ready, s.pi.hProcess};
            if (WaitForMultipleObjects(2, handles, FALSE, 60000) != WAIT_OBJECT_0) {
                out("The child stopped responding or exited early\n");
                break;
            }
            send_to_child(&s, i < arraysz(input_tests) ? input_tests[i].payload : native_input_tests[i - arraysz(input_tests)].payload);
            SetEvent(sent);
        }
    }
    end_session(&s, 60000);
    CloseHandle(ready);
    CloseHandle(sent);

    if (started) {
        const Buffer *r = &s.received;
        out("\nRequests made by ConPTY itself:\n");
        result("win32 input mode (?9001h)", find(r->data, r->len, "[?9001h") ? "yes" : "no", true, false, NULL);
        out("\nProgram to terminal:\n");
        for (size_t i = 0; i < arraysz(output_tests); i++) {
            const OutputTest *t = output_tests + i;
            const bool exact = find(r->data, r->len, t->payload) != NULL, arrived = exact || find(r->data, r->len, t->token);
            result(t->name, exact ? "ok" : (arrived ? "changed" : "LOST"), arrived, t->needed, NULL);
        }
        const char *before = find(r->data, r->len, ORDER_BEFORE), *mark = find(r->data, r->len, ORDER_MARK), *after = find(r->data, r->len, ORDER_AFTER);
        const bool in_order = before && mark && after && before < mark && mark < after;
        result("order is preserved", in_order ? "ok" : (mark ? "REORDERED" : "LOST"), in_order, true, NULL);
        size_t q = 0;
        for (size_t i = 0; i < r->len; i++) q += r->data[i] == 'Q';
        char detail[64];
        snprintf(detail, sizeof(detail), "%zu of %d bytes", q, GRAPHICS_CHUNK * GRAPHICS_CHUNKS);
        result("large kitty graphics image", q == GRAPHICS_CHUNK * GRAPHICS_CHUNKS ? "ok" : "LOST", q == GRAPHICS_CHUNK * GRAPHICS_CHUNKS, false, detail);

        FILE *f = _wfopen(report_path, L"rb");
        static char line[65536];
        out("\nQueries answered by the terminal:\n");
        for (size_t i = 0; i < arraysz(query_tests); i++) {
            const char *l = next_line(f, line, sizeof(line));
            const bool ours = l && strstr(l, query_tests[i].token);
            result(query_tests[i].name, ours ? "ok" : (l && *l ? "by ConPTY" : "NO REPLY"), ours, query_tests[i].needed, ours ? NULL : l);
        }
        out("\nTerminal to program:\n");
        for (size_t i = 0; i < arraysz(input_tests) + arraysz(native_input_tests); i++) {
            const InputTest *t = i < arraysz(input_tests) ? input_tests + i : native_input_tests + (i - arraysz(input_tests));
            const char *l = next_line(f, line, sizeof(line));
            const bool ok = l && strstr(l, t->expected);
            result(t->name, ok ? "ok" : (l && *l ? "changed" : "LOST"), ok, t->needed, ok ? NULL : l);
        }
        const char *l = next_line(f, line, sizeof(line));
        out("\nThroughput: %s MB/s\n", l ? l : "unknown");
        if (f) fclose(f);
        log_received("escape codes", r);
    }
    DeleteFileW(report_path);
    free(s.received.data);
    DeleteCriticalSection(&s.lock);
    return started;
}

static bool
wait_for_output(Session *s, const char *what, DWORD timeout) {
    const ULONGLONG end = GetTickCount64() + timeout;
    do {
        EnterCriticalSection(&s->lock);
        const bool found = find(s->received.data, s->received.len, what) != NULL;
        LeaveCriticalSection(&s->lock);
        if (found) return true;
        Sleep(50);
    } while (GetTickCount64() < end);
    return false;
}

static void
test_brush(const ConPTYApi *api) {
    WCHAR brush[MAX_PATH], home[MAX_PATH], cmdline[3 * MAX_PATH];
    out("\nbrush:\n");
    if (!SearchPathW(NULL, L"brush", L".exe", arraysz(brush), brush, NULL)) {
        out("  not found in PATH, skipped\n");
        return;
    }
    if (!GetEnvironmentVariableW(L"USERPROFILE", home, arraysz(home))) die("Reading USERPROFILE");
    for (WCHAR *p = home; *p; p++)
        if (*p == L'\\') *p = L'/';
    _snwprintf(cmdline, arraysz(cmdline), L"\"%ls\" --rcfile \"%ls/.config/bash/bashrc\"", brush, home);
    static Session s;
    if (start_session(&s, api, cmdline)) {
        Sleep(4000); // bashrc runs many programs
        const ULONGLONG start = GetTickCount64();
        send_to_child(&s, "echo probe-$((40+2))\r");
        const bool ran = wait_for_output(&s, "probe-42", 15000);
        char detail[64];
        snprintf(detail, sizeof(detail), "after %llu ms", GetTickCount64() - start);
        result("runs commands", ran ? "ok" : "FAILED", ran, true, detail);
        // What kitty would need bashrc to do to know the current directory
        send_to_child(&s, "cd /; PROMPT_COMMAND='printf \"\\e]7;cwd-%s\\a\" \"$PWD\"'\r");
        const bool reported = wait_for_output(&s, ESC "]7;cwd-", 5000);
        result("PROMPT_COMMAND can report cwd", reported ? "ok" : "FAILED", reported, true, NULL);
        send_to_child(&s, "exit\r");
    }
    end_session(&s, 10000);
    log_received("brush", &s.received);
    free(s.received.data);
    DeleteCriticalSection(&s.lock);
}

static void
test_conpty(const WCHAR *dll, bool with_brush) {
    out("\n==== %ls ====\n", dll ? dll : L"ConPTY built into Windows");
    HMODULE m = dll ? LoadLibraryExW(dll, NULL, LOAD_WITH_ALTERED_SEARCH_PATH) : GetModuleHandleW(L"kernel32.dll");
    if (!m) {
        out("Failed to load it, error: %lu\n", GetLastError());
        return;
    }
    const ConPTYApi api = {
        .create = (CreateFunc)(void *)GetProcAddress(m, "CreatePseudoConsole"),
        .close = (CloseFunc)(void *)GetProcAddress(m, "ClosePseudoConsole"),
    };
    if (!api.create || !api.close) {
        out("It has no ConPTY functions\n");
        return;
    }
    needed_failures = 0;
    if (!test_escape_codes(&api)) {
        out("\nThis ConPTY does not work, nothing was tested\n");
        return;
    }
    if (with_brush) test_brush(&api);
    out("\nNeeded features that failed: %u\n", needed_failures);
}

int
wmain(int argc, WCHAR **argv) {
    if (argc == 4 && wcscmp(argv[1], L"--child") == 0) return child_main(argv[2], argv[3]);
    SetConsoleOutputCP(CP_UTF8);
    logfile = fopen("conpty-probe.log", "wb");
    if (!logfile) die("Opening conpty-probe.log");
    // The environment kitty would set
    SetEnvironmentVariableW(L"TERM", L"xterm-kitty");
    SetEnvironmentVariableW(L"KITTY_WINDOW_ID", L"1");
    static const WCHAR *other_terminals[] = {L"WT_SESSION", L"WT_PROFILE_ID", L"TERM_PROGRAM", L"TERM_PROGRAM_VERSION", L"WEZTERM_PANE", L"WEZTERM_EXECUTABLE"};
    for (size_t i = 0; i < arraysz(other_terminals); i++) SetEnvironmentVariableW(other_terminals[i], NULL);

    OSVERSIONINFOW v = {.dwOSVersionInfoSize = sizeof(v)};
    LONG(WINAPI * get_version)(OSVERSIONINFOW *) = (void *)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion");
    if (get_version) get_version(&v);
    DWORD revision = 0, sz = sizeof(revision);
    RegGetValueW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion", L"UBR", RRF_RT_REG_DWORD, NULL, &revision, &sz);
    out("Windows %lu.%lu.%lu.%lu\n", v.dwMajorVersion, v.dwMinorVersion, v.dwBuildNumber, revision);

    bool with_brush = true;
    int num_dlls = 0;
    for (int i = 1; i < argc; i++) {
        if (wcscmp(argv[i], L"--no-brush") == 0) with_brush = false;
        else num_dlls++;
    }
    test_conpty(NULL, with_brush);
    for (int i = 1; i < argc; i++) {
        WCHAR full[MAX_PATH];
        if (wcscmp(argv[i], L"--no-brush") != 0 && GetFullPathNameW(argv[i], arraysz(full), full, NULL)) test_conpty(full, with_brush);
    }
    if (!num_dlls) {
        WCHAR path[MAX_PATH + 32];
        GetModuleFileNameW(NULL, path, MAX_PATH);
        WCHAR *slash = wcsrchr(path, L'\\');
        wcscpy(slash ? slash + 1 : path, L"conpty\\conpty.dll");
        if (GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES) test_conpty(path, with_brush);
    }
    out("\nThe full log is in conpty-probe.log\n");
    fclose(logfile);
    return 0;
}
// }}}
