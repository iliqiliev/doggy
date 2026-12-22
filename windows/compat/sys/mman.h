/*
 * Distributed under terms of the GPL3 license.
 */

#pragma once

#include <stddef.h>
#include <sys/types.h>

#define PROT_NONE 0
#define PROT_READ 1
#define PROT_WRITE 2
#define MAP_SHARED 1
#define MAP_PRIVATE 2
#define MAP_ANON 0x20
#define MAP_ANONYMOUS MAP_ANON
#define MAP_FAILED ((void *)-1)

// Only supports mapping files and anonymous memory with a system chosen address
void *mmap(void *addr, size_t length, int prot, int flags, int fd, off_t offset);
int munmap(void *addr, size_t length);
// The pages stay locked in the working set of the process, as with mlock()
// elsewhere, how much can be locked is limited by its minimum size
int mlock(const void *addr, size_t len);
int munlock(const void *addr, size_t len);
