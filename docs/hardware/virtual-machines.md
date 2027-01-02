# Virtual machines

| Feature | Status | Details |
|---|---|---|
| Apple's Hypervisor.framework, unchanged | ✅ | `kern.hv_support=1` |
| Create and destroy machines and CPUs | ✅ | Also cleaned up when the program ends or is killed |
| Map and unmap memory | ✅ | In multiples of 16 KiB |
| Change the rights of mapped memory (`hv_vm_protect`) | not tested | Implemented; only the bookkeeping has a host test |
| General, floating point and system registers | ✅ | |
| Exits to the program | ✅ | `HVC`, `WFI`, access to unmapped addresses, `hv_vcpus_exit` |
| Virtual timer | ✅ | As an exit, or as an interrupt of the framework's controller |
| Physical timer of a guest | 🚧 | The guest reads the counter; accesses to the timer go to the program |
| Interrupt controller (`hv_gic_create`) | ✅ | In hardware, with timer, signals between CPUs and shared interrupts |
| Several CPUs in a machine | ✅ | Up to 16; measured with 8 |
| Several machines at once | not tested | The code has room for 4 |
| Guest memory on demand | ✅ | Wired at the first touch, in pieces of up to 2 MiB |
| Guest addresses | ✅ | 36 bits, 64 GiB for each machine |
| Mapping in steps of 4 KiB, a second address space in a machine | ❌ | Refused with an error |
| Programs see a Mac that is no virtual machine | ✅ | `kern.hv_vmm_present=0`, except for Apple's own programs |
| Linux guests | ✅ | SteamOS in FX Steam Launcher; others are not tested |
| FX Steam Launcher 1.15.1 and 1.15.2 | 🚧 | With MoltenVK: picture from the GPU, sign-in. Some text in the first-run guide is missing, the Steam logo flickers at the start |
| FX Steam Launcher with KosmicKrisp, its default | ❌ | Finds no GPU |
| macOS guests | not tested | |
| Virtualization.framework, Rosetta in Linux guests | not tested | |
| Saving a machine and restoring it | not tested | |
| Machines inside a machine | ❌ | A guest has no EL2 |
| 32-bit code in a guest | ❌ | A guest runs AArch64 only |
| SVE and SME in a guest | ❌ | The guest's ID registers report neither |
| Performance counters and debug registers of a guest | ❌ | Counters read as zero; breakpoints and single steps have no effect |
| Machines while the tablet sleeps | ❌ | The tablet has no [sleep](battery.md) yet |

"Not tested" means that no check on the tablet is known, so it may or may not work.

## How it works

macOS runs on the kernel for virtual Macs, which has no hypervisor of its own. For the framework it passes the work to the level below with `HVC`
calls. Here that level is Malum's own code in EL2, which answers them ([hv.h](../../malum-xlate/hv.h)).

1. A program calls Hypervisor.framework. The kernel checks its right to do so (`com.apple.security.hypervisor`) and calls EL2.
2. EL2 keeps each machine's memory tables and, for a run, exchanges the registers of macOS for those of the guest
   ([hv_run.h](../../malum-xlate/hv_run.h)). Every interrupt ends the run at once and macOS takes it; its next timer is kept by EL2's own one.
3. What the guest may not do by itself goes back to the program through the page both share.

- **Interrupts:** the framework keeps the distributor and hands over what is due in eight list registers; the cores have four. EL2 loads the most urgent
  ones, keeps one for the guest's timer, and a maintenance interrupt asks for the rest ([hv_gic.h](../../malum-xlate/hv_gic.h)). The guest
  acknowledges and ends interrupts without leaving. The timer's interrupt is shared with macOS: while the guest has it, it is marked active, as in Linux.
- **Memory on demand:** the kernel's own code wires everything a program maps into its machine at once. SteamOS' window of 8 GiB for graphics took all
  free memory that way, and macOS stood still. [hv_memory.cpp](../../malum-kext/hv_memory.cpp) takes the place of these calls: mapping only notes the
  range, and pieces of up to 2 MiB are wired when the guest first touches them. They are given back when the program unmaps them or ends.
- **No virtual machine for programs:** programs that do not belong to macOS read `kern.hv_vmm_present` as 0, as the GPU and all devices are driven
  directly. Apple's own services still read 1, which they need on this kernel.
- **Speed in EL2:** the MMU is on only during a run. Past the caches one change of sides took 115 µs.

## Limits

| | |
|---|---|
| Machines at once | 4 |
| CPUs of a machine | 16 |
| Guest addresses of a machine | 64 GiB |
| Separate mappings of a machine | 8192 |
| Smallest mapping | 16 KiB; the guest's own pages may be smaller |
| Memory tables for all machines together | 640 of 16 KiB, one for each 32 MiB of guest addresses in use, a few for EL2 itself |
| Longest run before macOS gets the core back | 10 ms |

The numbers are constants in [hv.h](../../malum-xlate/hv.h), [hv_memory.cpp](../../malum-kext/hv_memory.cpp) and
[mibooks.h](../../malum-xlate/boards/mibooks.h). One machine, CPU, mapping or address too many is refused with an error. Without a free memory table the
guest's access goes to the program, as if nothing were mapped there.

## Measurements

| | |
|---|---|
| Out of the guest and back | 9 µs |
| Mapping 8 GiB | 0.2 ms, no memory wired |
| First touch of 1 GiB, one word per page | 0.84 s |
| Longest pause of macOS with 8 busy guest CPUs | 10 ms |
| Linux of the launcher, until its first program | 0.67 s |

## Good to know

- **FX Steam Launcher:** set Display and Graphics > Vulkan driver to MoltenVK. The default, KosmicKrisp, uses Metal 4's command queues, which the
  [GPU driver](gpu.md) does not have. The test ran with 6 CPUs and 3 GB of memory. SteamOS makes the GPU hang now and then; the driver restarts it and
  draws the pass again where it can.
- Memory a guest has touched stays wired until the program unmaps it or ends, so macOS cannot swap it out.
- An Ethernet adapter, the desktop and sound go on while machines run.

Programs to check it on the device, each signed with `com.apple.security.hypervisor`, are in [scripts/hypervisor](../../scripts/hypervisor): `guest.c`
(registers, memory, timer, MMU, four CPUs), `interrupts.c` (timer, waiting, signals, more interrupts than list registers), `memory.c`
(`MAP_MIB TOUCH_MIB [hold]`), `load.c` (`CPUS SECONDS`) and `state-map.c` (where the shared page keeps each register).

Host tests: `tests/test_hypervisor.py`.
