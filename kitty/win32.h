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
