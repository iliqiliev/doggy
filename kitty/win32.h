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

// Plays a sound file, or the default beep of Windows when path is NULL, without waiting
void win32_play_sound(const char *path);
// Encodes a key event as in the win32-input-mode of ConPTY, as the fields of
// the KEY_EVENT_RECORD of the Windows console: CSI Vk ; Sc ; Uc ; Kd ; Cs ; Rc _
// The state of the modifiers is that of the key event being processed.
// Returns the number of bytes written to output.
int win32_encode_key_event(unsigned vk, unsigned scancode, bool extended, unsigned utf16_unit, bool down, unsigned repeat, char *output, size_t sz);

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
// Delivers these signals to the loop with this signal source. SIGUSR1 and
// SIGUSR2 are raised when other processes set the event named
// Local\kitty-signal-<pid of kitty>-<signal number>.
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
// Closes the pipes, and the ConPTY of the child if they have one, which ends
// the child. ConPTY is closed in a thread of the pool, as that can wait.
int win32_pipe_close(int fd);
// }}}

// Children in ConPTY {{{
// Runs the program exe, with the arguments argv, in a new ConPTY of this
// size, in cwd and with the environment env, both inherited when NULL. env
// is a list of "NAME=value" ending with NULL, all strings in UTF-8. When exe
// is NULL the program is argv[0], searched for as CreateProcess() does, in
// the PATH of kitty. Returns the process id and the pipes to the child as
// pty_fd, or -1 with errno set. When the child exits SIGCHLD is raised, see
// win32_raise_signal(), and the exit is reported by win32_reap_child().
// stdin_handle, when not NULL, is an inheritable handle that becomes the standard
// input of the child, its output still goes to ConPTY. extra_handle, when not
// NULL, is another inheritable handle for the child, such as the socket for
// remote control. These are the only handles the child inherits. When
// inherit_cursor is true, ConPTY asks the terminal where the cursor is and
// waits for the answer before showing any output of the child, which then
// starts there, below the output already on the screen.
pid_t win32_spawn(
    const char *exe,
    const char *const *argv,
    const char *cwd,
    const char *const *env,
    unsigned cols,
    unsigned rows,
    void *stdin_handle,
    void *extra_handle,
    bool inherit_cursor,
    int *pty_fd);
// If program, or argv[0] when program is NULL or empty, is a batch file, sets
// *application to the path of cmd.exe and *cmdline to the command line that
// runs it with argv quoted for cmd.exe, both to free(), see win32_spawn(),
// which does this itself. Otherwise both are NULL. Returns false with the
// error in win32_last_error_message() when an argument cannot be passed to
// a batch file.
bool win32_batch_command_line(const char *program, const char *const *argv, wchar_t **application, wchar_t **cmdline);
typedef struct {
    unsigned long pid;
    wchar_t name[260]; // of the executable
} Win32Process;
// The processes started by the process with this pid and by those they
// started, parents before children, in an array to free(), or NULL on failure
Win32Process *win32_descendants(unsigned long pid, size_t *count);
// The path of the executable, the current directory and the command line of
// the process with this pid, as wide strings to free(), any of which can be
// NULL when it is not wanted or cannot be read. The current directory has no
// trailing separator, except at the root of a drive. Returns false with the
// error in win32_last_error_message() when the process cannot be opened.
bool win32_process_info(unsigned long pid, wchar_t **exe, wchar_t **cwd, wchar_t **cmdline);
// The environment block of the process with this pid, NAME=VALUE strings
// each ending with a nul, with *len the number of characters, to free(), or
// NULL with the error in win32_last_error_message().
wchar_t *win32_process_environment(unsigned long pid, size_t *len);
// Whether the owner of the kernel object of this handle, which must have
// READ_CONTROL access, is the user of this process or the default owner of
// the objects it creates, which for elevated administrators is the
// Administrators group.
bool win32_kernel_object_owned_by_current_user(void *handle);

// The bytes of memory private to the process, as the private bytes of Task
// Manager. Sets the error in win32_last_error_message() on failure.
bool win32_memory_of_process(unsigned long pid, size_t *ans);
// Notifications, shown as balloons of an icon in the notification area,
// which Windows 10 and later show as toasts. Only one is shown at a time, a
// new one replaces the previous one. Must be called on the main thread, whose
// message loop delivers the clicks on them, to callback with the event:
// WIN32_NOTIFICATION_ACTIVATED or WIN32_NOTIFICATION_CLOSED.
enum { WIN32_NOTIFICATION_ACTIVATED, WIN32_NOTIFICATION_CLOSED };
typedef void (*win32_notification_callback)(unsigned long long id, int event);
bool win32_show_notification(unsigned long long id, const char *title, const char *body, bool silent, bool low_urgency, win32_notification_callback callback);
// Removes the icon, which would remain in the notification area after kitty exits
void win32_remove_notification_icon(void);
// Shows progress in the taskbar button of the window, in percent for the states
// with a value: green when normal, red for errors and yellow when paused. The
// states have the values of the OSC 9;4 escape code. Must be called on the main
// thread.
enum { WIN32_PROGRESS_NONE, WIN32_PROGRESS_NORMAL, WIN32_PROGRESS_ERROR, WIN32_PROGRESS_INDETERMINATE, WIN32_PROGRESS_PAUSED };
bool win32_set_taskbar_progress(void *hwnd, int state, unsigned percent);
// Splits a command line as Windows programs do, into an array to free() with
// its strings, or NULL on failure
wchar_t **win32_split_command_line(const wchar_t *cmdline, int *argc);
// Closes the ConPTY of a child, given its pipes, which stay open. ConPTY
// writes the last output of the child and then the output ends. ConPTY keeps
// running when the child exits, so this is how kitty learns of the end of
// its output. ConPTY ends the processes still attached to it.
void win32_pty_hangup(int pty_fd);
// Resizes the ConPTY of a child, given its pipes
bool win32_pty_resize(int pty_fd, unsigned cols, unsigned rows);
// Returns a child that exited and its POSIX wait status, as waitpid() with
// WNOHANG does, or 0 if none has exited since the last call. Exit codes over
// 255 are reported as 255.
pid_t win32_reap_child(int *status);
// Reports the exit of a process that kitty did not start in ConPTY, such as
// that of a background program, as win32_reap_child() does, for monitor_pid().
// already_gone is set when no process with the pid exists any more.
bool win32_watch_process(unsigned long pid, bool *already_gone);
// Describes the error of the last failed call, for messages to the user
const char *win32_last_error_message(void);
// }}}
