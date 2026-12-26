/* Subset of the UEFI 2.7 ABI used by malum_efi.c (UEFI specification, chapters 4, 7, 9.1, 12.4 and 12.9).
 * Members Malum does not call are void * so the table offsets stay correct. */
#ifndef MALUM_UEFI_H
#define MALUM_UEFI_H
#include <stddef.h>
#include <stdint.h>

typedef uint64_t efi_status;
typedef void *efi_handle;
#define EFI_ERROR_BIT (1ULL << 63)
#define EFI_INVALID_PARAMETER (EFI_ERROR_BIT | 2)
#define EFI_IS_ERROR(s) (((s) & EFI_ERROR_BIT) != 0)

typedef struct {
    uint32_t a;
    uint16_t b, c;
    uint8_t d[8];
} efi_guid;

typedef struct {
    uint64_t signature;
    uint32_t revision, header_size, crc32, reserved;
} efi_table_header;

typedef struct efi_text_output {
    void *reset;
    efi_status (*output_string)(struct efi_text_output *self, const uint16_t *text);
} efi_text_output;

typedef struct {
    uint32_t type;
    uint32_t pad;
    uint64_t phys, virt, pages, attribute;
} efi_memory_descriptor;

typedef struct {
    efi_table_header hdr;
    void *raise_tpl, *restore_tpl, *allocate_pages, *free_pages;
    efi_status (*get_memory_map)(uint64_t *size, void *map, uint64_t *key, uint64_t *desc_size,
                                 uint32_t *desc_ver);
    void *allocate_pool, *free_pool;
    void *create_event, *set_timer, *wait_for_event, *signal_event, *close_event, *check_event;
    void *install_protocol, *reinstall_protocol, *uninstall_protocol;
    efi_status (*handle_protocol)(efi_handle handle, const efi_guid *guid, void **iface);
    void *reserved, *register_notify, *locate_handle, *locate_device_path, *install_config_table;
    void *load_image, *start_image, *exit, *unload_image;
    efi_status (*exit_boot_services)(efi_handle image, uint64_t map_key);
    void *next_monotonic;
    efi_status (*stall)(uint64_t microseconds);
    void *set_watchdog, *connect_controller, *disconnect_controller;
    void *open_protocol, *close_protocol, *open_protocol_info, *protocols_per_handle;
    efi_status (*locate_handle_buffer)(uint32_t search, const efi_guid *guid, void *key, uint64_t *count,
                                       efi_handle **handles);
    efi_status (*locate_protocol)(const efi_guid *guid, void *registration, void **iface);
} efi_boot_services;

typedef struct {
    efi_table_header hdr;
    void *time[4], *virtual_map[2], *variables[3], *next_high_monotonic;
    void (*reset_system)(uint32_t type, efi_status status, uint64_t size, void *data);
} efi_runtime_services;

typedef struct {
    efi_table_header hdr;
    uint16_t *vendor;
    uint32_t revision, pad;
    efi_handle con_in_handle;
    void *con_in;
    efi_handle con_out_handle;
    efi_text_output *con_out;
    efi_handle con_err_handle;
    void *con_err;
    efi_runtime_services *runtime;
    efi_boot_services *boot;
} efi_system_table;

typedef struct {
    uint32_t revision, pad;
    efi_handle parent;
    void *system_table;
    efi_handle device;
    void *file_path, *reserved;
    uint32_t load_options_size, pad2;
    void *load_options, *image_base;
    uint64_t image_size;
} efi_loaded_image;

typedef struct {
    uint32_t version, width, height, format; /* format 1 = 32-bit BGR (x8r8g8b8 little endian) */
    uint32_t masks[4], pixels_per_line;
} efi_gop_mode_info;

typedef struct {
    uint32_t max_mode, mode;
    efi_gop_mode_info *info;
    uint64_t info_size, fb_base, fb_size;
} efi_gop_mode;

typedef struct {
    void *query_mode, *set_mode, *blt;
    efi_gop_mode *mode;
} efi_gop;

#define EFI_LOCATE_BY_PROTOCOL 2u
#define EFI_FILE_READ 1ULL
#define EFI_FILE_WRITE 2ULL
#define EFI_FILE_CREATE (1ULL << 63)
typedef struct efi_file {
    uint64_t revision;
    efi_status (*open)(struct efi_file *self, struct efi_file **file, const uint16_t *name, uint64_t mode,
                       uint64_t attributes);
    efi_status (*close)(struct efi_file *self);
    efi_status (*remove)(struct efi_file *self); /* also closes */
    void *read;
    efi_status (*write)(struct efi_file *self, uint64_t *size, const void *data);
} efi_file;

typedef struct efi_file_system {
    uint64_t revision;
    efi_status (*open_volume)(struct efi_file_system *self, efi_file **root);
} efi_file_system;

_Static_assert(offsetof(efi_boot_services, get_memory_map) == 56, "GetMemoryMap offset");
_Static_assert(offsetof(efi_boot_services, handle_protocol) == 152, "HandleProtocol offset");
_Static_assert(offsetof(efi_boot_services, exit_boot_services) == 232, "ExitBootServices offset");
_Static_assert(offsetof(efi_boot_services, stall) == 248, "Stall offset");
_Static_assert(offsetof(efi_boot_services, locate_protocol) == 320, "LocateProtocol offset");
_Static_assert(offsetof(efi_boot_services, locate_handle_buffer) == 312, "LocateHandleBuffer offset");
_Static_assert(offsetof(efi_file, write) == 40, "File Write offset");
_Static_assert(offsetof(efi_runtime_services, reset_system) == 104, "ResetSystem offset");
_Static_assert(offsetof(efi_system_table, con_out) == 64, "ConOut offset");
_Static_assert(offsetof(efi_system_table, boot) == 96, "BootServices offset");
_Static_assert(offsetof(efi_loaded_image, image_base) == 64, "ImageBase offset");
_Static_assert(offsetof(efi_gop_mode, fb_base) == 24, "FrameBufferBase offset");
#endif
