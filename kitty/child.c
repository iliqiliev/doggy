/*
 * child.c
 * Copyright (C) 2018 Kovid Goyal <kovid at kovidgoyal.net>
 *
 * Distributed under terms of the GPL3 license.
 */

#include "data-types.h"
#include "safe-wrappers.h"
#include <errno.h>
#include <string.h>

#ifdef _WIN32
// There is no fork() and no pty on Windows: children run in ConPTY, which
// kitty connects to with pipes, see kitty/win32.h
#include "win32.h"
#include "win32-sockets.h"

static const char **
string_list(PyObject *src) {
    const Py_ssize_t sz = PyTuple_GET_SIZE(src);
    const char **ans = calloc(sz + 1, sizeof(char *));
    if (!ans) {
        PyErr_NoMemory();
        return NULL;
    }
    for (Py_ssize_t i = 0; i < sz; i++) {
        PyObject *x = PyTuple_GET_ITEM(src, i);
        if (!PyUnicode_Check(x)) {
            free(ans);
            PyErr_SetString(PyExc_TypeError, "string tuple must have only strings");
            return NULL;
        }
        if (!(ans[i] = PyUnicode_AsUTF8(x))) {
            free(ans);
            return NULL;
        }
    }
    return ans;
}

static PyObject *
win32_reap_child_py(PyObject *self UNUSED, PyObject *args UNUSED) {
    int status = 0;
    const pid_t pid = win32_reap_child(&status);
    return Py_BuildValue("li", (long)pid, status);
}

static PyObject *
spawn_in_conpty(PyObject *self UNUSED, PyObject *args) {
    const char *exe, *cwd;
    PyObject *argv_p, *env_p;
    unsigned int cols, rows;
    unsigned long long stdin_handle = 0, extra_handle = 0;
    int inherit_cursor = 0;
    if (!PyArg_ParseTuple(
            args, "zzO!O!II|KKp", &exe, &cwd, &PyTuple_Type, &argv_p, &PyTuple_Type, &env_p, &cols, &rows, &stdin_handle, &extra_handle, &inherit_cursor))
        return NULL;
    const char **argv = string_list(argv_p);
    if (!argv) return NULL;
    const char **env = string_list(env_p);
    if (!env) {
        free(argv);
        return NULL;
    }
    int pty_fd = -1;
    pid_t pid;
    Py_BEGIN_ALLOW_THREADS;
    pid = win32_spawn(exe, argv, cwd, env, cols, rows, (void *)(uintptr_t)stdin_handle, (void *)(uintptr_t)extra_handle, inherit_cursor, &pty_fd);
    Py_END_ALLOW_THREADS;
    free(argv);
    free(env);
    if (pid < 0) return PyErr_Format(PyExc_OSError, "%s", win32_last_error_message());
    return Py_BuildValue("li", (long)pid, pty_fd);
}

// The ConPTY of a child, for the tests, which have no ChildMonitor to do its I/O {{{
static PyObject *
win32_pty_read_py(PyObject *self UNUSED, PyObject *args) {
    int fd;
    if (!PyArg_ParseTuple(args, "i", &fd)) return NULL;
    char buf[65536];
    ssize_t n;
    Py_BEGIN_ALLOW_THREADS;
    n = win32_pipe_read(fd, buf, sizeof(buf));
    Py_END_ALLOW_THREADS;
    if (n < 0) {
        if (errno == EAGAIN) Py_RETURN_NONE;
        return PyErr_SetFromErrno(PyExc_OSError);
    }
    return PyBytes_FromStringAndSize(buf, n);
}

static PyObject *
win32_pty_write_py(PyObject *self UNUSED, PyObject *args) {
    int fd;
    const char *data;
    Py_ssize_t sz;
    if (!PyArg_ParseTuple(args, "iy#", &fd, &data, &sz)) return NULL;
    ssize_t n;
    Py_BEGIN_ALLOW_THREADS;
    n = win32_pipe_write(fd, data, sz);
    Py_END_ALLOW_THREADS;
    if (n < 0) {
        if (errno == EAGAIN) return PyLong_FromLong(0);
        return PyErr_SetFromErrno(PyExc_OSError);
    }
    return PyLong_FromSsize_t(n);
}

static PyObject *
win32_pty_resize_py(PyObject *self UNUSED, PyObject *args) {
    int fd;
    unsigned int cols, rows;
    if (!PyArg_ParseTuple(args, "iII", &fd, &cols, &rows)) return NULL;
    if (!win32_pty_resize(fd, cols, rows)) return PyErr_Format(PyExc_OSError, "%s", win32_last_error_message());
    Py_RETURN_NONE;
}

static PyObject *
win32_pty_close_py(PyObject *self UNUSED, PyObject *args) {
    int fd;
    if (!PyArg_ParseTuple(args, "i", &fd)) return NULL;
    int ret;
    Py_BEGIN_ALLOW_THREADS;
    ret = win32_pipe_close(fd);
    Py_END_ALLOW_THREADS;
    if (ret != 0) {
        errno = EBADF;
        return PyErr_SetFromErrno(PyExc_OSError);
    }
    Py_RETURN_NONE;
}
// }}}

static PyObject *
win32_memory_of_process_py(PyObject *self UNUSED, PyObject *pid_) {
    const unsigned long pid = PyLong_AsUnsignedLong(pid_);
    if (PyErr_Occurred()) return NULL;
    size_t ans;
    if (!win32_memory_of_process(pid, &ans)) return PyErr_Format(PyExc_OSError, "%s", win32_last_error_message());
    return PyLong_FromSize_t(ans);
}

static PyObject *
win32_descendants_py(PyObject *self UNUSED, PyObject *pid_) {
    const unsigned long pid = PyLong_AsUnsignedLong(pid_);
    if (PyErr_Occurred()) return NULL;
    size_t count = 0;
    Win32Process *procs = win32_descendants(pid, &count);
    if (!procs) return PyErr_Format(PyExc_OSError, "%s", win32_last_error_message());
    PyObject *ans = PyList_New(0);
    for (size_t i = 0; i < count && ans; i++) {
        PyObject *item = Py_BuildValue("ku", procs[i].pid, procs[i].name);
        if (!item || PyList_Append(ans, item) != 0) Py_CLEAR(ans);
        Py_XDECREF(item);
    }
    free(procs);
    return ans;
}

static PyObject *
take_wide_string(wchar_t *s) {
    if (!s) Py_RETURN_NONE;
    PyObject *ans = PyUnicode_FromWideChar(s, -1);
    free(s);
    return ans;
}

static PyObject *
win32_process_info_py(PyObject *self UNUSED, PyObject *pid_) {
    const unsigned long pid = PyLong_AsUnsignedLong(pid_);
    if (PyErr_Occurred()) return NULL;
    wchar_t *exe, *cwd, *cmdline;
    bool ok;
    Py_BEGIN_ALLOW_THREADS;
    ok = win32_process_info(pid, &exe, &cwd, &cmdline);
    Py_END_ALLOW_THREADS;
    if (!ok) return PyErr_Format(PyExc_OSError, "%s", win32_last_error_message());
    PyObject *argv = NULL;
    if (cmdline) {
        int argc = 0;
        wchar_t **parts = win32_split_command_line(cmdline, &argc);
        free(cmdline);
        if (parts) {
            argv = PyList_New(argc);
            for (int i = 0; argv && i < argc; i++) {
                PyObject *x = PyUnicode_FromWideChar(parts[i], -1);
                if (!x) Py_CLEAR(argv);
                else PyList_SET_ITEM(argv, i, x);
            }
            free(parts);
            if (!argv) {
                free(exe);
                free(cwd);
                return NULL;
            }
        }
    }
    if (!argv) argv = Py_NewRef(Py_None);
    return Py_BuildValue("NNN", take_wide_string(exe), take_wide_string(cwd), argv);
}

static PyObject *
win32_process_environment_py(PyObject *self UNUSED, PyObject *pid_) {
    const unsigned long pid = PyLong_AsUnsignedLong(pid_);
    if (PyErr_Occurred()) return NULL;
    wchar_t *env;
    size_t len;
    Py_BEGIN_ALLOW_THREADS;
    env = win32_process_environment(pid, &len);
    Py_END_ALLOW_THREADS;
    if (!env) return PyErr_Format(PyExc_OSError, "%s", win32_last_error_message());
    PyObject *ans = PyUnicode_FromWideChar(env, len);
    free(env);
    return ans;
}

static PyObject *
win32_unix_send_py(PyObject *self UNUSED, PyObject *args) {
    const char *path, *data;
    Py_ssize_t sz;
    if (!PyArg_ParseTuple(args, "sy#", &path, &data, &sz)) return NULL;
    int ret = -1;
    Py_BEGIN_ALLOW_THREADS;
    int fd = win32_unix_connect(path);
    if (fd > -1) {
        ret = win32_socket_send_all(fd, data, sz);
        win32_socket_shutdown(fd, 2);
        win32_socket_close(fd);
    }
    Py_END_ALLOW_THREADS;
    if (ret != 0) return PyErr_SetFromErrnoWithFilename(PyExc_OSError, path);
    Py_RETURN_NONE;
}

static PyObject *
win32_unix_listen_py(PyObject *self UNUSED, PyObject *args) {
    const char *path;
    if (!PyArg_ParseTuple(args, "s", &path)) return NULL;
    char err[1024];
    int fd;
    Py_BEGIN_ALLOW_THREADS;
    fd = win32_unix_listen(path, err, sizeof(err));
    Py_END_ALLOW_THREADS;
    if (fd < 0) return PyErr_Format(PyExc_OSError, "%s", err);
    return PyLong_FromLong(fd);
}

static PyObject *
win32_handle_owned_by_current_user_py(PyObject *self UNUSED, PyObject *handle) {
    void *h = PyLong_AsVoidPtr(handle);
    if (!h && PyErr_Occurred()) return NULL;
    if (win32_kernel_object_owned_by_current_user(h)) Py_RETURN_TRUE;
    Py_RETURN_FALSE;
}

static PyObject *
win32_batch_command_line_py(PyObject *self UNUSED, PyObject *args) {
    const char *program;
    PyObject *argv_p;
    if (!PyArg_ParseTuple(args, "zO!", &program, &PyTuple_Type, &argv_p)) return NULL;
    if (!PyTuple_GET_SIZE(argv_p)) {
        PyErr_SetString(PyExc_ValueError, "No command to run");
        return NULL;
    }
    const char **argv = string_list(argv_p);
    if (!argv) return NULL;
    wchar_t *application, *cmdline;
    const bool ok = win32_batch_command_line(program, argv, &application, &cmdline);
    free(argv);
    if (!ok) return PyErr_Format(PyExc_OSError, "%s", win32_last_error_message());
    if (!application) Py_RETURN_NONE;
    return Py_BuildValue("NN", take_wide_string(application), take_wide_string(cmdline));
}

static PyMethodDef module_methods[] = {
    {"win32_process_info",
     (PyCFunction)win32_process_info_py,
     METH_O,
     "win32_process_info(pid) -> (path of the executable, current directory, command line as a list)\n\n"
     "Any of them is None when it cannot be read."},
    {"win32_process_environment",
     (PyCFunction)win32_process_environment_py,
     METH_O,
     "win32_process_environment(pid) -> The environment block of the process, NAME=VALUE strings separated by nuls"},
    {"win32_unix_send",
     (PyCFunction)win32_unix_send_py,
     METH_VARARGS,
     "win32_unix_send(path, data) -> None\n\nSend data to the AF_UNIX socket at path, which Python on Windows cannot do."},
    {"win32_unix_listen",
     (PyCFunction)win32_unix_listen_py,
     METH_VARARGS,
     "win32_unix_listen(path) -> fd\n\nListen on a new AF_UNIX socket at path, which Python on Windows cannot do."},
    {"win32_handle_owned_by_current_user",
     (PyCFunction)win32_handle_owned_by_current_user_py,
     METH_O,
     "win32_handle_owned_by_current_user(handle) -> bool\n\n"
     "Whether the kernel object of the handle, which needs READ_CONTROL access, is owned by the user of this process."},
    {"win32_descendants",
     (PyCFunction)win32_descendants_py,
     METH_O,
     "win32_descendants(pid) -> [(pid, name of the executable), ...]\n\n"
     "The processes started by the process with this pid and by those they started, parents before children."},
    {"win32_memory_of_process", (PyCFunction)win32_memory_of_process_py, METH_O, "win32_memory_of_process(pid) -> bytes of memory private to the process"},
    {"win32_reap_child",
     (PyCFunction)win32_reap_child_py,
     METH_NOARGS,
     "win32_reap_child() -> (pid, wait_status)\n\n"
     "As os.waitpid(-1, os.WNOHANG) for the children started by spawn_in_conpty(), only after the ChildMonitor has stopped,\n"
     "as it reaps them while it runs."},
    {"win32_pty_read",
     (PyCFunction)win32_pty_read_py,
     METH_VARARGS,
     "win32_pty_read(pty_fd) -> bytes\n\nRead the output of the ConPTY of a child started by spawn_in_conpty(), when it is not run by a ChildMonitor.\n"
     "Returns None when there is none yet, and an empty bytes object when the ConPTY was closed."},
    {"win32_pty_write",
     (PyCFunction)win32_pty_write_py,
     METH_VARARGS,
     "win32_pty_write(pty_fd, data) -> number of bytes written\n\nWrite to the ConPTY of a child started by spawn_in_conpty(), when it is not run by a "
     "ChildMonitor."},
    {"win32_pty_resize",
     (PyCFunction)win32_pty_resize_py,
     METH_VARARGS,
     "win32_pty_resize(pty_fd, cols, rows) -> None\n\nResize the ConPTY of a child started by spawn_in_conpty()."},
    {"win32_pty_close",
     (PyCFunction)win32_pty_close_py,
     METH_VARARGS,
     "win32_pty_close(pty_fd) -> None\n\nClose the ConPTY of a child started by spawn_in_conpty(), when it is not run by a ChildMonitor."},
    {"win32_batch_command_line",
     (PyCFunction)win32_batch_command_line_py,
     METH_VARARGS,
     "win32_batch_command_line(program, argv) -> (path of cmd.exe, command line) or None\n\n"
     "When program, or argv[0] when program is None, is a batch file, the program and command line that run it with argv\n"
     "quoted for cmd.exe, which interprets characters such as & in the arguments of batch files. None for other programs.\n"
     "Raises OSError when an argument cannot be passed to a batch file."},
    {"spawn_in_conpty",
     (PyCFunction)spawn_in_conpty,
     METH_VARARGS,
     "spawn_in_conpty(exe, cwd, argv, env, cols, rows, stdin_handle=0, extra_handle=0, inherit_cursor=False) -> (pid, pty_fd)\n\n"
     "Run exe, or argv[0] when exe is None, in a new ConPTY. pty_fd is for the ChildMonitor.\n"
     "stdin_handle, an inheritable handle, is the standard input of the child when not 0.\n"
     "extra_handle, another inheritable handle, is inherited by the child when not 0."},
    {NULL, NULL, 0, NULL} /* Sentinel */
};

bool
init_child(PyObject *module) {
    return PyModule_AddFunctions(module, module_methods) == 0;
}

#else
#include <unistd.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <termios.h>

// The env vars that are set in the child after fork(), each with a buffer of
// EXTRA_ENV_BUFFER_SIZE bytes after the array of pointers, see spawn()
#define EXTRA_ENV_COUNT 2
#define EXTRA_ENV_BUFFER_SIZE 128

static char **
serialize_string_tuple(PyObject *src, Py_ssize_t extra) {
    const Py_ssize_t sz = PyTuple_GET_SIZE(src);
    size_t required_size = sizeof(char *) * (1 + sz + extra);
    required_size += extra * EXTRA_ENV_BUFFER_SIZE;
    void *block = calloc(required_size, 1);
    if (!block) {
        PyErr_NoMemory();
        return NULL;
    }
    char **ans = block;
    for (Py_ssize_t i = 0; i < sz; i++) {
        PyObject *x = PyTuple_GET_ITEM(src, i);
        if (!PyUnicode_Check(x)) {
            free(block);
            PyErr_SetString(PyExc_TypeError, "string tuple must have only strings");
            return NULL;
        }
        ans[i] = (char *)PyUnicode_AsUTF8(x);
        if (!ans[i]) {
            free(block);
            return NULL;
        }
    }
    return ans;
}

static void
write_to_stderr(const char *text) {
    size_t sz = strlen(text);
    size_t written = 0;
    while (written < sz) {
        ssize_t amt = write(2, text + written, sz - written);
        if (amt == 0) break;
        if (amt < 0) {
            if (errno == EAGAIN || errno == EINTR) continue;
            break;
        }
        written += amt;
    }
}

#define exit_on_err(m)                    \
    {                                     \
        write_to_stderr(m);               \
        write_to_stderr(": ");            \
        write_to_stderr(strerror(errno)); \
        _exit(EXIT_FAILURE);              \
    }

static void
format_env_int(char *buf, size_t bufsz, const char *prefix, int val) {
    // Async-signal-safe replacement for snprintf(buf, bufsz, "%s%d", prefix, val), val must be >= 0
    size_t n = 0;
    while (*prefix && n + 1 < bufsz) buf[n++] = *prefix++;
    char digits[16];
    size_t nd = 0;
    unsigned int v = val < 0 ? 0 : (unsigned int)val;
    do {
        digits[nd++] = '0' + (v % 10);
        v /= 10;
    } while (v && nd < sizeof(digits));
    while (nd && n + 1 < bufsz) buf[n++] = digits[--nd];
    buf[n] = 0;
}

static void
mark_close_on_exec(int fd) {
    // Only async-signal-safe functions are used as this is called in the child after fork()
    int flags = fcntl(fd, F_GETFD);
    if (flags == -1) return; // fd is not open
    if (!(flags & FD_CLOEXEC)) {
        if (fcntl(fd, F_SETFD, flags | FD_CLOEXEC) == -1) exit_on_err("Failed to set the close-on-exec flag on an inherited file descriptor");
    }
}

static void
wait_for_terminal_ready(int fd) {
    char data;
    while (1) {
        int ret = read(fd, &data, 1);
        if (ret == -1 && (errno == EINTR || errno == EAGAIN)) continue;
        break;
    }
}

static PyObject *
spawn(PyObject *self UNUSED, PyObject *args) {
    PyObject *argv_p, *env_p, *handled_signals_p, *pass_fds;
    int master, slave, stdin_read_fd, stdin_write_fd, ready_read_fd, ready_write_fd, forward_stdio;
    const char *kitten_exe, *env_with_pid = NULL;
    char *cwd, *exe;
    if (!PyArg_ParseTuple(
            args,
            "ssO!O!iiiiiiO!spO!|z",
            &exe,
            &cwd,
            &PyTuple_Type,
            &argv_p,
            &PyTuple_Type,
            &env_p,
            &master,
            &slave,
            &stdin_read_fd,
            &stdin_write_fd,
            &ready_read_fd,
            &ready_write_fd,
            &PyTuple_Type,
            &handled_signals_p,
            &kitten_exe,
            &forward_stdio,
            &PyTuple_Type,
            &pass_fds,
            &env_with_pid))
        return NULL;
    // The pid of the child, at most 10 digits, is appended to it in the child
    if (env_with_pid && (!*env_with_pid || strlen(env_with_pid) + 11 > EXTRA_ENV_BUFFER_SIZE)) {
        PyErr_Format(PyExc_ValueError, "The env var to add the pid of the child to is empty or too long: %s", env_with_pid);
        return NULL;
    }
    char name[2048] = {0};
#ifdef __APPLE__
    // ttyname_r() on macOS calls lstat() on every entry in /dev until it finds
    // the pty, so a single stuck entry can hang it. ptsname_r() gets the name
    // from the master with an ioctl() instead.
    // See https://github.com/kovidgoyal/kitty/issues/10741
    int ret = ptsname_r(master, name, sizeof(name) - 1);
#else
    int ret = ttyname_r(slave, name, sizeof(name) - 1);
#endif
    if (ret != 0) {
        PyErr_SetFromErrno(PyExc_OSError);
        return NULL;
    }
#ifdef __APPLE__
    // The name came from master, ensure it refers to the same pty as slave
    struct stat slave_st, name_st;
    if (fstat(slave, &slave_st) != 0) {
        PyErr_SetFromErrno(PyExc_OSError);
        return NULL;
    }
    if (stat(name, &name_st) != 0) {
        PyErr_SetFromErrnoWithFilename(PyExc_OSError, name);
        return NULL;
    }
    if (slave_st.st_rdev != name_st.st_rdev) {
        PyErr_Format(PyExc_ValueError, "The slave fd %d is not the pty of the master fd %d (%s)", slave, master, name);
        return NULL;
    }
#endif
    char **argv = serialize_string_tuple(argv_p, 0);
    if (!argv) return NULL;
    char **env = serialize_string_tuple(env_p, EXTRA_ENV_COUNT);
    if (!env) {
        free(argv);
        return NULL;
    }
    int handled_signals[16] = {0}, num_handled_signals = MIN((int)arraysz(handled_signals), PyTuple_GET_SIZE(handled_signals_p));
    for (Py_ssize_t i = 0; i < num_handled_signals; i++) handled_signals[i] = PyLong_AsLong(PyTuple_GET_ITEM(handled_signals_p, i));
    if (PyErr_Occurred()) {
        free(argv);
        free(env);
        return NULL;
    }
    // Convert pass_fds to a C array before fork() so that no Python APIs are used in the child
    fd_set passed_fds;
    FD_ZERO(&passed_fds);
    bool has_preserved_fds = false;
    for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(pass_fds); i++) {
        PyObject *pfd = PyTuple_GET_ITEM(pass_fds, i);
        if (!PyLong_Check(pfd)) {
            free(argv);
            free(env);
            PyErr_SetString(PyExc_TypeError, "pass_fds must contain only integers");
            return NULL;
        }
        long fd = PyLong_AsLong(pfd);
        if (fd == -1 && PyErr_Occurred()) {
            free(argv);
            free(env);
            return NULL;
        }
        if (fd > -1 && fd < FD_SETSIZE) {
            FD_SET((int)fd, &passed_fds);
            has_preserved_fds = true;
        }
    }
    const size_t env_size = PyTuple_GET_SIZE(env_p);
    // The buffers for the extra env vars, after the pointers to all env vars
    // and the terminating NULL, see serialize_string_tuple()
    char *extra_env_buffers = (char *)(env + (env_size + EXTRA_ENV_COUNT + 1));
    size_t num_extra_env = 0;
#define add_extra_env(prefix, val)                                                                 \
    {                                                                                              \
        env[env_size + num_extra_env] = extra_env_buffers + num_extra_env * EXTRA_ENV_BUFFER_SIZE; \
        format_env_int(env[env_size + num_extra_env], EXTRA_ENV_BUFFER_SIZE, prefix, val);         \
        num_extra_env++;                                                                           \
    }

    // PyOS_AfterFork_Child() is deliberately not called in the child. It runs
    // Python code (at fork handlers, thread state re-initialization) and
    // allocates memory, and the Python docs only require it if the child will
    // call back into the interpreter, which ours never does as it execs.
    // Between fork() and exec() the child must use only async-signal-safe
    // functions, macOS kills children that do otherwise with SIGKILL.
    PyOS_BeforeFork();
    pid_t pid = fork();
    switch (pid) {
        case 0: {
            // child
            const struct sigaction act = {.sa_handler = SIG_DFL};

#define SA(which) \
    if (sigaction(which, &act, NULL) != 0) exit_on_err("sigaction() in child process failed");
            for (int si = 0; si < num_handled_signals; si++) { SA(handled_signals[si]); }
            // See _Py_RestoreSignals in signalmodule.c for a list of signals python nukes
#ifdef SIGPIPE
            SA(SIGPIPE)
#endif
#ifdef SIGXFSZ
            SA(SIGXFSZ);
#endif
#ifdef SIGXFZ
            SA(SIGXFZ);
#endif
#undef SA
            sigset_t signals;
            sigemptyset(&signals);
            if (sigprocmask(SIG_SETMASK, &signals, NULL) != 0) exit_on_err("sigprocmask() in child process failed");
            // Use only signal-safe functions (man 7 signal-safety)
            if (chdir(cwd) != 0) {
                if (access(".", X_OK) != 0) { // existing cwd does not exist or dont have permissions for it
                    if (chdir("/") != 0) {}   // ignore failure to chdir to /
                }
            };
            if (setsid() == -1) exit_on_err("setsid() in child process failed");

            // Establish the controlling terminal (see man 7 credentials)
            int tfd = safe_open(name, O_RDWR | O_CLOEXEC, 0);
            if (tfd == -1) exit_on_err("Failed to open controlling terminal");
            // On BSD open() does not establish the controlling terminal
            if (ioctl(tfd, TIOCSCTTY, 0) == -1) exit_on_err("Failed to set controlling terminal with TIOCSCTTY");
            safe_close(tfd, __FILE__, __LINE__);

            if (forward_stdio) {
                int fd = safe_dup(STDOUT_FILENO);
                if (fd < 0) exit_on_err("dup() failed for forwarded STDOUT");
                FD_SET(fd, &passed_fds);
                add_extra_env("KITTY_STDIO_FORWARDED=", fd);
                fd = safe_dup(STDERR_FILENO);
                if (fd < 0) exit_on_err("dup() failed for forwarded STDERR");
                FD_SET(fd, &passed_fds);
                has_preserved_fds = true;
            }

            // getpid() is async-signal-safe, the pid is the one the program
            // exec()ed below has, see launch --hold --wait-for-child-to-exit
            if (env_with_pid) add_extra_env(env_with_pid, getpid());

            // Redirect stdin/stdout/stderr to the pty
            if (safe_dup2(slave, STDOUT_FILENO) == -1) exit_on_err("dup2() failed for fd number 1");
            if (safe_dup2(slave, STDERR_FILENO) == -1) exit_on_err("dup2() failed for fd number 2");
            if (stdin_read_fd > -1) {
                if (safe_dup2(stdin_read_fd, STDIN_FILENO) == -1) exit_on_err("dup2() failed for fd number 0");
                safe_close(stdin_read_fd, __FILE__, __LINE__);
                safe_close(stdin_write_fd, __FILE__, __LINE__);
            } else {
                if (safe_dup2(slave, STDIN_FILENO) == -1) exit_on_err("dup2() failed for fd number 0");
            }
            safe_close(slave, __FILE__, __LINE__);
            safe_close(master, __FILE__, __LINE__);

            // Wait for READY_SIGNAL which indicates kitty has setup the screen object
            safe_close(ready_write_fd, __FILE__, __LINE__);
            wait_for_terminal_ready(ready_read_fd);
            safe_close(ready_read_fd, __FILE__, __LINE__);

            // Ensure any extra fds inherited from parent are closed by exec().
            // They are marked close-on-exec rather than closed, as on macOS
            // some of them may be guarded file descriptors created by system
            // frameworks such as Metal or libdispatch and calling close() on a
            // guarded file descriptor causes the kernel to kill the process
            // with SIGKILL (EXC_GUARD). Guarded file descriptors are always
            // close-on-exec so setting the flag on them is allowed.
            for (int c = 3; c < 256; c++) {
                if (!has_preserved_fds || !FD_ISSET(c, &passed_fds)) mark_close_on_exec(c);
            }

            extern char **environ;
            environ = env;
            execvp(exe, argv);
            // Report the failure and exec kitten instead, so that we are not left
            // with a forked but not exec'ed process
            write_to_stderr("Failed to launch child: ");
            write_to_stderr(exe);
            write_to_stderr("\nWith error: ");
            write_to_stderr(strerror(errno));
            write_to_stderr("\n");
            execlp(kitten_exe, "kitten", "__hold_till_enter__", NULL);
            _exit(EXIT_FAILURE);
            break;
        }
        case -1: {
            int saved_errno = errno;
            PyOS_AfterFork_Parent();
            errno = saved_errno;
            PyErr_SetFromErrno(PyExc_OSError);
            break;
        }
        default: PyOS_AfterFork_Parent(); break;
    }
#undef exit_on_err
#undef add_extra_env
    free(argv);
    free(env);
    if (PyErr_Occurred()) return NULL;
    return PyLong_FromLong(pid);
}

static PyMethodDef module_methods[] = {
    METHODB(spawn, METH_VARARGS), {NULL, NULL, 0, NULL} /* Sentinel */
};


bool
init_child(PyObject *module) {
    PyModule_AddIntMacro(module, CLD_KILLED);
    PyModule_AddIntMacro(module, CLD_STOPPED);
    PyModule_AddIntMacro(module, CLD_EXITED);
    PyModule_AddIntMacro(module, CLD_CONTINUED);
    if (PyModule_AddFunctions(module, module_methods) != 0) return false;
    return true;
}
#endif // _WIN32
