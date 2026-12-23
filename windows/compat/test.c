/*
 * Tests for compat.c, build with make -C windows and run on Windows or in Wine
 *
 * Distributed under terms of the GPL3 license.
 */

#include "compat.h"
#include "dlfcn.h"
#include "sys/mman.h"
#include <windows.h>

static int failures = 0;
#define check(x)                                                         \
    if (!(x)) {                                                          \
        failures++;                                                      \
        printf("FAILED line %d: %s (errno: %d)\n", __LINE__, #x, errno); \
    }

int
main(void) {
    char name[] = "compat-test-XXXXXX", buf[64] = {0};
    int fd = mkostemp(name, O_CLOEXEC);
    check(fd > -1);
    check(strcmp(name, "compat-test-XXXXXX") != 0);
    check(write(fd, "one\ntwo\n", 8) == 8); // no line ending translation
    check(pread(fd, buf, sizeof(buf), 4) == 4 && memcmp(buf, "two\n", 4) == 0);
    check(lseek(fd, 0, SEEK_CUR) == 8); // the position is unchanged
    check(pread(fd, buf, sizeof(buf), 100) == 0);
    check(pwrite(fd, "ONE", 3, 0) == 3);
    check(lseek(fd, 0, SEEK_CUR) == 8);
    check(fsync(fd) == 0);

    char *m = mmap(NULL, 8, PROT_READ, MAP_PRIVATE, fd, 0);
    check(m != MAP_FAILED && memcmp(m, "ONE\ntwo\n", 8) == 0);
    check(munmap(m, 8) == 0);
    m = mmap(NULL, 8, PROT_READ | PROT_WRITE, MAP_PRIVATE, fd, 0);
    check(m != MAP_FAILED);
    if (m != MAP_FAILED) {
        m[0] = 'x'; // copy on write, must not reach the file
        munmap(m, 8);
    }
    check(pread(fd, buf, 1, 0) == 1 && buf[0] == 'O');
    close(fd);
    check(mmap(NULL, 8, PROT_READ, MAP_PRIVATE, -1, 0) == MAP_FAILED);
    unlink(name);

    // A file deleted when it is closed, as the disk cache uses
    char tmp[] = "compat-test-XXXXXX";
    fd = mkostemp(tmp, O_CLOEXEC | _O_TEMPORARY | _O_SHORT_LIVED);
    check(fd > -1);
    check(pwrite(fd, "cached", 6, 1000) == 6 && pread(fd, buf, 6, 1000) == 6 && memcmp(buf, "cached", 6) == 0);
    check(ftruncate(fd, 0) == 0 && pread(fd, buf, 6, 1000) == 0);
    check(access(tmp, F_OK) == 0);
    close(fd);
    check(access(tmp, F_OK) != 0);
    // fopen() opens files in binary mode by default
    FILE *bf = fopen("compat-test-binary", "w");
    check(
        bf && fputs(
                  "a\nb\x1a"
                  "c",
                  bf) >= 0);
    fclose(bf);
    bf = fopen("compat-test-binary", "r");
    check(bf && fread(buf, 1, sizeof(buf), bf) == 5);
    fclose(bf);
    unlink("compat-test-binary");

    // open() as POSIX code expects it
    const char *uname = "compat-test-\xd0\x97\xd0\xb4\xd1\x80\xd0\xb0\xd0\xb2\xd0\xb5\xd0\xb9"; // Здравей, in UTF-8
    fd = open(uname, O_CREAT | O_EXCL | O_RDWR, 0600);
    check(fd > -1);
    check(write(fd, "a\nb", 3) == 3); // binary by default
    check(open(uname, O_CREAT | O_EXCL | O_RDWR, 0600) == -1 && errno == EEXIST);
    int fd2 = open(uname, O_RDONLY); // while it is open for writing
    check(fd2 > -1 && read(fd2, buf, sizeof(buf)) == 3 && memcmp(buf, "a\nb", 3) == 0);
    close(fd2);
    WCHAR wname[64];
    MultiByteToWideChar(CP_UTF8, 0, uname, -1, wname, 64);
    check(GetFileAttributesW(wname) != INVALID_FILE_ATTRIBUTES); // the name is right
    check(unlink(uname) == 0);                                   // while it is open
    close(fd);
    check(GetFileAttributesW(wname) == INVALID_FILE_ATTRIBUTES);
    check(open("compat-test-missing", O_RDONLY) == -1 && errno == ENOENT);
    // A file a client keeps open, deleted when it closes it, as Python's NamedTemporaryFile does
    fd = open("compat-test-tmp", O_CREAT | O_RDWR | _O_TEMPORARY, 0600);
    check(fd > -1 && write(fd, "x", 1) == 1);
    fd2 = open("compat-test-tmp", O_RDONLY);
    check(fd2 > -1 && read(fd2, buf, 1) == 1 && buf[0] == 'x');
    close(fd2);
    close(fd);
    check(access("compat-test-tmp", F_OK) != 0);

    explicit_bzero(buf, sizeof(buf));
    check(buf[0] == 0 && buf[sizeof(buf) - 1] == 0);

    const size_t sz = 10 * 1024 * 1024;
    m = mmap(NULL, sz, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    check(m != MAP_FAILED && m[0] == 0 && m[sz - 1] == 0);
    if (m != MAP_FAILED) {
        memset(m, 1, sz);
        check(munmap(m, sz) == 0);
    }

    void *p = NULL;
    check(posix_memalign(&p, 64, 100) == 0 && ((uintptr_t)p % 64) == 0);
    free_aligned(p);

    char *secret = malloc(64);
    check(secret && mlock(secret, 64) == 0 && munlock(secret, 64) == 0);
    free(secret);

    check(setenv("KITTY_COMPAT", "a", 1) == 0 && strcmp(getenv("KITTY_COMPAT"), "a") == 0);
    check(setenv("KITTY_COMPAT", "b", 0) == 0 && strcmp(getenv("KITTY_COMPAT"), "a") == 0);
    check(unsetenv("KITTY_COMPAT") == 0 && !getenv("KITTY_COMPAT"));

    char *s = strndup("abcdef", 3);
    check(s && strcmp(s, "abc") == 0);
    free(s);
    check(*stpcpy(buf, "xyz") == 0 && strcmp(buf, "xyz") == 0);
    const char *h = "aab-aabc";
    check(memmem(h, 8, "aabc", 4) == h + 4 && !memmem(h, 8, "zz", 2) && memmem(h, 8, "bc", 2) == h + 6);
    check(memrchr(h, 'a', 8) == h + 5 && !memrchr(h, 'z', 8));

    locale_t c = newlocale(LC_NUMERIC_MASK, "C", (locale_t)0);
    check(c && strtod_l("1.5", NULL, c) == 1.5);
    freelocale(c);

    void *lib = dlopen("kernel32.dll", RTLD_NOW);
    check(lib && dlsym(lib, "Sleep") && !dlsym(lib, "NoSuchFunction") && dlerror() && !dlerror());
    check(!dlopen("no-such-library.dll", RTLD_NOW) && dlerror());
    unsigned char r1[16] = {0}, r2[16] = {0};
    arc4random_buf(r1, 16);
    arc4random_buf(r2, 16);
    check(memcmp(r1, r2, 16) != 0);
    // Symbolic links, which need developer mode or the right to create them
    struct stat st;
    fd = open("compat-test-target", O_CREAT | O_WRONLY, 0600);
    check(fd > -1 && write(fd, "target", 6) == 6);
    close(fd);
    check(lstat("compat-test-target", &st) == 0 && S_ISREG(st.st_mode) && st.st_size == 6);
    check(readlink("compat-test-target", buf, sizeof(buf)) == -1 && errno == EINVAL);
    if (CreateSymbolicLinkA("compat-test-link", "compat-test-target", SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE)) {
        check(lstat("compat-test-link", &st) == 0 && S_ISLNK(st.st_mode) && st.st_size == 18);
        check(stat("compat-test-link", &st) == 0 && S_ISREG(st.st_mode) && st.st_size == 6);
        memset(buf, 0, sizeof(buf));
        check(readlink("compat-test-link", buf, sizeof(buf)) == 18 && strcmp(buf, "compat-test-target") == 0);
        check(readlink("compat-test-link", buf, 4) == 4);
        check(open("compat-test-link", O_RDONLY | O_NOFOLLOW) == -1 && errno == ELOOP);
        fd = open("compat-test-link", O_RDONLY);
        check(fd > -1 && read(fd, buf, 6) == 6 && memcmp(buf, "target", 6) == 0);
        close(fd);
        fd = open("compat-test-target", O_RDONLY | O_NOFOLLOW);
        check(fd > -1);
        close(fd);
        unlink("compat-test-link");
        check(CreateSymbolicLinkA("compat-test-link", "sub\\dangling", SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE));
        memset(buf, 0, sizeof(buf));
        check(lstat("compat-test-link", &st) == 0 && S_ISLNK(st.st_mode));
        check(stat("compat-test-link", &st) == -1 && errno == ENOENT);
        check(readlink("compat-test-link", buf, sizeof(buf)) == 12 && strcmp(buf, "sub/dangling") == 0);
        unlink("compat-test-link");
    } else printf("Skipped the tests of symbolic links, which cannot be created\n");
    check(lstat("compat-test-no-such-file", &st) == -1 && errno == ENOENT);
    unlink("compat-test-target");

    // Directory file descriptors and the *at() functions
    check(mkdirat(AT_FDCWD, "compat-test-dir", 0700) == 0);
    check(mkdirat(AT_FDCWD, "compat-test-dir", 0700) == -1 && errno == EEXIST);
    int dfd = open("compat-test-dir", O_RDONLY | O_DIRECTORY);
    check(dfd > -1);
    check(open("compat-test-dir/../compat-test.exe", O_RDONLY | O_DIRECTORY) == -1 && errno == ENOTDIR);
    // An open directory cannot be renamed, so its path keeps referring to it
    check(!MoveFileA("compat-test-dir", "compat-test-dir2"));
    check(mkdirat(dfd, "sub", 0700) == 0);
    int sfd = openat(dfd, "sub", O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
    check(sfd > -1);
    fd = openat(sfd, "f", O_CREAT | O_EXCL | O_WRONLY, 0600);
    check(fd > -1 && write(fd, "in sub", 6) == 6);
    close(fd);
    check(openat(sfd, "f", O_CREAT | O_EXCL | O_WRONLY, 0600) == -1 && errno == EEXIST);
    check(openat(dfd, "sub/f", O_RDONLY | O_DIRECTORY) == -1 && errno == ENOTDIR);
    fd = openat(dfd, "sub/f", O_RDONLY);
    check(fd > -1 && read(fd, buf, 6) == 6 && memcmp(buf, "in sub", 6) == 0);
    close(fd);
    check(openat(dfd, "missing", O_RDONLY) == -1 && errno == ENOENT);
    if (symlinkat("sub", dfd, "link-to-sub") == 0) {
        check(lstat("compat-test-dir/link-to-sub", &st) == 0 && S_ISLNK(st.st_mode));
        check(stat("compat-test-dir/link-to-sub", &st) == 0 && S_ISDIR(st.st_mode));
        // Links are not followed by O_NOFOLLOW and files are not created through them
        check(openat(dfd, "link-to-sub", O_RDONLY | O_DIRECTORY | O_NOFOLLOW) == -1 && errno == ELOOP);
        check(symlinkat("sub/f", dfd, "link-to-f") == 0);
        check(openat(dfd, "link-to-f", O_CREAT | O_EXCL | O_WRONLY, 0600) == -1 && errno == EEXIST);
        check(symlinkat("x", dfd, "link-to-f") == -1 && errno == EEXIST);
        memset(buf, 0, sizeof(buf));
        check(readlink("compat-test-dir/link-to-f", buf, sizeof(buf)) == 5 && strcmp(buf, "sub/f") == 0);
        fd = openat(dfd, "link-to-f", O_RDONLY);
        check(fd > -1 && read(fd, buf, 6) == 6 && memcmp(buf, "in sub", 6) == 0);
        close(fd);
        check(RemoveDirectoryA("compat-test-dir\\link-to-sub"));
        unlink("compat-test-dir/link-to-f");
    } else printf("Skipped the tests of symlinkat(), as symbolic links cannot be created\n");
    close(sfd);
    close(dfd);
    unlink("compat-test-dir/sub/f");
    check(RemoveDirectoryA("compat-test-dir\\sub") && RemoveDirectoryA("compat-test-dir"));

    printf(failures ? "%d checks failed\n" : "compat: all checks passed\n", failures);
    return failures ? 1 : 0;
}
