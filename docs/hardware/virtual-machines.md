# Virtual machines

| Feature | Status |
|---|---|
| Apple's Hypervisor.framework, unchanged (`kern.hv_support=1`) | ✅ |
| Up to 4 machines with up to 16 CPUs each, 64 GiB of guest addresses | ✅ |
| Interrupt controller and timer of the framework (`hv_gic_create`) in hardware | ✅ |
| Guest memory on demand | ✅ |
| Programs see a Mac that is no virtual machine (`kern.hv_vmm_present=0`) | ✅ |
| FX Steam Launcher: SteamOS starts up to its session manager | 🚧 |
| FX Steam Launcher: a picture from SteamOS | ❌ |
| Machines inside a machine, SVE, the PMU and debug registers of a guest | ❌ |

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

## Measurements

| | |
|---|---|
| Out of the guest and back | 9 µs |
| Mapping 8 GiB | 0.2 ms, no memory wired |
| First touch of 1 GiB, one word per page | 0.84 s |
| Longest pause of macOS with 8 busy guest CPUs | 10 ms |
| Linux of the launcher, until its first program | 0.67 s |

## Good to know

- FX Steam Launcher needs more of Metal than the [GPU driver](gpu.md) has. Its driver KosmicKrisp wants Metal 4 and finds no GPU. With MoltenVK SteamOS
  finds the Adreno, but the launcher's copy offers empty descriptors, which SteamOS requires, only on GPUs of Apple's families.
- An Ethernet adapter, the desktop and sound go on while machines run.

Programs to check it on the device, each signed with `com.apple.security.hypervisor`, are in [scripts/hypervisor](../../scripts/hypervisor): `guest.c`
(registers, memory, timer, MMU, four CPUs), `interrupts.c` (timer, waiting, signals, more interrupts than list registers), `memory.c`
(`MAP_MIB TOUCH_MIB [hold]`), `load.c` (`CPUS SECONDS`) and `state-map.c` (where the shared page keeps each register).

Host tests: `tests/test_hypervisor.py`.
