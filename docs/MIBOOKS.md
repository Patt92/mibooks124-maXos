# Xiaomi Mi Book S 12.4 (SC8180X, Snapdragon 8cx Gen 2) port — plan

> [!WARNING]
> **Planning stage.** The macOS kernel boots on the
> Mi Book S up to the search for a root device. The USB host controllers and the built-in keyboard work there. The code base is the earlier Malum port as of
> commit `66537f6` (copied 2026-12-25 to branch `mibooks`). Everything below "Hardware facts" is a plan, not
> a result.

## Ground rules

- Boot only from the external USB stick. Never write the internal NVMe, the Windows partitions, the Windows
  ESP, UEFI boot entries or Secure Boot settings.
- The GooglebookOS entries on the stick (EL2, EL1, rescue) stay untouched as the known-good fallback. Malum
  gets its own, additional GRUB entry and its own files on the stick ESP.
- No firmware is flashed. Recovery is always "pick another GRUB entry" or "boot Windows".

## Hardware facts (live inventory, 2026-12-25)

Taken over SSH from GooglebookOS (Linux 6.18.60, booted from USB in EL2). Raw data:
`logs/mibooks-inventory-20261225/` (`live.dtb`/`live.dts`, `dmesg.txt`, `iomem.txt`, `cpuinfo-irq.txt`).

| Area | Fact | Consequence for Malum |
|---|---|---|
| Exception level | `CPU: All CPU(s) started at EL2`, KVM VHE. EL2 via slbounce (Secure Launch, `tcblaunch.exe` 10.0.22621.6199). | Malum's EL2 stage can run, but it must be entered through slbounce's ExitBootServices hook. |
| CPUs | 8 × Kryo 485: cpu0–3 part `0x805` (A55-class, ≤ 1.77 GHz), cpu4–7 part `0x804` (A76-class, ≤ 2.99 GHz). MPIDR = `cpu << 8`. | `AFF_SHIFT 8`, 8 cores in two clusters. |
| Erratum | Linux: "Broken broadcast TLBI completion" (Kryo 4xx, needs repeated TLBI). | XNU has no workaround. Must be handled before SMP is trusted. |
| PSCI | v1.1 via SMC, OSI mode, SMCCC 1.1. | SMC conduit. |
| GIC | GICv3, GICD `0x17a00000`, GICR `0x17a60000` stride `0x20000`, 928 SPIs, no GICV, no ITS in use. | Standard GICv3 driver. |
| Timer | Arch timer 19.2 MHz. INTIDs from `live.dts`: secure physical 17, non-secure physical 18, virtual 19, hypervisor 16. Linux applies the erratum 1418040 workaround on cpu4–7. | Timer frequency and PPIs into the XNU device tree. `malum_el2` checks the rate per core. Relevance of 1418040 for XNU not checked. |
| Free RAM | UEFI memory map at ExitBootServices (`uefi-mmap.txt`): `0x100000000`–`0x27b9fffff` (5.9 GiB) has no firmware region. Second largest: `0xa0000000`–`0xffa75fff` (1.5 GiB). | Kernel and EL2 stage go above 4 GiB (`boards/mibooks.py`). `malum.efi` checks the range on every boot, because the map can change. |
| RAM | ~8 GB, `0x80000000`–`0x27b9fffff`, many firmware holes (`hyp@85700000`, RMTFS `0x85500000`, DSP regions in `0x8b700000`–`0x9aafffff`, …). | Memory map must exclude every reserved range, or the DSPs/hypervisor are overwritten. |
| Display | UEFI `simple-framebuffer` at `0x80600000`, 1600 × 2560, x8r8g8b8, stride 6400 (portrait DSI panel). | Usable as boot framebuffer for verbose boot text; no DPU driver needed at first. Portrait orientation. |
| USB | DWC3 ×3: xHCI `0xa400000` (host, internal: keyboard `2717:5032`), `0xa600000` (OTG, Type-C, boot stick `090c:1000`), `0xa800000` (host). | Existing shared xHCI/HID/bulk-storage code applies if controllers and PHYs stay up after ExitBootServices. |
| Network | Built in: only Wi-Fi (`ath10k_snoc`). USB adapter: Realtek RTL8153 (`0bda:8153`, bcdDevice 31.fd, 5 Gbit/s), behind a Genesys USB 3.2 hub (`05e3:0625`) that also carries the boot stick. | Configuration 2 of the adapter is standard CDC ECM (class 02/06, max. segment 1514), so a generic class driver can serve it. Hub support is required. |

## Device access and stick

- SSH as root, key only, with a dedicated known-hosts file (~/.ssh/malum-mibooks.known_hosts). The address and
  the exact commands are in the local logs/mibooks-inventory-20261225/access.txt. The key survives a
  reboot (seen 2026-12-25). Use one connection at a time: the device reset one of several parallel ones.
- The device has only Busybox tools and only Wi-Fi. It has one usable USB port: boot stick and
  Ethernet adapter share it through a hub. GooglebookOS boots from the stick behind that hub.
- Stick image a51.img (GooglebookOS, 8 GiB): the ESP is partition 4, start sector 8529920, FAT, label A51ESP.
  It holds \tcblaunch.exe, \EFI\BOOT\grub.cfg (1 = EL2, 2 = EL1, 3 = rescue, 4 = Windows), \A51\ (launcher,
  a51-qebspil.efi, Image, two DTBs) and \firmware\. Read it without mounting:
  MTOOLS_SKIP_CHECK=1 mdir -/ -i a51.img@@$((8529920*512)) ::/
- Before any write to a stick, identify it by size and model, never by a fixed device number.

## EL2 entry

The GooglebookOS launcher installs the EL2 DTB, starts a51-qebspil.efi, loads \A51\Image as a PE program, hooks
ExitBootServices (slbounce) and starts it. The hook returns in EL2 with the MMU on and HCR_EL2.{E2H,TGE} set
(slbounce c090a8c, src/trans.s, tb_longjmp). malum_el2 expects MMU off and E2H clear.

The first probe (2026-12-25, GRUB entry 7) drew a green bar on the Mi Book S: the chain reaches EL2, and turning
the MMU and VHE off afterwards works. Its ID register text was not recorded.

malum-xlate/build_efi.py builds, on the host only:

- malum.efi: prints CPU ID registers and the framebuffer, checks the free RAM range, leaves boot services, copies
  malum_el2 and an EL1 test to the addresses in boards/mibooks.py and enters malum_el2. Red bar: still EL1.
- malum_el2 (TARGET_MIBOOKS): eight cores, 19.2 MHz, and a text console on the framebuffer, turned to landscape
  (fb_console.h), because the board has no accessible UART.
- EL1 test (efi/el1_test.S) in the kernel's place: prints ID registers, starts cores 1-7 one by one
  through PSCI, shows the result for 60 s and resets. The last line must read id 20, a0 = 7, a1 = 7.
- malum-el2launch.efi: the launcher from the user's own image (SHA-256 checked) with \A51\Image replaced by
  \MALUM.EFI, which has the same length. The files therefore live in the ESP root, not in \MALUM\.

The EL1 test ran on the Mi Book S on 2026-12-25: all eight cores reached EL1 (PSCI rc 0, last line id 20, 7 of 7),
cpu0-3 MIDR 0x51df805e, cpu4-7 0x51df804e, MMFR0 0x101122 on every core (16 KiB pages supported), CNTFRQ 19.2 MHz.

## Kernel image (one core)

The target is macOS 27.3.1 (26C91), the project default. One command builds everything from the IPSW:

    ./system-image boot

It writes images/boot/MALUM.EFI, which belongs in the root of the stick's EFI partition, and keeps its intermediate files in
build/system-image/ and build/macos27-rootfs/. The profile config/system-image.json (template: config/system-image.example.json) needs
root_partuuid, the GPT GUID of the macOS APFS partition, and extra_cdhashes for a Metal bundle on the stick that is not the one in
prebuilt/. A fresh IPSW needs liblzfse on Linux (MALUM_LZFSE_SO). Each build has its own hash because of the random seed. The steps are
malum_xlate.py, inject_el1_shim.py, build_malum_kext.py, malum_pack.py and build_efi.py.

The runs below used 27.2.1 (26B131). The three VM pages sit at the same code in 27.3 and 27.3.1, 0x1ddf0 further up.

The board option of the shim selects the GICv3 model and moves three fixed
physical pages that AppleVirtualPlatform expects from Apple's VM into zeroed RAM (kernel_builds.vm_pages): the
UtilStorage device at 0x30010000, a config page at 0x400000 and a ring at 0x4ffff8. These are all callers of
IOMemoryDescriptor::withPhysicalAddress in that kext. Other ways to map a fixed address were not searched.

- Console: XNU draws into a 1280 x 800 buffer. Core 7 stays in EL2 and turns and doubles it onto the panel
  (fb_mirror.h), so XNU can use at most seven cores.
- Panic: XNU resets through PSCI (debug=0x14a). EL2 then shows the start of the panic log for three minutes and resets.

Runs on the Mi Book S, 2026-12-25. Both panics are external aborts (esr 0x96000010) on such a page:

1. lr 0xfffffe0008aa9774, UtilStorage. QEMU gives the same backtrace when that page is unmapped.
2. lr 0xfffffe0008ab8318, config offset 0x6cc. Reached after moving UtilStorage.

3. With all three pages moved: no panic. XNU boots through APFS, AMFI and network interface setup, the same end point as in
   QEMU, and stops there because no root device exists.

### USB (phase 2)

malum-kext/mibooks/ connects the shared xHCI, HID and mass storage driver to two DWC3 cores: 0xa600000 (Type-C, SMMU
stream 0x140) and 0xa400000 (keyboard, stream 0x60). UEFI's PHY and VBUS setup is kept. Before the first controller access
the driver reads the power domain and clocks in GCC and turns on what is off, then makes sure the SMMU passes the stream
untranslated. Each step is logged with the values found ([MIBOOKS-USB]). Power and SMMU logic is tested on a register model
(tests/mibooks_usb_driver.cpp). In QEMU the suite loads and refuses the foreign CPU, so no USB code ran there.

First run on the Mi Book S, 2026-12-25: power and clocks were already on for both cores. The SMMU had both streams set to
fault (sCR0 0x00230406, S2CR type 2) and accepted the bypass. Both controllers ran, DMA above 4 GiB worked, and the
built-in keyboard (2717:5032) was published as an IOHIDDevice. Its second interface was not (report descriptor of 512
bytes or more; the buffer is now 2048). The boot stick and the RTL8153 behind the USB 3 hub failed Address Device with a
transaction error, because the shared driver never sent SET_HUB_DEPTH (USB 3.2, 10.16.2.9).

Second run, 2026-12-26: with SET_HUB_DEPTH the boot stick answers behind the hub (090c:1000, mass storage). The log then
stops before the first disk line, and neither the RTL8153 nor the keyboard follow. The reason was
not USB: XNU's timer never fired. The EL1 shim enabled and dispatched INTID 27, but the SC8180X virtual timer is INTID 19,
so every sleeping thread slept forever and boot stopped early.

Third run, 2026-12-26, with INTID 19: XNU and core 7 stay alive together (167 s seen). The stick is read (USB disk
without APFS partition, published after root), the RTL8153 and both keyboard interfaces are found, and XNU waits for a
root IOMedia. No key press has been seen in HIDSTAT yet (reports=0).

The bottom 200 rows of the console belong to EL2 (fb_mirror.h): driver log lines appear there at once, and the first
row shows when core 7 and an XNU thread were last alive. If the XNU time stands still, threads no longer wake up.
QEMU has one security state (GICD_CTLR.DS = 1), so AppleARMGICv3 moves PPI 27 into Group 0 there and the timer stops too;
setting GICR_IGROUPR0 back through the gdb stub revives it. On hardware with DS = 0 that register ignores the write.

### Building kernel and macOS image

Step by step: [INSTALL.md](../INSTALL.md). Everything reads config/system-image.json, which is not in Git because it may hold a password.
./system-image stick combines the GooglebookOS image, the macOS image and MALUM.EFI into one file for dd. The macOS image alone does not boot:
its partition has a GUID of its own, which MALUM.EFI does not look for, and it has no launcher.

### macOS on the stick

malum-xlate/mibooks_stick.py copies the APFS and iSC partitions of a raw macOS image (27.3.1)
into the free space behind the GooglebookOS partitions, extends the GPT to the whole stick and replaces \MALUM.EFI. It
prints a plan unless --write is given, accepts only an unmounted USB disk whose partitions match the GooglebookOS image,
backs up the partition tables and reads everything back. The kernel finds its root through /chosen root-matching:
malum_pack.py --root-partuuid must name the GUID given to the tool.

First boot from the stick, 2026-12-26 (27.3.1, one core): XNU mounted its root and ran userspace (DriverKit launches,
pid 154) for more than eight minutes. After about 17,000 storage commands every bulk OUT command block timed out
(ep_state 1, phase 1) and all I/O failed; the first failure had scrolled away. The driver gave up after 5 s, ignored
failed cache flushes, and sent the next command after a failed Bulk-Only reset. It now waits 30 s, sleeps while waiting,
treats a failed flush as an error, and retries the reset for up to 30 s before the next command. The first six
failures stay on the EL2 strip in red.

Second boot, 2026-12-26: launchd reached "Early boot complete. Continuing system boot." (phase 2 acceptance, except that
no key press was checked). First failure: the 13-byte status block timed out after 30 s with the endpoint running, and the
retry after restarting the endpoint got it at once. So the stick was not busy; the controller did not resume the transfer,
probably after a missed ERDY. A later data stage got stuck the same way and Bulk-Only reset did not recover it. The driver
now restarts a stuck bulk endpoint every second without dropping the transfer, and the SC8180X host disables SuperSpeed park
mode and PHY suspend.

Third boot, 2026-12-26: the first failure was a babble (cc 3) on a 4 KiB read, then transaction errors (cc 4). Lost ready
signals, babble and transaction errors together suggest a bad link. The hub connects at 10 Gbit/s (speed 5), and the QMP PHY
keeps UEFI's tuning, while Linux programs its own. This cause was an assumption.

Fourth boot, 2026-12-26, same image, stick plugged in directly without the hub: the same failure after about 22,000
commands (730 s). So the hub and its 10 Gbit/s link are not the only cause. In the first failure a 64-block read got 13
bytes in its data stage, the size of a status block, and then no status. Bulk-Only reset helped twice, then failed.

Next image, not yet run on the device. The cause is still open; one suspicion is that core 7, which redrew the panel
without pause, starves the controller's FIFOs. Changes:

- Core 7 draws only changed rows, at most four times a second.
- Bulk endpoints send one packet per burst (kMaxBulkBurst).
- The link is held at 5 Gbit/s (DWC_usb31 LLUCTL.FORCE_GEN1).
- A status block that arrives in place of the data ends the command at once and the command is repeated.
- If Bulk-Only reset fails, the driver warm-resets the port and addresses and configures the disk again in the same slot.

Several things change at once, so a good run does not show which one helped.

Linux as a control, 2026-12-26 (GooglebookOS, 6.18.60, same stick and dock, usb-storage): 12 GB read in 48 s without a new
USB or I/O error, hub at 10 Gbit/s. So stick, dock and link can work; writes were not tested. Linux runs with PHY suspend
on (GUSB3PIPECTL 0x030e1002), SuperSpeed park mode allowed (GUCTL1 0x81001808) and no FORCE_GEN1 (LLUCTL 0x008b8000), so it
needs none of these three workarounds. The register values are in logs/mibooks-inventory-20261225/ (dwc3-linux.txt,
qmpphy-linux.txt). The matching values under XNU have not been read yet.

The same boot reported a bad block bitmap checksum on sda5 (GooglebookOS data), which mounted without errors in the inventory of 2026-12-25.
The LBAs in the photographed failures all lie in the Malum partition (from 16777216), behind sda5. The cause is unknown.

The Mi Book has one usable USB port, so the dock is required and is the setup that has to work.

Fifth boot, 2026-12-26, with the changes above and the dock: XNU panicked after 522 s, "initproc failed to start -- exit
reason namespace 2 subcode 0xa": launchd got SIGBUS. That fits a page that could not be read from the stick, but the panic
screen hid the driver lines, so it is not proven. The five changes did not make the run stable.

Next image, not yet run on the device:

- A bulk transfer is completed only by an event for one of its own TRBs. The driver used to take any event of the endpoint;
  one late event would have shifted data and status by one transfer. Ignored events are logged ("stale event ignored").
- The panic screen starts with the first six driver failures.
- Driver lines and the panic log are kept in RAM (boot_log.h). On its next start malum.efi writes them to MALUM-LOG.TXT
  on the ESP, and the USB registers as UEFI set them to MALUM-USB.TXT, for comparison with the Linux values. The log
  survives a reset in QEMU. Whether this device keeps its RAM over a reset is open; it cannot survive a power-off.

Charger, reported by the user on 2026-12-26: with a charger on the dock the tablet misbehaves in general (touch input, for
example), and the stick is often missing at boot, which the user puts down to the tablet turning on USB power late. The next
run is without the charger. Whether earlier failures depend on it is unknown; a stable run needs a repeat with the charger.

Sixth boot, 2026-12-26, dock without charger: babble (cc 3) on a 32 KiB read after about 1,080 commands, then transaction
errors (cc 4), failed reset recovery, and the same launchd panic at 524 s. So the read failure comes first, and the charger is
not the only cause. No stale event was among the first six failure lines. MALUM-LOG.TXT was not written on the next start:
the RAM log probably does not survive this device's reset.

MALUM-USB.TXT worked and shows that UEFI and Linux run the Type-C port's USB3 PHY differently (run6-MALUM-USB.TXT and
qmpphy-linux.txt in logs/mibooks-inventory-20261225/): in the active lane UCDR_SO_GAIN, VGA_CAL_CNTRL2 and six RX_MODE
values, the TX resistor codes, and values outside Linux's table. The DWC3 globals GCTL, GUCTL1 and GUSB3PIPECTL differ too.

Next image, not yet run on the device: the driver halts UEFI's controller, resets the PHY, starts it with the 94 registers
and values Linux uses (qmp_phy_sc8180x.hpp) and gives the core Linux's globals. The plug orientation is kept as UEFI chose
it. The guesses from before are gone: one packet per burst, FORCE_GEN1, no park mode and no PHY suspend (the last two stay on
the internal port). The console now redraws only changed pieces of 16 pixels; a full redraw took about 5 s.

Seventh boot, 2026-12-26, that image, no charger: the first failure is identical to the sixth boot's: tag 0x439, READ of 64
blocks at LBA 43674960, babble. The PHY did not report ready within 20 ms (status 0x68, lanes 0x02), yet the stick worked up
to that point. The same command failing with different PHY and burst settings speaks against signal quality. Under Linux
the place reads without error, 34 GB around it too, and 64 MiB around it equal the source image, so stick and data are fine.

Next image, not yet run: before macOS sees the disk the driver reads that place 16 times, then runs 6,000 mixed reads, then
five reads after 2 s idle each (SELFTEST lines; kDiskSelfTest, to be removed again). The first failure is logged with
time, TRB, port status and the commands before it, and the panic screen keeps 18 such lines. The PHY interface is no longer
held in reset while the PHY starts; Linux does not do that, and it may be why the PHY did not report ready.

Eighth boot, 2026-12-26, image 47876b7d, dock, no charger: all three SELFTEST steps passed (16 of 16, 6,000 of 6,000, 5 of 5),
launchd reached "Early boot complete", and at 807 s there was no USB storage failure. In the earlier runs with a known time
the first failure had come by then. One run does not prove a fix, and what helped is open: the PHY interface is no
longer held in reset, and the self-test shifts the timing. The PHY still reports "start FAILED" (0x68, later 0x69) although
UCDR_SO_GAIN reads back as Linux's value and the link works.

The internal keyboard delivers key presses: "first HID report" and HIDSTAT reports=28, errs=0. Phase 2 has thus met its
acceptance criterion as far as reports reaching the driver; text input in macOS is not shown yet. Seen in the same run and
not examined: DriverKit processes fail to start (vm_shared_region_map_file() kr=0x5), and lsd used 64% of the only core.

The same run then failed at 839 s: a command block timed out (ep_state 3), the hub still reported the stick connected and
enabled (0203), and the controller no longer answered commands (Reset Device timed out). So the eighth boot was no fix.

Driver bug found: a data stage of several TRBs that does not fit before the end of the ring wraps early (ring_wrap). The slots
skipped then kept the cycle bit of an older lap, which is valid again two laps later. The controller can then run an old TRB:
data and status land in the wrong transfer, or a short old buffer overflows (babble). That fits the 13 bytes instead of
data, the babble and the failure at the same command. A model of the ring shows 16 such states in 1,081 mixed commands and none in
the pattern of the self-test, which is why that passed. That this is the cause of every failure is not proven, the dead
controller at 839 s in particular. The bug is in the shared driver, so every earlier port had it too.

Next image, not yet run: ring_wrap marks the skipped slots (xhci_ring.hpp, test xhci_ring fails without it), ERSTBA is written high
half first as Linux does for every DWC3, and the self-test is off, so that the timing matches the runs that failed at tag 0x439.

Ninth boot, 2026-12-26, that image (8f0e265d), dock with charger, interim state: at 1,073 s no USB storage failure is pinned on
the strip, only the known PHY line. That is past the first failure of every earlier run whose time is known (the latest was
839 s), without the self-test. APFS still commits transactions (tx_flush, xid 850) and the keyboard delivered a report. The run
goes on; a second run of 30 minutes or more is needed before the ring bug counts as the cause.

Ninth boot, last photo: about 1,821 s (30 minutes), still no USB storage failure on the strip, and APFS still commits (xid 918).
This is one run; the next image repeats the test with the network driver added.

### Network (phase 3)

malum-kext/mibooks/usb_ecm.cpp drives a USB CDC ECM adapter as en0. Not yet run on the device. The shared xHCI driver reads all
configurations of a new device and, if one holds an ECM function (the RTL8153's second), selects it, sets up the bulk and
notification endpoints and passes the adapter on (xhci_net.hpp). Boards that set kNetDriver to null skip this. Received
frames and link notifications arrive through the event ring that the disk uses too; at most 49 network transfers are queued, so
that the 64 entries suffice. A halted endpoint, or one that has not sent for 5 s, is reset. Every 10 s, later every 80
seconds, the panel shows "[RAVYN-ECM] STAT". malum_eth=0 turns the driver off.

Descriptor parsing, the MAC string, notifications and the buffer order are host-tested (tests/usb_boot_driver.cpp, case usb_ecm, also
with the address and undefined behaviour sanitizers). The USB transfers and the interface under XNU are not tested yet:
QEMU has no such controller. The macOS image was built with root SSH, so that setup (key only) should apply here too.

Tenth boot, 2026-12-26 (image 7d2c45da): the adapter attaches, the link is up at 1000 Mbit/s, and 4,726 frames were received
without drops, errors or resets by 599 s, with no USB storage failure. macOS sent nothing (tx=0) and 192.168.255.183 did not
answer up to about 750 s. The driver did not count frames it refused because en0 was down or the length was wrong, so it is
open whether XNU sent any. The next image counts them and shows en0's flags and the number of ioctls. The network service is
created by the image's LaunchDaemon (networksetup -detectnewhardware), which may simply be late on one core.
WindowServer crashes in this run; not examined.

Same boot, later: tx=26 at 1,104 s, so the network service was only late. en0 got 192.168.255.183 by DHCP and answered ping, and
key-only root SSH worked at about 22 minutes uptime (phase 3 acceptance; the first banner took more than 130 s). netstat:
19,508 frames in, 578 out, no errors. Load average 86 to 89 on the only core; ssh-keygen, trustd, lsd and airportd use most
of it. No USB storage failure by 1,104 s, the second run past the earlier failure times. ifconfig reports "no media types"
because the driver returns an empty media list (cosmetic). First remote log: logs/mibooks-macos-20261226/diag1.txt.

End of that boot: 38 minutes uptime, no storage failure in the kernel log buffer, load 67. "shutdown -r now" over SSH worked:
the board reset and GooglebookOS, the GRUB default, was up again after about 2.5 minutes. WindowServer ended 17 times with
SIGABRT; ioreg shows no IOMobileFramebuffer and no IOFramebuffer, which is the likely reason (phase 4).

### Four cores

The erratum behind Linux's "Broken broadcast TLBI completion" is matched there for Kryo 4xx Gold only (part 0x804, here cpu4-7;
cpu_errata.c, arm64_repeat_tlbi_list), and so is the timer erratum 1418040 in this device's boot log. XNU on cpu0-3 (part 0x805)
therefore needs neither workaround. Core 7 runs the console in EL2 with its MMU off. Using cpu4-6 as well needs the repeated
TLBI first; the kernel has 24 TLBI instructions in 14 places.

Image a36dfce6 has cpus=4. In QEMU (own shim with timer PPI 27 and 64 redistributor frames) cores 1-3 come online and boot reaches the
same point as with one core.

First run with four cores, 2026-12-26: panic about 130 s after power-on, "auearlyboot[17] exited -- exit reason namespace 2
subcode 0x4", that is SIGILL in a boot-critical process. No USB failure line. The line that names the instruction
([EL1-(e) UNHANDLED EL0]) was not kept for the panic screen, so the cause is open. Checked: the shim's guard for a page that
another core is rewriting covers every replacement word.

Next image: that line is pinned, and for an unknown instruction the core cleans and invalidates its instruction cache and executes
the pc once more (MALUM_UNDEF_RETRY, this board only). One UNHANDLED line per pc with a valid instruction and no crash means a
stale instruction cache line; the same line twice on one core means the instruction is really missing.

Second run with four cores, 2026-12-26 (870ccf68): the same kind of panic at about 119 s, "init_featureflags[16]". Three pinned lines,
all pc=0x195165ef8 insn=0 pa=0x12ba6def8: the page held zeros. In a dyld shared cache extracted earlier (build not checked) neither
that page nor the one of the first panic contains a zero word, so code was missing, not unknown. The stale instruction cache
theory is refuted. Also ruled out: hardware dirty bit management, broken on these cores (erratum 1024718, Linux
cpu_has_broken_dbm). XNU's TCR_EL1 value 0x000800226511a511 leaves HA and HD off.

Suspicion, not proven: malum_el2 never set VTTBR_EL2. Its VMID tags EL1's TLB entries even with stage 2 off, and TLBI ...IS only
reaches entries with the sender's VMID. Core 0 comes from other EL2 software and cores 1-3 from a reset, so their VMIDs may differ. A
core would then keep using a page that another core has freed. One core cannot show this.

Next image: VTTBR_EL2 = 0 and TLBI ALLE1 on every XNU core, with the values found on the panel, and the word in DRAM (read by EL2
with its MMU off) added to the UNHANDLED line. If all cores show the same VMID, this suspicion is wrong.

Third run with four cores, 2026-12-26 (c4c7e3b2, VTTBR_EL2 set): no panic by 10 minutes uptime, past both earlier panics (about 119 s and
130 s). hw.activecpu is 4. The kernel log buffer shows no storage failure and no I/O error; UNHANDLED lines go to the EL2
strip only, so SSH cannot show them. SSH worked at about 7 minutes uptime (22 with one core). The VTTBR values found have not been read
from the panel yet, so the VMID explanation is supported by one run, not proven.
Load average 121: lsd keeps one core busy without pause, and WindowServer ends with SIGABRT again and again, which also starts
several ReportCrash services. Logs: logs/mibooks-macos-20261226/smp4-2.txt and smp4-3.txt.
At 17 minutes uptime: still four cores, no storage failure and no panic.

### Display service (phase 4)

Boot argument mibooks_gui=1. Not yet run on the device. The Mi Book uses the shared IOMobileFramebuffer service (display/framebuffer.cpp), frame
composer and software Metal device (display/metal_device.cpp) with its own back end, mibooks/present_sc8180x.cpp. WindowServer gets 1280 x
800; the driver composes the frame on the CPU, compares 16 x 16 tiles with the previous one and writes the changed ones, turned and
doubled, to UEFI's framebuffer (0x80600000, 1600 x 2560) through a write-combining mapping. The panel hardware is not
touched. Frames are paced at 60 Hz by the clock. The first frame stops EL2's console (HVC 0x7777000b); closing the
client or a panic brings it back.

Host tests: turning, doubling and tile comparison (tests/mibooks_panel_driver.cpp), the display tests for the shared parts. The Metal
bundle on the stick is not the one in prebuilt/; its CDHashes (2d3530b5..., 3c7b1760...) are passed with --extra-cdhashes.
To turn the display service off, build without mibooks_gui=1.

First run, 2026-12-26 (6d3f0524, four cores): the user saw the Apple logo with the progress bar on the panel. At 7 minutes uptime
WindowServer was running with runs=1 (it had aborted again and again without a display), loginwindow and SecurityAgent were
started, and no storage failure was logged. First frames: about 53 ms to compose and 38 ms to compare without any changed tile,
73 ms with all 4,000 tiles, so at most about 11 frames per second. Log: logs/mibooks-macos-20261226/gui-1.txt.

### Speed

Measured over SSH on that run, under a load of about 118: md5 of 64 MB took 3.6 s user and 3.9 s system time, and a pure Perl loop
also spent about half its time in the kernel. That is far too slow for these cores even at a low clock. Open: the real clock, and what
interrupts user code.

Next image, not yet run: the kext selects the fastest regular row of the firmware's frequency table for cores 0-3 and the L3 cache
(cpufreq_sc8180x.hpp; malum_clk=0 turns it off) and logs the state it found. malum_el2 also sets MDCR_EL2 and HSTR_EL2, which it never
did, so that no debug or PMU access traps. At 40 s to about 19 minutes a thread logs the clock measured with interrupts masked and
open, and the EL2 trap rate ([MIBOOKS-CLK]).

The user saw the login window on the run before that image (about 25 minutes after the start) and calls it very slow.

Run with the clock change, 2026-12-26 (19cf4626): core 1 measures 1762 MHz with interrupts masked, but only 535 MHz with them open, although
the best of 32 tries counts. So interrupts, not the clock, take about 70 percent. 22,457 EL2 traps per second. en0 answered after about
2 minutes, SSH at 6. The frequency the firmware had left was not captured.

VMApple XNU passes pointer authentication keys to the hypervisor (HVC 0xc1000003 to 0xc1000005) at ten places on kernel entry, exit and
thread switch; malum_el2 only answers 0. Next image (db5c4cf1), not yet run: inject_el1_shim.py replaces these ten calls by
"mov x0, #0" on this board, and [MIBOOKS-IRQ] lines show which interrupt fires, what an EL2 trap costs and which traps remain.

Result, 2026-12-26: EL2 traps fell from 22,457 to between 11 and 50 per second; one costs 13 us. The open clock stayed at 521 to 538 MHz (three cores
measured). The cause: INTID 28 was pending in 128 of 128 samples with a wait of 0 us. That is the PPI of the EL2 virtual timer (CNTHV) in
Arm's assignment; Linux does not use it here. Nobody had turned it off, and XNU has no handler that clears it.

Next image: malum_el2 disables both EL2 timers, and the shim disables every PPI except the virtual timer on each core before XNU enables its
own (MALUM_DROP_FOREIGN_PPIS, this board only). Breadcrumb 0x6601 shows what the firmware had enabled, 0x6602 that INTID 28 came back.

Result, 2026-12-26 (1b1adfd8): fixed. 1765 MHz masked and open (core 2); the next interrupt comes after about 2 ms. SSH worked at 54 s uptime
instead of 4 to 7 minutes. A Perl loop of 2 million rounds takes 0.55 s of CPU time; before, 400,000 took 5.6 s. The firmware's clock was
not the problem: it had left cores 0-3 at 1670 MHz and L3 at 1536 MHz. Logs: logs/mibooks-macos-20261226/irq-1.txt to irq-3.txt.

The user logged in with the built-in keyboard about 2 minutes after that start and reached Setup Assistant. It is still slow: at 9 minutes
WindowServer and iconservicesagent each used about 1.5 cores. A frame takes about 13 ms to compose and 11.6 ms to write out.

### Touchpad

Interface 1 of the keyboard (2717:5032) is a Windows Precision Touchpad. macOS has no driver for it, so it stayed dead. The xHCI driver
now reads its certificate (feature 6), switches it to touchpad mode (features 3 and 8) and hands macOS a mouse with a wheel instead
(hid_touchpad.hpp): one finger moves, a tap clicks, two fingers scroll, a two finger tap or press is the right button. Only this
pad's exact report layout is accepted. The log line is "precision touchpad, certificate=... mode=... switches=...".
Host-tested (case touchpad in tests/usb_boot_driver.cpp). Not yet run on the device (daf29697): whether the pad accepts the switch, pointer
speed and scroll direction.

### Seven cores (cores 4-6)

The timer erratum 1418040 only concerns AArch32 user space (Linux v6.18 arch/arm64/Kconfig), which macOS does not have. Erratum 1286807
does concern cores 4-7: inject_el1_shim.py replaces the 21 broadcast TLBI instructions of 26C91 by branches to stubs that do TLBI, DSB ISH,
TLBI (patch_repeat_tlbi); the original DSB follows. The kext selects the fastest regular clock for CPU4-7 too, reads the chip's temperature
sensors once a second and lowers the core clocks in steps from 85 degrees, back up at 75 ([MIBOOKS-HEAT]).

The touchpad works on the device (daf29697, reported by the user: pointer, click and right click; scrolling not judged yet).

Image aa701514 has cpus=7. In QEMU cores 1-6 come online and boot reaches the usual end. Not yet run on the device. Before it, with four
cores: 4 million rounds of a Perl loop take 0.92 s alone, 0.93 s four times in parallel, 1.64 s seven times
(logs/mibooks-macos-20261226/par-4cores.txt). The four-core image is kept on the stick as \MALUM-4C.EFI; to go back, copy it over \MALUM.EFI.

Result, 2026-12-26 (aa701514): seven cores on the device, SSH at 54 s uptime. CPU4-7 went from 825 to 2995 MHz (core 5 measures 2967).
Four minutes of seven processes that fork, fill and check memory: about 87,000 rounds, no wrong byte, no panic; hottest sensor 57 degrees,
no limit step (stress-7cores-1.txt). XNU takes all cores for equal (hw.nperflevels=1), and 18 of 20 single tasks ran on a slow core.

Next image (bab077e4), not yet run on the device: XNU's cores 0-2 are the fast ones (boards/mibooks.py CPU_ORDER). malum_el2 starts XNU on core 4; core 0
waits in EL2 until XNU starts it. In QEMU the cores come online in the order 4, 5, 6, 0, 1, 2, 3. aa701514 is kept as \MALUM-7C.EFI.

Result, 2026-12-26 (bab077e4): 20 of 20 single tasks run on a fast core, 39 of 40 with two at a time. The Perl loop takes 0.18 s alone instead of
0.92 s with four cores. The user logged in and reports it stable, "not yet fast". Idle, neither WindowServer nor the disk is busy.

### Disk reads

The stick reads 25 MB/s in 256 KiB commands and 39 MB/s in 64 KiB ones at the same places (disk-sizes-1.txt). GooglebookOS reads the same stick
at up to 256 MB/s in 256 KiB and 133 to 157 MB/s in 64 KiB (disk-linux-1.txt); 16 KiB takes about as long on both. So the driver or its clocks lose the time
during the data transfer. Linux sets the USB cores' bus clock to 200 MHz (GCC 0xf020 = 0x105); the driver never touched it.

Result, 2026-12-26 (649bb2db): with the clock set, the speeds are the same (disk-sizes-2.txt), so it was not the cause; the value found was
no longer in the kernel log. Memory is not slow either: 13.2 GB/s for dd from /dev/zero, 12.9 under Linux.

Next image, not yet run: before macOS sees the disk, the driver reads 6 MiB with each of three settings and keeps the fastest: as found; with
Linux's receive threshold (GRXTHRCFG 0x00b00000, UEFI leaves 0x04f30000); and also with Normal instead of the core's own memory type in
the SMMU bypass entry (S2CR). The results are in the kernel log (READTEST) and in the I/O registry (MalumReadTest0 to 2, MalumReadSetting).

### Memory

Until 649bb2db XNU got one contiguous range, 0x100000000 to 0x27ba00000, and reported 5.9 of 8 GB. 0xa0000000 to 0xffa75fff is free too.

Next image, not yet run on the device: the whole layout starts at 0xa0000000. 0xffa74000 to 0x1001fffff stays out: UEFI's runtime
memory and ACPI tables, and the zeroed pages at 0x100000000. XNU still creates a vm_page for each of these pages, because it derives a page's
address from its index, but pmap_startup() no longer puts them on the free list (inject_el1_shim.patch_memory_hole). malum.efi checks
both ranges, and that nothing uses the load area before ExitBootServices. QEMU boots it with seven cores to the usual
end, and in its memory none of the 483 pages of the hole is on a list while the pages next to it are (476,671 pages in all).

On the stick since 2026-12-25: \MALUM.EFI (now the kernel image), \MALUM-EL2LAUNCH.EFI and GRUB entry 7 (default and entries 1-6
unchanged). To undo: copy \EFI\BOOT\grub.cfg.before-malum over grub.cfg and delete both files.

Measured on 2026-12-26 with that image: hw.memsize 7930363904 (7.39 GiB). XNU starts at 0xa0000000; the 512 MiB below belong
mostly to firmware (modem, audio, Wi-Fi, secure world). Linux counts about 77 MiB there as free, in three pieces.

Disk reads, same run: 25.9 MB/s with the controller as found, 318.5 MB/s with Linux's receive threshold (GRXTHRCFG 0x00b00000),
measured before XNU mounts the stick. Under macOS, random places: 64 MB/s at 16 KiB, 248 to 274 MB/s from 64 KiB up.

### Wi-Fi (WCN3990)

The Wi-Fi firmware runs on the modem processor. a51-qebspil.efi starts that processor before either system, for GRUB entry 7 as well,
because both use the same launcher (\qebspil.log on the ESP). Linux only attaches ("attached to EFI-started PAS 4").

On 2026-12-26 the firmware reported ready under macOS (WLAN.HL.3.2.0.c8-00423, chip 0x30224, as under Linux). What it took:

- Contact within about a minute. The modem starts at ExitBootServices and gave up at 74 s of the system counter when nobody answered; the driver now
  attaches before the USB controllers start.
- The state words (SMP2P) in both directions. Without ours the modem opens no channel.
- Remote storage at once, with empty partitions as in GooglebookOS, and the service locator. Both are in the driver (malum-kext/qcom/qmi.hpp).
- The file server for wlanmdsp.mbn (4.3 MB in 1.8 s) and the WLFW exchange, in malum-wlan/malum-modemd.pl.

Reading the partitions of other processors in shared memory seems to reset the chip: it restarted by itself during a dump of all 2 MiB.

Still missing: copy engine rings at 0x18800000 with SMMU stream 0x640, then HTC, WMI and HTT (reference: Linux ath10k_snoc), then scan, WPA2 and an
interface towards macOS.

The firmware files stay outside Git: build/wlan-firmware/, copied from the device's own GooglebookOS.

### Starting Malum once by itself

GRUB starts entry 7 while \MALUM-ONCE exists on the ESP; malum.efi removes the file before anything else. GooglebookOS stays the default. Tested in QEMU
with the stick's own GRUB on a FAT image, and on the device on 2026-12-26. The menu before the change is grub.cfg.before-once. A panic returns to the menu after three
minutes, and a kernel whose scheduler stands still for five minutes is reset by EL2 (not yet seen on the device).

## Phases

Each phase ends with an observable acceptance criterion. Only then the next one starts.

### Phase 0 — Boot path on the host (no device writes)

1. **EFI entry for the EL2 stage.** The Xiaomi launcher (`a51-el2launch.efi`) runs `LoadImage`/`StartImage`
   on a PE image and switches to EL2 inside `ExitBootServices`. `malum_el2` is today a raw image loaded by
   U-Boot `booti`. Add a minimal PE/COFF EFI entry that collects the UEFI memory map and the GOP framebuffer,
   calls `ExitBootServices`, checks `CurrentEL == 2` and then enters the existing EL2 code.
2. **Launcher.** Path-patched copy of the working launcher (see "EL2 entry"). New GRUB entry only.
3. **Board description.** `malum-xlate/boards/mibooks.py`, `mibooks_cpu.h` (8 cores, AFF shift 8),
   `boards/mibooks.h` (EL2 stacks, kernel and boot_args placement inside a verified free RAM range).
   Generalise the 4-core assumptions in `malum_el2.S`/`.c` only where the board needs it.
4. **XNU device tree** via `appledt.py`: 8 CPUs, GICv3 addresses, timer, memory ranges with all firmware
   holes removed, boot framebuffer 1600 × 2560.

Acceptance: host tests for the new layout (no overlap with any `/reserved-memory` or `iomem` reserved range),
PE image validated with `objdump`/`llvm-readobj`.

### Phase 1 — First XNU output on the panel

- Stick entry boots `malum.efi`; the EL2 stage writes a coloured bar to the framebuffer (proof of EL2 + FB).
- XNU verbose boot text on the panel (`-v`, boot framebuffer console). Panics are then visible on screen,
  which replaces the RAM log for now.
- Decide the TLBI erratum handling (trap/repeat in EL2 or patch at the XNU TLBI sites) before enabling SMP;
  start with 1 CPU, then cpu0–3, then all 8.

Acceptance: photo of verbose boot reaching `IOFindBSDRoot` (or a readable panic).

### Phase 2 — Root on the USB stick

- Check whether the DWC3 controllers and PHYs survive `ExitBootServices` untouched; if not, port the minimum
  Qualcomm USB PHY/clock bring-up.
- Root APFS on a second stick or a partition behind the GooglebookOS ones (layout decided then).

Acceptance: launchd reaches "Early boot complete"; internal keyboard (`2717:5032`) works.

### Phase 3 — Network

- CDC ECM driver for the RTL8153 (USB configuration 2), behind a hub. Then SSH.

Acceptance: DHCP lease and key-only root SSH.

### Phase 4 — Display service and GUI

- IOMobileFramebuffer on the boot framebuffer (fixed mode, no DPU driver), with rotation to landscape.
- Metal with the CPU back end (mfcpu) first; login window.

Acceptance: login window on the panel, keyboard input.

### Later (not scheduled)

Adreno 680 (freedreno reference; needs zap shader / GMU firmware via PAS), battery and charging (ADSP,
pmic_glink), Wi-Fi (ath10k), audio, touch/trackpad, suspend.

## Open questions

- Does DRAM keep its content over a warm reset on this device (needed for a RAM log)?
- Does slbounce's EL2 state need anything from the Linux-specific DT (`sl_is_allowed_by_fdt`) that XNU's
  boot path does not provide?
