/*
 * compat.c
 *
 * Distributed under terms of the GPL3 license.
 */

#define WIN32_LEAN_AND_MEAN
#include "compat.h"
#include "dlfcn.h"
#include "sys/mman.h"
#include <windows.h>
#include <bcrypt.h>
#include <winioctl.h>
#include <io.h>
#include <stdarg.h>

static int
set_errno_from_last_error(void) {
    switch (GetLastError()) {
        case ERROR_FILE_NOT_FOUND:
        case ERROR_PATH_NOT_FOUND:
        case ERROR_INVALID_NAME: errno = ENOENT; break;
        case ERROR_FILE_EXISTS:
        case ERROR_ALREADY_EXISTS: errno = EEXIST; break;
        case ERROR_FILENAME_EXCED_RANGE: errno = ENAMETOOLONG; break;
        case ERROR_NO_UNICODE_TRANSLATION: errno = EILSEQ; break;
        case ERROR_ACCESS_DENIED:
        case ERROR_SHARING_VIOLATION: errno = EACCES; break;
        case ERROR_INVALID_HANDLE: errno = EBADF; break;
        case ERROR_NOT_ENOUGH_MEMORY:
        case ERROR_OUTOFMEMORY:
        case ERROR_COMMITMENT_LIMIT: errno = ENOMEM; break;
        case ERROR_DISK_FULL: errno = ENOSPC; break;
        case ERROR_INVALID_PARAMETER: errno = EINVAL; break;
        case ERROR_DIRECTORY: errno = ENOTDIR; break;
        case ERROR_PRIVILEGE_NOT_HELD: errno = EPERM; break;
        case ERROR_DIR_NOT_EMPTY: errno = ENOTEMPTY; break;
        default: errno = EIO; break;
    }
    return -1;
}

// Environment and strings {{{
int
setenv(const char *name, const char *value, int overwrite) {
    if (!overwrite && getenv(name)) return 0;
    const errno_t ret = _putenv_s(name, value);
    if (ret) errno = ret;
    return ret ? -1 : 0;
}

int
unsetenv(const char *name) {
    return setenv(name, "", 1);
}

char *
strndup(const char *s, size_t n) {
    const size_t len = strnlen(s, n);
    char *ans = malloc(len + 1);
    if (ans) {
        memcpy(ans, s, len);
        ans[len] = 0;
    }
    return ans;
}

char *
stpcpy(char *dest, const char *src) {
    const size_t len = strlen(src);
    memcpy(dest, src, len + 1);
    return dest + len;
}

void *
memmem(const void *haystack, size_t hlen, const void *needle, size_t nlen) {
    if (!nlen) return (void *)haystack;
    const char *p = haystack;
    while (hlen >= nlen) {
        const char *q = memchr(p, *(const char *)needle, hlen - nlen + 1);
        if (!q) break;
        if (memcmp(q, needle, nlen) == 0) return (void *)q;
        hlen -= (q - p) + 1;
        p = q + 1;
    }
    return NULL;
}

void *
memrchr(const void *s, int c, size_t n) {
    const unsigned char *p = s;
    while (n--) {
        if (p[n] == (unsigned char)c) return (void *)(p + n);
    }
    return NULL;
}
// }}}

void
explicit_bzero(void *s, size_t n) {
    SecureZeroMemory(s, n);
}

// Files {{{
// POSIX code expects files to be binary, fopen(path, "r") included, so make
// that the default of the C runtime, for the whole process. Python always
// gives the mode of the files it opens.
__attribute__((constructor)) static void
set_binary_mode(void) {
    _set_fmode(_O_BINARY);
}

static WCHAR *
utf8_to_wide(const char *path) {
    const int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, NULL, 0);
    if (n <= 0) {
        set_errno_from_last_error();
        return NULL;
    }
    WCHAR *ans = malloc(n * sizeof(WCHAR));
    if (!ans) {
        errno = ENOMEM;
        return NULL;
    }
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, ans, n);
    return ans;
}

static bool
is_link_tag(DWORD tag) {
    return tag == IO_REPARSE_TAG_SYMLINK || tag == IO_REPARSE_TAG_MOUNT_POINT;
}

// Whether the file of h, opened with FILE_FLAG_OPEN_REPARSE_POINT, is a symbolic link or junction
static bool
handle_is_link(HANDLE h) {
    FILE_ATTRIBUTE_TAG_INFO info;
    if (!GetFileInformationByHandleEx(h, FileAttributeTagInfo, &info, sizeof(info))) return false;
    return (info.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) && is_link_tag(info.ReparseTag);
}

int
compat_open(const char *path, int flags, ...) {
    int mode = 0;
    if (flags & O_CREAT) {
        va_list ap;
        va_start(ap, flags);
        mode = va_arg(ap, int);
        va_end(ap);
    }
    WCHAR *wpath = utf8_to_wide(path);
    if (!wpath) return -1;
    DWORD access = 0, disposition, attrs = FILE_ATTRIBUTE_NORMAL;
    switch (flags & (_O_RDONLY | _O_WRONLY | _O_RDWR)) {
        case _O_WRONLY: access = GENERIC_WRITE; break;
        case _O_RDWR: access = GENERIC_READ | GENERIC_WRITE; break;
        default: access = GENERIC_READ; break;
    }
    if ((flags & (O_CREAT | O_EXCL)) == (O_CREAT | O_EXCL)) disposition = CREATE_NEW;
    else if ((flags & (O_CREAT | O_TRUNC)) == (O_CREAT | O_TRUNC)) disposition = CREATE_ALWAYS;
    else if (flags & O_CREAT) disposition = OPEN_ALWAYS;
    else if (flags & O_TRUNC) disposition = TRUNCATE_EXISTING;
    else disposition = OPEN_EXISTING;
    if ((flags & O_CREAT) && !(mode & _S_IWRITE)) attrs = FILE_ATTRIBUTE_READONLY;
    if (flags & _O_SHORT_LIVED) attrs = FILE_ATTRIBUTE_TEMPORARY;
    if (flags & _O_TEMPORARY) {
        attrs |= FILE_FLAG_DELETE_ON_CLOSE;
        access |= DELETE;
    }
    SECURITY_ATTRIBUTES sa = {.nLength = sizeof(sa), .bInheritHandle = !(flags & _O_NOINHERIT)};
    DWORD share = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;
    if (flags & O_DIRECTORY) {
        // Directories are not shared for deletion, so that they cannot be
        // renamed while open, see openat()
        share &= ~FILE_SHARE_DELETE;
        attrs |= FILE_FLAG_BACKUP_SEMANTICS;
        access = FILE_LIST_DIRECTORY | FILE_READ_ATTRIBUTES | SYNCHRONIZE;
    }
    // As on POSIX, files are not created through links
    if ((flags & (O_CREAT | O_EXCL)) == (O_CREAT | O_EXCL)) flags |= O_NOFOLLOW;
    HANDLE h = CreateFileW(wpath, access, share, &sa, disposition, attrs | ((flags & O_NOFOLLOW) ? FILE_FLAG_OPEN_REPARSE_POINT : 0), NULL);
    if (h != INVALID_HANDLE_VALUE && (flags & O_NOFOLLOW)) {
        FILE_ATTRIBUTE_TAG_INFO info;
        if (GetFileInformationByHandleEx(h, FileAttributeTagInfo, &info, sizeof(info)) && (info.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
            CloseHandle(h);
            if (is_link_tag(info.ReparseTag)) {
                free(wpath);
                errno = ELOOP;
                return -1;
            }
            // Other reparse points, such as the files of OneDrive, are opened as usual
            h = CreateFileW(wpath, access, share, &sa, disposition, attrs, NULL);
        }
    }
    free(wpath);
    if (h == INVALID_HANDLE_VALUE) return set_errno_from_last_error();
    if (flags & O_DIRECTORY) {
        BY_HANDLE_FILE_INFORMATION info;
        if (!GetFileInformationByHandle(h, &info) || !(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
            CloseHandle(h);
            errno = ENOTDIR;
            return -1;
        }
    }
    const int fd = _open_osfhandle((intptr_t)h, flags & (_O_APPEND | _O_RDONLY | _O_TEXT));
    if (fd < 0) {
        CloseHandle(h);
        errno = EMFILE;
        return -1;
    }
    if (!(flags & _O_TEXT)) _setmode(fd, _O_BINARY);
    return fd;
}

// The *at() functions {{{
static char *
wide_to_utf8(const WCHAR *w) {
    const int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, NULL, 0, NULL, NULL);
    char *ans = n > 0 ? malloc(n) : NULL;
    if (!ans) {
        errno = n > 0 ? ENOMEM : EILSEQ;
        return NULL;
    }
    WideCharToMultiByte(CP_UTF8, 0, w, -1, ans, n, NULL, NULL);
    return ans;
}

static bool
is_absolute_path(const char *path) {
    return path[0] == '/' || path[0] == '\\' || (path[0] && path[1] == ':');
}

// The path of path relative to the directory dirfd, NULL with errno set on failure
static char *
path_at(int dirfd, const char *path) {
    if (dirfd == AT_FDCWD || is_absolute_path(path)) {
        char *ans = strdup(path);
        if (!ans) errno = ENOMEM;
        return ans;
    }
    const HANDLE h = (HANDLE)_get_osfhandle(dirfd);
    if (h == INVALID_HANDLE_VALUE) {
        errno = EBADF;
        return NULL;
    }
    const DWORD cap = 32768;
    WCHAR *buf = malloc(cap * sizeof(WCHAR));
    if (!buf) {
        errno = ENOMEM;
        return NULL;
    }
    const DWORD n = GetFinalPathNameByHandleW(h, buf, cap, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    if (!n || n >= cap) {
        if (n) SetLastError(ERROR_FILENAME_EXCED_RANGE);
        set_errno_from_last_error();
        free(buf);
        return NULL;
    }
    // \\?\C:\x is C:\x and \\?\UNC\server\share is \\server\share
    const WCHAR *dir = buf;
    if (wcsncmp(buf, L"\\\\?\\UNC\\", 8) == 0) {
        dir = buf + 6;
        buf[6] = L'\\';
    } else if (wcsncmp(buf, L"\\\\?\\", 4) == 0) dir = buf + 4;
    char *udir = wide_to_utf8(dir);
    free(buf);
    if (!udir) return NULL;
    const size_t dlen = strlen(udir), plen = strlen(path);
    char *ans = malloc(dlen + plen + 2);
    if (!ans) {
        free(udir);
        errno = ENOMEM;
        return NULL;
    }
    memcpy(ans, udir, dlen);
    free(udir);
    ans[dlen] = '\\';
    memcpy(ans + dlen + 1, path, plen + 1);
    for (char *p = ans + dlen + 1; *p; p++)
        if (*p == '/') *p = '\\';
    return ans;
}

int
openat(int dirfd, const char *path, int flags, ...) {
    int mode = 0;
    if (flags & O_CREAT) {
        va_list ap;
        va_start(ap, flags);
        mode = va_arg(ap, int);
        va_end(ap);
    }
    char *full = path_at(dirfd, path);
    if (!full) return -1;
    const int ans = compat_open(full, flags, mode);
    const int saved = errno;
    free(full);
    errno = saved;
    return ans;
}

int
mkdirat(int dirfd, const char *path, int mode) {
    (void)mode;
    char *full = path_at(dirfd, path);
    if (!full) return -1;
    WCHAR *wpath = utf8_to_wide(full);
    free(full);
    if (!wpath) return -1;
    const BOOL ok = CreateDirectoryW(wpath, NULL);
    free(wpath);
    return ok ? 0 : set_errno_from_last_error();
}

int
symlinkat(const char *target, int dirfd, const char *path) {
    return symlinkat_of_type(target, dirfd, path, 0);
}

int
symlinkat_of_type(const char *target, int dirfd, const char *path, unsigned type) {
    char *full = path_at(dirfd, path);
    if (!full) return -1;
    // Links to directories are made differently from links to files. Links
    // to targets that do not exist are links to files, as with CreateSymbolicLink.
    char *resolved = NULL;
    if (is_absolute_path(target)) resolved = strdup(target);
    else {
        const char *sep = strrchr(full, '\\');
        const size_t dlen = sep ? (size_t)(sep - full) : 0, tlen = strlen(target);
        if ((resolved = malloc(dlen + tlen + 2))) {
            memcpy(resolved, full, dlen);
            resolved[dlen] = '\\';
            memcpy(resolved + dlen + 1, target, tlen + 1);
        }
    }
    WCHAR *wresolved = resolved && !type ? utf8_to_wide(resolved) : NULL;
    free(resolved);
    DWORD flags = SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE | (type == 2 ? SYMBOLIC_LINK_FLAG_DIRECTORY : 0);
    if (wresolved) {
        const DWORD attrs = GetFileAttributesW(wresolved);
        if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY)) flags |= SYMBOLIC_LINK_FLAG_DIRECTORY;
        free(wresolved);
    }
    WCHAR *wpath = utf8_to_wide(full);
    free(full);
    // Windows only follows relative targets with its own separator
    char *native = strdup(target);
    if (native) {
        for (char *p = native; *p; p++)
            if (*p == '/') *p = '\\';
    }
    WCHAR *wtarget = native ? utf8_to_wide(native) : NULL;
    free(native);
    int ans = -1;
    if (!wpath || !wtarget) errno = errno ? errno : ENOMEM;
    else ans = CreateSymbolicLinkW(wpath, wtarget, flags) ? 0 : set_errno_from_last_error();
    free(wpath);
    free(wtarget);
    return ans;
}
// }}}

static HANDLE
open_link(const char *path) {
    WCHAR *wpath = utf8_to_wide(path);
    if (!wpath) return INVALID_HANDLE_VALUE;
    HANDLE h = CreateFileW(
        wpath,
        FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        NULL,
        OPEN_EXISTING,
        FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS,
        NULL);
    if (h == INVALID_HANDLE_VALUE) set_errno_from_last_error();
    free(wpath);
    return h;
}

// The REPARSE_DATA_BUFFER of the DDK
typedef struct {
    ULONG tag;
    USHORT data_length, reserved;
    USHORT substitute_name_offset, substitute_name_length, print_name_offset, print_name_length;
    union {
        struct {
            ULONG flags;
            WCHAR path_buffer[1];
        } symlink;
        struct {
            WCHAR path_buffer[1];
        } mount_point;
    };
} ReparseData;

// The target of the link of h in UTF-8 with / as the separator, or -1 with errno set
static ssize_t link_target_into(HANDLE h, char *buf, size_t sz, char *data, char *utf8);

static ssize_t
link_target(HANDLE h, char *buf, size_t sz) {
    char *data = malloc(MAXIMUM_REPARSE_DATA_BUFFER_SIZE * 3);
    if (!data) {
        errno = ENOMEM;
        return -1;
    }
    const ssize_t ans = link_target_into(h, buf, sz, data, data + MAXIMUM_REPARSE_DATA_BUFFER_SIZE);
    const int saved_errno = errno;
    free(data);
    errno = saved_errno;
    return ans;
}

static ssize_t
link_target_into(HANDLE h, char *buf, size_t sz, char *data, char *utf8) {
    DWORD n = 0;
    if (!DeviceIoControl(h, FSCTL_GET_REPARSE_POINT, NULL, 0, data, MAXIMUM_REPARSE_DATA_BUFFER_SIZE, &n, NULL)) {
        if (GetLastError() == ERROR_NOT_A_REPARSE_POINT) {
            errno = EINVAL;
            return -1;
        }
        return set_errno_from_last_error();
    }
    const ReparseData *rd = (const ReparseData *)data;
    const WCHAR *names;
    if (rd->tag == IO_REPARSE_TAG_SYMLINK) names = rd->symlink.path_buffer;
    else if (rd->tag == IO_REPARSE_TAG_MOUNT_POINT) names = rd->mount_point.path_buffer;
    else {
        errno = EINVAL;
        return -1;
    }
    // The print name is the target as given when creating the link, the
    // substitute name is in the NT namespace: \??\C:\x
    const WCHAR *name = names + rd->print_name_offset / sizeof(WCHAR);
    int len = rd->print_name_length / sizeof(WCHAR);
    if (!len) {
        name = names + rd->substitute_name_offset / sizeof(WCHAR);
        len = rd->substitute_name_length / sizeof(WCHAR);
        if (len >= 4 && name[0] == L'\\' && name[1] == L'?' && name[2] == L'?' && name[3] == L'\\') {
            name += 4;
            len -= 4;
        }
    }
    if ((const char *)(name + len) > data + n) {
        errno = EIO;
        return -1;
    }
    const int ulen = len ? WideCharToMultiByte(CP_UTF8, 0, name, len, utf8, MAXIMUM_REPARSE_DATA_BUFFER_SIZE * 2, NULL, NULL) : 0;
    if (len && ulen <= 0) return set_errno_from_last_error();
    for (int i = 0; i < ulen; i++)
        if (utf8[i] == '\\') utf8[i] = '/';
    const size_t ans = (size_t)ulen < sz ? (size_t)ulen : sz;
    if (buf) memcpy(buf, utf8, ans);
    return buf ? (ssize_t)ans : ulen;
}

ssize_t
readlink(const char *path, char *buf, size_t sz) {
    HANDLE h = open_link(path);
    if (h == INVALID_HANDLE_VALUE) return -1;
    const ssize_t ans = link_target(h, buf, sz);
    const int saved_errno = errno;
    CloseHandle(h);
    errno = saved_errno;
    return ans;
}

static time_t
filetime_to_unix(FILETIME ft) {
    const uint64_t t = ((uint64_t)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
    return (time_t)(t / 10000000ULL) - 11644473600LL;
}

int
compat_lstat(const char *path, struct stat *st) {
    HANDLE h = open_link(path);
    if (h != INVALID_HANDLE_VALUE) {
        BY_HANDLE_FILE_INFORMATION info;
        if (handle_is_link(h) && GetFileInformationByHandle(h, &info)) {
            // As POSIX does for links: the size is that of the target, the
            // permissions are all allowed
            const ssize_t size = link_target(h, NULL, 0);
            CloseHandle(h);
            memset(st, 0, sizeof(*st));
            st->st_mode = S_IFLNK | 0777;
            st->st_nlink = 1;
            st->st_size = size > 0 ? size : 0;
            st->st_mtime = filetime_to_unix(info.ftLastWriteTime);
            st->st_atime = filetime_to_unix(info.ftLastAccessTime);
            st->st_ctime = filetime_to_unix(info.ftCreationTime);
            return 0;
        }
        CloseHandle(h);
    }
    return (stat)(path, st);
}

static void
fill_stat(const BY_HANDLE_FILE_INFORMATION *info, struct stat *st) {
    memset(st, 0, sizeof(*st));
    const bool is_dir = info->dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY;
    // As the C runtime does: permissions are from the read-only attribute
    st->st_mode = (is_dir ? S_IFDIR | 0555 : S_IFREG | 0444) | ((info->dwFileAttributes & FILE_ATTRIBUTE_READONLY) ? 0 : 0222);
    st->st_nlink = info->nNumberOfLinks;
    st->st_size = is_dir ? 0 : (off_t)(((uint64_t)info->nFileSizeHigh << 32) | info->nFileSizeLow);
    st->st_mtime = filetime_to_unix(info->ftLastWriteTime);
    st->st_atime = filetime_to_unix(info->ftLastAccessTime);
    st->st_ctime = filetime_to_unix(info->ftCreationTime);
}

int
compat_stat(const char *path, struct stat *st) {
    HANDLE h = open_link(path);
    if (h == INVALID_HANDLE_VALUE) return (stat)(path, st);
    const bool is_link = handle_is_link(h);
    CloseHandle(h);
    if (!is_link) return (stat)(path, st);
    WCHAR *wpath = utf8_to_wide(path);
    if (!wpath) return -1;
    h = CreateFileW(wpath, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
    free(wpath);
    if (h == INVALID_HANDLE_VALUE) return set_errno_from_last_error();
    BY_HANDLE_FILE_INFORMATION info;
    const bool ok = GetFileInformationByHandle(h, &info);
    if (!ok) set_errno_from_last_error();
    CloseHandle(h);
    if (!ok) return -1;
    fill_stat(&info, st);
    return 0;
}

int
mkostemp(char *name_template, int flags) {
    const size_t len = strlen(name_template);
    if (len < 6 || strcmp(name_template + len - 6, "XXXXXX") != 0) {
        errno = EINVAL;
        return -1;
    }
    static const char chars[] = "abcdefghijklmnopqrstuvwxyz0123456789"; // the filesystem is case insensitive
    for (int attempt = 0; attempt < 100; attempt++) {
        unsigned char r[6];
        arc4random_buf(r, sizeof(r));
        for (size_t i = 0; i < sizeof(r); i++) name_template[len - 6 + i] = chars[r[i] % (sizeof(chars) - 1)];
        const int fd = open(name_template, flags | O_CREAT | O_EXCL | O_RDWR | _O_BINARY, _S_IREAD | _S_IWRITE);
        if (fd != -1 || errno != EEXIST) return fd;
    }
    return -1;
}

static ssize_t
positioned_io(int fd, void *buf, size_t count, off_t offset, bool is_write) {
    HANDLE h = (HANDLE)_get_osfhandle(fd);
    if (h == INVALID_HANDLE_VALUE) {
        errno = EBADF;
        return -1;
    }
    // Reads and writes at an offset also move the file pointer on Windows, restore it, as POSIX requires
    LARGE_INTEGER pos, zero = {0};
    if (!SetFilePointerEx(h, zero, &pos, FILE_CURRENT)) return set_errno_from_last_error();
    OVERLAPPED o = {.Offset = (DWORD)offset, .OffsetHigh = (DWORD)((uint64_t)offset >> 32)};
    const DWORD sz = count > 0x40000000 ? 0x40000000 : (DWORD)count;
    DWORD n = 0;
    const BOOL ok = is_write ? WriteFile(h, buf, sz, &n, &o) : ReadFile(h, buf, sz, &n, &o);
    const DWORD err = ok ? 0 : GetLastError();
    SetFilePointerEx(h, pos, NULL, FILE_BEGIN);
    if (ok) return n;
    if (!is_write && err == ERROR_HANDLE_EOF) return 0;
    SetLastError(err);
    return set_errno_from_last_error();
}

ssize_t
pread(int fd, void *buf, size_t count, off_t offset) {
    return positioned_io(fd, buf, count, offset, false);
}

ssize_t
pwrite(int fd, const void *buf, size_t count, off_t offset) {
    return positioned_io(fd, (void *)buf, count, offset, true);
}

int
fsync(int fd) {
    return _commit(fd);
}
// }}}

// Memory {{{
int
posix_memalign(void **ans, size_t alignment, size_t size) {
    void *p = _aligned_malloc(size ? size : 1, alignment);
    if (!p) return ENOMEM;
    *ans = p;
    return 0;
}

void
free_aligned(void *p) {
    _aligned_free(p);
}

long
sysconf(int name) {
    if (name == _SC_PAGESIZE) {
        SYSTEM_INFO si;
        GetSystemInfo(&si);
        // Offsets passed to mmap() must be multiples of this, not of the page size
        return (long)si.dwAllocationGranularity;
    }
    errno = EINVAL;
    return -1;
}

int
set_current_thread_name(const char *name) {
    wchar_t wname[64];
    if (!MultiByteToWideChar(CP_UTF8, 0, name, -1, wname, sizeof(wname) / sizeof(wname[0]))) return EINVAL;
    return FAILED(SetThreadDescription(GetCurrentThread(), wname)) ? EINVAL : 0;
}

void *
mmap(void *addr, size_t length, int prot, int flags, int fd, off_t offset) {
    if (addr || !length) {
        errno = EINVAL;
        return MAP_FAILED;
    }
    const bool writable = prot & PROT_WRITE, copy_on_write = writable && (flags & MAP_PRIVATE);
    HANDLE file = INVALID_HANDLE_VALUE; // backed by the page file
    uint64_t size = length;
    if (flags & MAP_ANON) offset = 0;
    else {
        file = (HANDLE)_get_osfhandle(fd);
        if (file == INVALID_HANDLE_VALUE) {
            errno = EBADF;
            return MAP_FAILED;
        }
        size = 0; // the size of the file
    }
    const DWORD protect = file == INVALID_HANDLE_VALUE ? PAGE_READWRITE : (copy_on_write ? PAGE_WRITECOPY : (writable ? PAGE_READWRITE : PAGE_READONLY));
    HANDLE mapping = CreateFileMappingW(file, NULL, protect, (DWORD)(size >> 32), (DWORD)size, NULL);
    if (!mapping) {
        set_errno_from_last_error();
        return MAP_FAILED;
    }
    const DWORD access = file != INVALID_HANDLE_VALUE && copy_on_write ? FILE_MAP_COPY : (writable ? FILE_MAP_WRITE : FILE_MAP_READ);
    void *ans = MapViewOfFile(mapping, access, (DWORD)((uint64_t)offset >> 32), (DWORD)offset, length);
    if (!ans) set_errno_from_last_error();
    CloseHandle(mapping); // the view keeps it alive
    return ans ? ans : MAP_FAILED;
}

int
munmap(void *addr, size_t length) {
    (void)length;
    return UnmapViewOfFile(addr) ? 0 : set_errno_from_last_error();
}

int
mlock(const void *addr, size_t len) {
    return VirtualLock((void *)addr, len) ? 0 : set_errno_from_last_error();
}

int
munlock(const void *addr, size_t len) {
    return VirtualUnlock((void *)addr, len) ? 0 : set_errno_from_last_error();
}
// }}}

void
arc4random_buf(void *buf, size_t n) {
    if (!BCRYPT_SUCCESS(BCryptGenRandom(NULL, buf, (ULONG)n, BCRYPT_USE_SYSTEM_PREFERRED_RNG))) abort();
}

// Dynamic libraries {{{
static _Thread_local DWORD dl_error;

void *
dlopen(const char *path, int flags) {
    (void)flags;
    HMODULE ans = path ? LoadLibraryA(path) : GetModuleHandleW(NULL);
    if (!ans) dl_error = GetLastError();
    return ans;
}

void *
dlsym(void *handle, const char *name) {
    void *ans = (void *)GetProcAddress(handle, name);
    if (!ans) dl_error = GetLastError();
    return ans;
}

int
dlclose(void *handle) {
    if (FreeLibrary(handle)) return 0;
    dl_error = GetLastError();
    return -1;
}

char *
dlerror(void) {
    static _Thread_local char buf[256];
    if (!dl_error) return NULL;
    if (!FormatMessageA(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, NULL, dl_error, 0, buf, sizeof(buf), NULL))
        snprintf(buf, sizeof(buf), "error code: %lu", dl_error);
    dl_error = 0;
    return buf;
}
// }}}
