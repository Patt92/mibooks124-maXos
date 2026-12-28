#pragma once
/* Reads a file of the started system into kernel memory: firmware that must not lie in the kernel. */

#include "vma2_kpi.hpp"

namespace ravyn {

struct LoadedFile {
    uint8_t *bytes; /* kpi_IOFreeData(bytes, room); nullptr: error says why */
    uint32_t size, room;
    int error;
};

/* Waits up to wait_seconds for the file. Refuses files of most bytes or more. */
inline LoadedFile load_file(const char *path, uint32_t most, uint32_t wait_seconds) noexcept {
    constexpr int kFread = 1, kSystemSpace = 2, kEnoent = 2, kEnomem = 12, kEfbig = 27;
    LoadedFile f{nullptr, 0u, most, kEnoent};
    vnode *file = nullptr;
    for (uint32_t i = 0; i <= 2u * wait_seconds && !file; ++i) {
        if (i) kpi_IOSleep(500u);
        if (kpi_vnode_open(path, kFread, 0, 0, &file, kpi_vfs_context_current()) != 0) file = nullptr;
    }
    if (!file) return f;
    f.bytes = static_cast<uint8_t *>(kpi_IOMallocData(most));
    f.error = f.bytes ? 0 : kEnomem;
    while (f.error == 0 && f.size < most) {
        const uint32_t piece = most - f.size < 1u << 18 ? most - f.size : 1u << 18;
        int left = static_cast<int>(piece);
        f.error = kpi_vn_rdwr(0, file, reinterpret_cast<char *>(f.bytes + f.size), static_cast<int>(piece), f.size, kSystemSpace, 0,
                              kpi_vfs_context_ucred(kpi_vfs_context_current()), &left, kpi_current_proc());
        if (f.error || left == static_cast<int>(piece)) break;
        f.size += piece - static_cast<uint32_t>(left);
    }
    (void)kpi_vnode_close(file, kFread, kpi_vfs_context_current());
    if (f.error == 0 && f.size == most) f.error = kEfbig;
    if (f.error && f.bytes) {
        kpi_IOFreeData(f.bytes, most);
        f.bytes = nullptr;
    }
    return f;
}

/* Replaces the content of a file, which it creates for root to write and all to read. 0 or an error number. */
inline int save_file(const char *path, const void *bytes, uint32_t size) noexcept {
    constexpr int kFwrite = 2, kCreate = 0x200, kTruncate = 0x400, kSystemSpace = 2, kEio = 5;
    vnode *file = nullptr;
    int error = kpi_vnode_open(path, kFwrite | kCreate | kTruncate, 0644, 0, &file, kpi_vfs_context_current());
    if (error) return error;
    int left = static_cast<int>(size);
    error = kpi_vn_rdwr(1, file, static_cast<char *>(const_cast<void *>(bytes)), static_cast<int>(size), 0, kSystemSpace, 0,
                        kpi_vfs_context_ucred(kpi_vfs_context_current()), &left, kpi_current_proc());
    const int closed = kpi_vnode_close(file, kFwrite, kpi_vfs_context_current());
    return error ? error : closed ? closed : left ? kEio : 0;
}

} // namespace ravyn
