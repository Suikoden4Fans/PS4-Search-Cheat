/*
 * cs_internal.h - helpers shared by the engine's own source files.
 * Not part of the public interface.
 */
#ifndef CS_INTERNAL_H
#define CS_INTERNAL_H

#include "cs_core.h"

/*
 * Big buffers go through the allocator set with cs_set_allocator().
 *   cs_big_alloc  zero filled block of n bytes, or NULL when out of memory
 *   cs_big_free   n must be the size that was given to cs_big_alloc;
 *                 a NULL pointer is ignored
 */
void *cs_big_alloc(size_t n);
void cs_big_free(void *p, size_t n);

/*
 * File helpers used when a file is replaced.
 *   cs_file_rename  0 when done; replaces an existing target
 *   cs_file_remove  result is ignored
 * The console's C library has no rename(), so the plugin build defines
 * CS_USE_SCE_FILES and gets the system calls instead.
 */
#ifdef CS_USE_SCE_FILES
int32_t sceKernelRename(const char *oldfilename, const char *newfilename);
int32_t sceKernelUnlink(const char *path);
#define cs_file_rename(from, to) (sceKernelRename((from), (to)) == 0 ? 0 : -1)
#define cs_file_remove(path) ((void)sceKernelUnlink((path)))
#else
#define cs_file_rename(from, to) rename((from), (to))
#define cs_file_remove(path) ((void)remove((path)))
#endif

#endif
