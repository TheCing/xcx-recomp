// The bridge's named shared-memory block (xcx_bridge_share.h): made once at start, written each game update by
// xcx_bridge_record.c. No game code here, so tests/xcx_bridge_share_check.c builds it on its own.
#include "xcx_bridge_share.h"
#include <stdio.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

void xbm_name(char *buf, size_t n, uint32_t pid) { snprintf(buf, n, "Local\\xcx-bridge-%u", (unsigned)pid); }

int xbm_create(XbmBlock *m, uint32_t pid, uint64_t session) {
    memset(m, 0, sizeof *m);
    xbm_name(m->name, sizeof m->name, pid);
    wchar_t wname[64];
    for (int i = 0;; i++)
        if (!(wname[i] = (wchar_t)(unsigned char)m->name[i])) break;
    HANDLE h = CreateFileMappingW(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0, XBM_BYTES, wname);
    if (!h) return 0;   // a mapping of that name already there (readers only open one) is taken over: xbm_init
    uint8_t *b = MapViewOfFile(h, FILE_MAP_ALL_ACCESS, 0, 0, XBM_BYTES);
    if (!b) {
        CloseHandle(h);
        return 0;
    }
    xbm_init(b, pid, session);
    m->b = b, m->handle = h;
    return 1;
}

void xbm_close(XbmBlock *m) {
    if (!m->b) return;
    xbr_put32(m->b + XBM_OFF_STATE, XBM_CLOSED);
    UnmapViewOfFile(m->b);
    CloseHandle((HANDLE)m->handle);
    m->b = NULL, m->handle = NULL;
}
#else
#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>

void xbm_name(char *buf, size_t n, uint32_t pid) { snprintf(buf, n, "/xcx-bridge-%u", (unsigned)pid); }

int xbm_create(XbmBlock *m, uint32_t pid, uint64_t session) {
    memset(m, 0, sizeof *m);
    xbm_name(m->name, sizeof m->name, pid);
    shm_unlink(m->name);   // a crashed process of the same pid left it: start clean
    int fd = shm_open(m->name, O_CREAT | O_EXCL | O_RDWR, 0600);
    if (fd < 0) return 0;
    if (ftruncate(fd, XBM_BYTES) != 0) {
        close(fd);
        shm_unlink(m->name);
        return 0;
    }
    uint8_t *b = mmap(NULL, XBM_BYTES, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    if (b == MAP_FAILED) {
        shm_unlink(m->name);
        return 0;
    }
    xbm_init(b, pid, session);
    m->b = b;
    return 1;
}

void xbm_close(XbmBlock *m) {
    if (!m->b) return;
    xbr_put32(m->b + XBM_OFF_STATE, XBM_CLOSED);
    munmap(m->b, XBM_BYTES);
    shm_unlink(m->name);
    m->b = NULL;
}
#endif
