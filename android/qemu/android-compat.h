/* Force-included in QEMU: what Android's C library lacks before API 30. */
#pragma once
#if defined(__ANDROID__) && !defined(__ASSEMBLER__)
#include <errno.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <unistd.h>

#if __ANDROID_API__ < 30
struct statx;
static inline int statx(int dir, const char *path, int flags, unsigned mask, struct statx *out)
{
    return syscall(__NR_statx, dir, path, flags, mask, out);
}
#endif

/* QEMU creates a shared memory object and unlinks it at once: an unnamed one does the same. */
static inline int shm_open(const char *name, int flags, mode_t mode)
{
    return syscall(__NR_memfd_create, name, 1 /* MFD_CLOEXEC */);
}
static inline int shm_unlink(const char *name) { return 0; }
#endif
