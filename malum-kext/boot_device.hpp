#pragma once
/* Ported from Pectin (github.com/Cosmo/pectin, 60541f9) by Cosmo; used with permission.
 *
 * Startup drive selection. Normally the packer already put /chosen "root-matching" into the Apple device tree
 * (malum_pack.py --root-partuuid). Where a boot loader passes a flattened device tree instead, the boot stage records its address in
 * /chosen "firmware-fdt" = <u64 pa, u64 size>, and this module takes root=PARTUUID=<GPT unique partition GUID> from that tree's
 * /chosen "bootargs". It becomes "root-matching" ({IOProviderClass=IOMedia, IOPropertyMatch={UUID=<GUID>}}), which XNU's
 * IOFindBSDRoot evaluates before rd=, so root is chosen by GPT identity instead of BSD unit order.
 *
 * Boot-arg `malum_bootdev=0` (default 1) disables deterministic root selection and disk deferral.
 */

#include <stddef.h>
#include <stdint.h>

namespace ravyn {
struct OSDictionary;
}

namespace ravyn::bootdev {

enum class Transport : uint8_t { Unknown = 0, Sd, Usb, Nvme, Other };

/* Stage 1 (before any storage driver publishes a disk): read the firmware FDT and, if the boot
 * partition records the startup partition, install /chosen "root-matching". */
void init() noexcept;

/* True if deterministic root selection is active (malum_bootdev != 0). */
bool is_enabled() noexcept;

/* True if the firmware's device tree named the startup partition (root=PARTUUID=...). */
bool has_recorded_root() noexcept;

/* Copies the firmware FDT recorded in /chosen "firmware-fdt" into kernel memory, independent
 * of init() and malum_bootdev. Returns nullptr on success (copy/length set; free with
 * release_firmware_fdt()) or a reason it is unavailable. */
const char *copy_firmware_fdt(uint8_t *&copy, uint32_t &length) noexcept;
void release_firmware_fdt(uint8_t *copy, uint32_t length) noexcept;


/* True if this 128-byte-or-larger GPT partition entry is the recorded startup partition
 * (same unique partition GUID, Apple APFS partition type). */
bool entry_is_recorded_root(const uint8_t *gpt_entry) noexcept;

/* Pre-root publication policy for a storage driver. `has_apfs`: the disk's GPT has an Apple
 * APFS partition; `holds_recorded_root`: one of its entries satisfies entry_is_recorded_root().
 * Returns true if the disk may be published before IOFindBSDRoot resolves root (as the startup
 * disk); false means the driver publishes it only after root is resolved. Logs the reason. */
bool publish_before_root(Transport transport, bool has_apfs, bool holds_recorded_root,
                         const char *who) noexcept;

/* The same IOMedia matching dictionary that was installed as /chosen "root-matching" (retained,
 * caller releases), or nullptr if no startup partition is recorded. `label` gets a printable
 * description ("PARTUUID=<GUID>"). */
OSDictionary *copy_root_media_matching(char *label, size_t label_len) noexcept;

/* After root is resolved (`root_id`: root_resolved()): wait on an own thread until APFS has
 * mounted the startup volume, then set /chosen "boot-uuid" to its volume group UUID. Set late
 * on purpose: before IOFindBSDRoot it would select the root device. */
void publish_boot_uuid(uint64_t root_id) noexcept;

/* After IOFindBSDRoot: looks up the IOMedia that became root (`root_name`, e.g. "disk1s3"),
 * logs it and checks it against the recorded partition. Returns its registry entry ID (0 if not
 * found). */
uint64_t root_resolved(const char *root_name) noexcept;

} // namespace ravyn::bootdev
