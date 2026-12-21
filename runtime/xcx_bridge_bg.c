// The bridge's background block (xcx_bridge_bg.h): made once by the game when XCX_BRIDGE_BACKGROUND=share
// (vk_background.c). No game code here, so tests/xcx_bridge_bg_check.c builds it on its own. As xcx_bridge_share.c.
#include "xcx_bridge_bg.h"
#include <stdio.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

void xbg_name(char *buf, size_t n, uint32_t pid) { snprintf(buf, n, "Local\\xcx-bridge-bg-%u", (unsigned)pid); }

int xbg_create(XbgBlock *m, uint32_t pid) {
    memset(m, 0, sizeof *m);
    xbg_name(m->name, sizeof m->name, pid);
    wchar_t wname[64];
    for (int i = 0;; i++)
        if (!(wname[i] = (wchar_t)(unsigned char)m->name[i])) break;
    // pagefile-backed: pages a producer never writes (the part of a slot past its picture) are never touched
    HANDLE h = CreateFileMappingW(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, (DWORD)(XBG_BYTES >> 32),
                                  (DWORD)XBG_BYTES, wname);
    if (!h) return 0;
    uint8_t *b = MapViewOfFile(h, FILE_MAP_ALL_ACCESS, 0, 0, (SIZE_T)XBG_BYTES);
    if (!b) {
        CloseHandle(h);
        return 0;
    }
    xbg_init(b, pid);
    m->b = b, m->handle = h;
    return 1;
}

void xbg_close(XbgBlock *m) {
    if (!m->b) return;
    xbr_put32(m->b + XBG_OFF_STATE, XBG_CLOSED);
    UnmapViewOfFile(m->b);
    CloseHandle((HANDLE)m->handle);
    m->b = NULL, m->handle = NULL;
}
#else
#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>

void xbg_name(char *buf, size_t n, uint32_t pid) { snprintf(buf, n, "/xcx-bridge-bg-%u", (unsigned)pid); }

int xbg_create(XbgBlock *m, uint32_t pid) {
    memset(m, 0, sizeof *m);
    xbg_name(m->name, sizeof m->name, pid);
    shm_unlink(m->name);   // a crashed process of the same pid left it: start clean
    int fd = shm_open(m->name, O_CREAT | O_EXCL | O_RDWR, 0600);
    if (fd < 0) return 0;
    if (ftruncate(fd, (off_t)XBG_BYTES) != 0) {
        close(fd);
        shm_unlink(m->name);
        return 0;
    }
    uint8_t *b = mmap(NULL, (size_t)XBG_BYTES, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    if (b == MAP_FAILED) {
        shm_unlink(m->name);
        return 0;
    }
    xbg_init(b, pid);
    m->b = b;
    return 1;
}

void xbg_close(XbgBlock *m) {
    if (!m->b) return;
    xbr_put32(m->b + XBG_OFF_STATE, XBG_CLOSED);
    munmap(m->b, (size_t)XBG_BYTES);
    shm_unlink(m->name);
    m->b = NULL;
}
#endif
