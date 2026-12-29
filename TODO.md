
<!-- SPDX-License-Identifier: CECILL-C -->
<!-- Copyright (c) 2026 Philippe Leduc -->
# KickOS TODO

Open work only: what is owed, where, and what triggers it. The milestone plan is `roadmap.md`, the
current state `STATE.md`, and what each board has shown `docs/reference/boards.md`. A closed entry
leaves this file at its milestone's merge and git keeps it:
`git log -p -S'<a phrase of the entry>' -- TODO.md` finds the commit that removed it.

## Questions for the maintainer

None open.

## Known limits

Accepted behaviours and gaps a guarantee in `docs/reference/invariants.md` does not cover, one
line each. Close one by fixing it or by moving it to the reference page that owns it.

- Image data on a region board: the code region every task reads holds every image's code, rodata and `.data` template, so any task can read any other task's initialised data as linked; keep secrets in memory filled at run time or in a kernel object (`task-data-starts-from-its-image`).
- armv6m: a fault inside HardFault locks the core up until reset, a hardware floor (`fault-frame-untrusted-until-proved`).
- A core with no hardware stack limit: code that runs a thread's stack below its lower bound between two syscalls or switches, or an interrupt frame stacked there on an M-profile core, overwrites that thread's own thread-local and C-library state unrefused; size each stack for its deepest path (`tls-carve-sits-below-stack-lo`).
- imx8mp EL3 entry: `SCR_EL3` is written for the A53, where the later trap controls (API, APK, ATA, FGTEn, HXEn, EnSCXT) are RES0. The first chip that enters at EL3 on a later core sets them from the ID fields.
- GICv3: a core with affinity 0 at or above 16 and `ICC_CTLR_EL1.RSS` clear is refused at bring-up (`arch/arm64/common/arch_arm64_gicv3.cc`). No model here produces the case, and the range selector itself has never been exercised.

## Cuts

Accepted removals. Each entry is one pull request. Before a cut lands, a planted bug must still turn
another test red, or the entry says what is lost.

- [ ] **Static checks.** What each one waits for:
      - `check_death_stack_seating.sh`: `slaypeer` run on rx72m.
      - `check_x86_64_entry_cld.sh`: an arm that sets the direction flag across a tick.
      - `check_amp_slot_snapshot.sh`: a type that makes a second read visible.
      - The lx6 dispatch serving the reschedule another core asked for (`arch/xtensa/lx6/arch_xtensa.cc`),
        which nothing checks: an arm of the two-core selftest that is red without that call.
      - The order of each fence and the store it follows, which the `barrier` image rule does not read: a host
        test with the fence as a seam, as `tests/unit/mapfence` does.
- [ ] **Unit tests and selftest.** Nothing is lost.
      - The selftest arm `mutex_chain_boost`: `MutexTimed` covers it, but Stop 12 of
        `docs/journey/04-mutex.md` and one of its exercises are a debugger session on it. It goes when
        they have another example.
- [ ] **System call layer.**
      - A mapping too long for one pass may fail halfway, and is undone; the page tables are no longer
        reserved first. A higher-priority creator that retries at once gets `-KOS_EAGAIN` until the slain
        thread has run its exit. **Waits for
        M11.9.2, whose design relies on that reserve and comes first.**

## Kernel

- [ ] **A lender that dies before the borrower has finished an uncached mapping of its memory.** The note that a
      cache sync is owed goes with the lender's record, and nobody has traced what the frame pool does with
      such frames: the next user might read stale data. A finished uncached mapping has the same question.
- [ ] **Per-space placement on the MMU boards (M13).** Today a user address is the physical address
      plus one constant, the same in every space. The kernel picks a free range in each space instead
      (`kos_ram_alloc`, stacks, self-grants), so a multi-page allocation needs no contiguous frames and
      randomisation becomes possible. A pointer into shared memory stays valid only in the process that
      made it, and any page that promises a shared run one address in every space changes with it.
      It closes a denial by construction: today a holder of a task's `CAP_ASPACE` can map a run at the
      identity address of free pool frames, and the kernel's placements there (`kos_ram_alloc`, spawn
      stacks) are refused until it unmaps.
- [ ] **`kos_thread_create` returns `-KOS_ENOMEM` for two different failures**: no free thread slot
      and no memory for the stack (`kernel/syscall/syscall_thread.cc`).
      A caller cannot tell a pool limit from a full arena. Give each its own code.
- [ ] **A misplaced mutex word works until its first contention.** A word the user compare-and-swap
      reaches but the kernel refuses (one in the AMP share) locks and unlocks alone, and answers
      `-KOS_EINVAL` only when a second thread waits.
- [ ] **A supervisor caller that traps with the interrupt mask raised is neither cleared nor refused**
      on the ARM and RX syscall slow paths; the ARM IPC fastpath refuses it. No such caller exists in
      the tree. Refuse it on the slow paths too.
- [ ] **A store into frames whose mapping their owner is changing may be lost**, one the kernel makes
      for an IPC sender included. The loss stays in the owner's view of its own frames. A task that
      writes, from another core, bytes that share a cache line with a kernel copy races that copy.
- [ ] **A console driver above a faulting thread runs before that thread's task is marked ended**, on the
      boards that switch at once (arm64, rv64, x86_64 and the sim): the record's hand-over wakes it. A
      sibling between the two in priority can run on meanwhile, and if it is the entry its exit status
      stands. Raising the wake after the end closes it.
- [ ] **Diagnostics are lost in five cases:** the first thread's PC in a double-fault race; a fault
      record when the held store is full, on a console with no ring, or before a reboot asked for while
      it is held; a console driver's own prints while its task owns the UART; an ordinary line the
      console ring cannot take; and a fault handler that reads the clock between the anchor stores of
      a retune reads a torn anchor.
- [ ] **The PMSAv7 record is per core but its slot base is not.** `mpu_held_invalidate` clears one
      core's record, while `g_fixed_count` and `g_pend_image` are one per chip
      (`arch/arm/common/arch_arm_mpu_pmsav7.cc`, `arch/common/arch_mpu_stash.cc`). Trigger: a multicore
      PMSAv7 chip with fixed regions. Make both per core, or refuse that build.
- [ ] **A clock retune is a one-core operation, and nothing refuses it above one core** (`cpu_clock_set`,
      `kernel/time/clock_select.cc`). Refuse the build of a chip that defines `arch_cpu_clock_set` under a
      kernel of several cores, until a barrier across cores and a timer re-arm on each exist.
- [ ] **rv32imac and rxv3 carry one `g_inject_line` for every software-raised line.** At most one
      line with a pending raise may be unmasked per lock section (`arch_irq_unmask` in `arch.h`).
      Trigger: a second kernel core on either, or code that re-arms several lines under one lock. It
      then needs the raised set lx6 and x86_64 have.
- [ ] **`kaccess_from_user`, `kaccess_to_user` and `ep_copy` are declared in `aspace.h` and defined in
      `kernel/syscall/syscall_mem.cc`.** Move them to `kernel/mem/aspace.cc`. Layering only.
- [ ] **Run the kernel under an MPU map of its own ("Option B").** Privileged code runs on each
      backend's open background, so a stray kernel pointer goes unseen instead of faulting. It hardens
      the kernel against its own bugs and is no security boundary. Done on the RT1062
      (`docs/reference/boards.md`, *what the M7 may speculate into*). Left, one backend at a time: the
      other PMSA parts (drop the background, add kernel regions; the M0+ has 8 descriptors), the K64F
      SYSMPU (narrow RGD0), the ESP32-C6 PMP (locked entries) and the RX-MPU. The ESP32 has no MPU.
- [ ] **The kernel in the ARMv8-M Secure state (TrustZone), apps in Non-secure.** Optional, per chip,
      once the kernel runs under an MPU map of its own, with the RP2350 as target. It does not replace
      the MPU, which still separates tasks. It needs the SAU partition, secure-gateway veneers, the
      interrupt targeting, a separate secure link, and the partition set up on each core.
- [ ] **Persistent storage and files.** The shape that fits: storage drivers and file systems are
      servers; each task's runtime keeps a descriptor table in user space, an entry being a capability
      on a server's endpoint plus the server's handle, under the libc lock; `open` goes to the file
      system by path, `read` and `write` are calls, a large transfer uses a shared grant, and
      descriptors 0 to 2 are console entries, 0 reading from it. The kernel question it raises is a
      capability handed to a client inside an IPC reply: its rights, its revocation, and what a task's
      death does to it. A flash write must also invalidate the chip's flash cache or prefetch buffer.
      No design may close this door.
- [ ] **Shared libraries on MMU boards, with dynamic loading.** Goes with loading programs from
      storage. A fixed-address runtime in the boot image would not survive it.

- [ ] **A device's DMA memory (`docs/reference/dma.md`) has run on QEMU and on the milkv-duo.** On the frdmk64f the
      ENET's driver crashes with frames under way over a real cable (`ethrestart`). Owed on silicon: the same in the
      uncached region of an MPU board, on the teensy41.

- [ ] **The Ethernet class (`docs/reference/ethernet.md`) runs on QEMU's i.MX 8M Plus, on the frdmk64f and on the
      xmc4800-relax, and looped back on the milkv-duo.** What follows it, in order:
  - the RT1062, with both coalescing limits measured, which no emulator models;
  - KickCAT's socket over the class;
  - the stamp each descriptor already carries, given to the caller;
  - a service that shares a port between programs by EtherType, and the connect that reaches it;
  - a bit raised at a change of the link, on a board that wires the PHY's interrupt pin to its chip. The frdmk64f takes it
    to J14, a header that is not fitted, and the xmc4800-relax to P1.3 through R401, a jumper that is open.
- [ ] **The ENET's errata are read for one mask of one chip**, the K64F's 1N83J (Rev. 1), which names none. Its other mask, the
      i.MX 8M Plus's and the RT1062's are owed. What matters most: whether a write of `TDAR` or `RDAR` can be lost against
      the controller clearing it, which would leave an armed frame unsent until the next one. NXP lists that for `TDAR` on
      other chips (e6358). On the frdmk64f `k64eth` puts 10000 of each across that moment and loses none.
- [ ] **Ethernet on the frdmk64f: what has not run.** 10 Mbit/s and half duplex, a change of the link's speed under traffic, a
      cable pulled, frames of 1515 to 1518 bytes over a cable (the PC sent 1514 at most; the PHY's loopback carries them),
      and the worst time from the interrupt to the thread beside other work. Measured at 120 MHz, on an idle system: a send
      or a receive that copies takes 6 us for 60 bytes and 28 us for 1518, or 81 us from a buffer off a word boundary; a
      lent frame takes 5 us each way at any length; from the interrupt to the thread, 22 us, 25 at worst; 60 bytes to a PC's
      program and back, 93 us at best.
- [ ] **Ethernet on the xmc4800-relax: what has not run.** A power on with the PHY still in its own reset (the board never lost
      its power on the bench; the wait for it is shown by the unit tests, and on the board by a PHY powered down), a cable
      pulled, frames of 1515 to 1518 bytes over a cable, and the worst time from the interrupt to the thread beside other
      work. The errata sheet of the XMC4700 and XMC4800 was not found. The XMC4500's (Rel. 1.6), whose MAC is of the same
      version, says a received frame may corrupt others where the FIFO gives it before it is whole (`ETH_CM.002`), and the
      engine never has it do so. In half duplex a frame that collides 16 times is lost and counted in `tx_errors`, 2 or 3 of
      4000 as `ethecho` overran it. Measured at 144 MHz, on an idle system: a send that copies takes 4 us for 60 bytes and
      24 us for 1518, a receive 5 and 23, and three times as long from a buffer off a word boundary; a lent frame takes 3 us
      to send and 4 to receive at any length; from the interrupt to the thread, 12 us, 14 at worst; 60 bytes to a PC's
      program and back, 80 us at best.
- [ ] **The Ethernet class gives no filter by group and no frame past 1518 bytes**, and both controllers have them. The ENET: 64
      hash bits (`GAUR`, `GALR`), and buffers up to 2032 bytes. The DesignWare MAC: 64 hash bits and three addresses more,
      and frames to 2000 bytes, or to 9018 over several buffers.

- [ ] **The sim sometimes stalls.** `sim_published_console` normally takes about one second. It passed its limit of 60 s in one CI
      run, and 7 of 48 runs started together were still going after 40 s. Each of them was in `mprotect`, at the
      entry of a system call, and none was asleep. The cause is not known. To do: catch one alive, and read its CPU time, its
      signals and its host calls.

### Creating a task

What the steps M11.8.6 to M11.9.3 of `roadmap.md` still have to settle.

- [ ] **M11.9.1:**
      - Only the thread that received a call may answer it. A reply by another thread of its task is this step's.
      - The death of one thread still answers its open call and leaves the endpoints it serves.
      - The invariants on device windows, on capabilities per thread and on the authority word change, with
        the pages that explain them.
      - A switch inside one task could load the stack region alone. It needs a change in each MPU backend.
      - Every thread of a task then reaches its device's DMA memory on an MPU board too (`docs/reference/dma.md`).
- [ ] **M11.9.2:**
      - Above one core `KOS_TASK_DEAD` waits until the task's last line has retired, and a create moves a line to
        the child instead of copying it.
      - The late report may run in the interrupt from another core, which must not free an address space.
- [ ] **M11.9.3:**
      - On a board with an MMU the compose tool sums pages and RAM bytes, which it does not today. On every
        board it adds a creator's children to its share.
      - A memory domain needs a budget, or counts with the task.
      - What a dead task leaves in use is charged to its creator; its death report says how much.

### Time spent with interrupts masked

- [ ] **A task's final teardown in bounded passes.** `arch_aspace_destroy`, called from `free_task`,
      frees the image's mapping, the stacks and the tables in one step with interrupts masked, and
      `aspace_image_seed` and `data_map` map a whole image in one step on every create. A task that
      faults and is restarted again and again charges both to every other task of its core. Use the
      32-page passes there too.
- [ ] **An exiting thread that holds an IRQ line scans its whole capability table under one lock**
      (`cap_teardown`, `kernel/syscall/cap.cc`), so the masked time grows with the table's width and
      not with what the thread holds. Every other pass is chunked. Both console reclaim paths rely
      on this pass being whole.
- [ ] **A spawn masks interrupts for its largest writes.** `spawn_masked` clears a recycled default
      stack (`KICKOS_USER_STACK_SIZE` bytes, or every frame of the run on a translating build) and
      copies the thread-local block under one lock. Measure the window on a board with a large
      `thread_local` template first. Splitting it needs a free path for a slot that is claimed and not
      yet published (`ThreadPool::release`), and a spawner slain half way must still give the child back.
- [ ] **Walks under the kernel lock bounded only by the thread slot count, with no measured time:**
      `task_cancel_group` (`kernel/thread/park.cc`), a partial `word_wake` and `record_find`
      (`kernel/sync/sync.cc`), `sleepq_insert` and `sleepq_remove` (`kernel/time/time.cc`), and the
      end-of-wait scan, which takes about S^2 steps for S slots. One figure each on the largest pool and
      the slowest board; change the code only if the figure says so.

### Measure first

- [ ] **The resume barrier has never been seen to spin.** `wq_confirm_resume` takes zero iterations on
      the sim and on QEMU armv7m, though it sits on every mutex and endpoint wake. Count its
      iterations on a Cortex-M board, then keep it with a witness or simplify it.
- [ ] **A thread that never uses the FPU saves no FPU state.** armv8a and x86_64 save the whole state
      at every switch. Candidate: a thread starts with the FPU off (`CPACR_EL1.FPEN`, `CR0.TS`), its
      first FPU instruction traps, and from then on its state is saved at every switch. Never lazy
      switching, which leaves another thread's registers live (CVE-2018-3665). Measure the cost of the
      save, and how many threads touch the FPU at all: the compiler may use it for plain copies.
      RISC-V can skip a clean state by `mstatus.FS` with no trap.
- [ ] **A yield with nobody to yield to takes no kernel lock.** Measure on `qemu-arm64-smp` how much a
      core that yields in a loop delays another core's syscall. If it shows, a lock-free check returns
      at once when no peer is ready, with a host case for a wake that races the check.
- [ ] **The contended semaphore is slower than the kernel semaphore was.** Accepted for now; anything
      that cuts the contended cost is welcome. The time goes into naming the word by its memory (a
      write check and a page walk), then finding, taking and freeing a wait record. Measure the bench's
      switch rate and `sem-handoff`, on QEMU and on silicon.
- [ ] **Swapping `Thread::privileged` and `Thread::dying`** puts `state` and `dying` side by side, so
      `resched_after_wake` could read both with one load. No size change.
- [ ] **The lx6 cooperative switch runs with interrupts masked** (`kickos_lx6_switch`), where the other
      MCU backends save and restore in an unmasked handler. High risk: it touches the register windows.
- [ ] **The arm64 exception frame is 800 bytes and a syscall moves about 1.6 KiB of it.** A smaller
      syscall frame is decided only on a round-trip figure from silicon.
- [ ] **The Thread-Metric suite.** Port it, then run KickOS and the other kernels on one board at one
      clock, with memory protection on every side that has it, before any comparison is published.

### Options, built when a system needs one

- [ ] **Sealing a capability, a create-suspended spawn, and an authority to place another task's thread,
      mint at run time or start a core.** Trigger: the first consumer, most likely a nested init. None is
      answered with "root", nor in a way that suits only the boot init.
- [ ] **More than 32 priority levels.** A two-level bitmap in `kernel/sched/policy_fifo_rr.cc`: a summary
      word over up to 32 words, two scans per pick. Off by default, since the pick about doubles on
      ARMv6-M and rv32imac. The range stays in `cmake/sched_geometry.cmake` and the manifest.
- [ ] **A fair-share band.** Trigger: the first general-purpose subsystem (a shell, a nested init).
      The lowest level, or the lowest word of the wider range, picks by least weighted runtime, with
      `nice` as the weight; every other level stays real-time above it. A boosted thread's account
      freezes until the boost ends, and a migrating or long-asleep thread takes its core's clock. No
      starvation guard, by ruling. Independent of the wider range, off by default.
- [ ] **A system's end action in the composition.** Halt, reboot or bootloader, through the existing
      `kos_shutdown` outcomes; halt stays the product default. This project's test compositions take
      bootloader on picopi, pizero2350 and teensy41, so an unattended bench pass gets the board back.
- [ ] **Kernel features the composition does not declare are not built.** A feature follows the
      authorities granted, plus a short declaration for those no authority names (watch, wall clock,
      IPC fast path). An image using an undeclared one is refused at build. Whole leaf features only,
      never a hook left in a shared path; task creation qualifies once the boot has a static path.
      Tests: `-KOS_ENOSYS` from the dispatch table, and one image on a cut-down kernel. After LTO and
      short diagnostics.
- [ ] **The XMC4800 kernel built with `-mslow-flash-data`.** Each IPC round trip is several percent shorter, for
      about 1.5 KB of flash.
- [ ] **A zero-copy slot pool between AMP nodes, for bulk data.** A user library, no kernel change.
      Trigger: a real bulk use across nodes, and a measurement on pizero2350-amp2 and
      esp32c6-wroom-amp2 (on a PC it wins at 4 KiB and loses below 256 B). It needs a generation per
      posting, a bounded drain, a lane reset and peer regions mapped read-only, and a reader copies
      what it checks before acting on it.

## Drivers and consoles

- [ ] **A task runs one UART driver inside itself at most, and none on a board with an MMU (M11.9)**
      (`supply.hosted-block`): a task must hold more than one ring block.
- [ ] **The class front serves one engine per image.** A chip with two I2C block types (RIIC
      and SCI simple-I2C, I2C0 and LP_I2C, I2C and FMPI2C) needs the class dispatcher. It comes with the
      second engine, in the RX72M's pull request.
- [ ] **The shared SPI bus on a board.** `spishare` runs the scenario on QEMU: a task on its own bus, and a
      served bus whose one flash four tasks read in transactions. QEMU wires no chip select, so a board owes:
      `spiloop` and `k64dspi` with their transaction of two transfers, `k64dspi_selects`, and a scope on a
      chip select held between two transfers. The XMC4800 runs its programs, but its loop-back is inside the
      chip and shows nothing of the line.
- [ ] **The other I2C engines** (K64, F411, ESP32, C6, RT1062 LPI2C, XMC USIC) move onto the class front at
      their chip PRs, and the RPs join `system/driver/dw_i2c`: a folder `system/driver/<chip>/i2c/`, a namespace per hardware
      block, `i2c_engine.h` naming it, and a composition for `i2cscan`. The XMC one also needs the
      chip's `pad` in `platform/xmc4800/chip.yaml` and an `i2c` class on its USIC.
- [ ] **No I2C proxy and no I2C bus service.**
- [ ] **A stuck I2C bus on a controller with no clock-pulse primitive**, the DW_apb_i2c's among them. One shared
      helper on the GPIO class bit-bangs the bus's two pins. Until then such an engine answers `-KOS_EBUSY` at
      open, or at the first transfer where it cannot read a line (`user/include/kickos/driver/i2c.h`).
- [ ] **What the clock tree (M12) takes over:**
      - **A clock retune is refused while a driver owns the console** (`cpu_clock_set` in
        `kernel/time/clock_select.cc`), because the kernel cannot recompute a driver's baud. Other
        drivers size their dividers from `kos_periph_clock_hz` too, and a chip whose peripherals have
        their own clock root has nothing to refuse. Ask the chip whether a peripheral follows the CPU
        clock, tell the drivers that do before and after the change, and bound each wait, so that one
        dead driver cannot block a retune.
      - The PL011 driver never gives its block's gate back, on a refused open or a close; a console's
        block must stay up for the kernel's reclaim.
      - The PL011 clock on qemu-arm64 and the 16550's on qemu-riscv64 are constants, no chip backend
        answering `kos_periph_clock_hz` there.
      - The ESP32-C6 UART's rates under its 12-bit divisor (9600 at 80 MHz) need PCR's own divider.
- [ ] **No class yet** for a USB host, a USB device beyond the CDC console, a timer, PWM and one-wire.
- [ ] **A panic never shows on a USB console.** The kernel has no USB writer, so the report goes to
      the pin UART alone, which most users of a USB console do not wire. A writer puts bytes in the
      bulk IN buffer and polls for the controller to take them, with a bound, since an unplugged
      host never does. It cannot help before the host has configured the device.
- [ ] **The USB CDC console's identity has no override.** `user/include/kickos/sys/usb_cdc.h` fixes
      VID:PID 1209:0001, a test pair. A product needs its own VID, PID and strings, by Kconfig or by
      the composition.
- [ ] **A USB console on node 1 of a partitioned RP2350 has no clock.** Node 0's boot alone starts the USB clocks, and only for a
      device of its own tasks, so `usbcon` faults on its first access. The composition tool should refuse it, or node 0 start them.
- [ ] **The app row a USB console opens the host's stream with names `usbcon`.** The program prints its own stamp and
      has no way to the app's, so the bench tells two images of one build apart by what the app prints alone.

## C library and C++ runtime

- [ ] **libgcc ignores a refused mutex lock.** Its unwinder keeps the list of exception frames under one in
      every family but 32-bit Arm. A thread slain inside a throw leaves that mutex dead, and each later throw
      then reads the list without it. libgcc's build of `gthr-kickos.h` needs a lock that ends the task
      there (`conan/toolchain/patches/kickos-gcc-threads.patch`), carried by a toolchain release.
- [ ] **The exception runtime reserves 17 KB of heap** (17,408 bytes on 32-bit Arm) at the start of every
      program that links it, for throws once the heap is full. libstdc++ takes a smaller reserve at
      configure time (`--with-libstdcxx-eh-pool-obj-count`), carried by a toolchain release.
- [ ] **Signal dispositions are per thread.** newlib keeps the signal table in each thread's
      `struct _reent`, so `signal()` sets the caller's alone, where POSIX makes it per process.
- [ ] **`getentropy` has no source on any board but x86_64**, so `arc4random` raises SIGKILL at its
      first draw. Chips with a true random generator: nRF51, RP2350, ESP32, ESP32-C6, K64F, RT1062.
      Never invent entropy.
- [ ] **The KickOS gthread once has no owner.** A runner killed inside `func` leaves the word RUNNING,
      and later callers wait forever; waiters lend it no priority either (`user/src/gthr_once.cc`). An
      owner does not fit the 32-bit `__gthread_once_t`: it needs a change of
      `kickos-gcc-threads.patch`, carried by a toolchain release.
- [ ] **`kos::thread::create` does not reach every field of `kos_thread_params`:** `flags` is out of reach, and
      `cap_width` too, which M11.9.1 removes. `create_caps` takes the same defaulted arguments in another
      order. One way to create replaces both (`user/include/kickos/kos.h`). Decide: the struct itself, or a
      builder.

## Composition

- [ ] **A task that hosts a driver keeps the driver's authority for life** (`hosted_authority` in
      `tools/compose/kickos_compose/emit.py`). Once its drivers are up, the task narrows its own
      authority word to what the composition declares for it (`kos_cap_narrow`), before its entry runs.
      Look again after M11.9.1: the init then gives the task its drivers' windows and lines, and the task
      needs no authority to start them.

## Boards

What each board still needs, code and runs on hardware. Each chip's M11 PR takes its own list. A run is
listed only for what no emulator and no host test shows.

### Several boards

- [ ] **Write KickOS to the storage of a board that boots through U-Boot**, SD card first. `tools/load.sh`
      starts an image from RAM only. U-Boot's `gzwrite` or `fatwrite` can write the card in place, and `ums`
      shows it to the host as a USB disk where the board has a USB device port.
- [ ] **A U-Boot recipe for the next boards that boot through one**, as `tools/uboot/milkv-duo/` is for the
      Duo: the version, a configuration, and never a vendor's file.
- [ ] **`tools/load.sh --tftp` on a real board**, and the serial path on an arm64 one, whose caches an emulator
      does not have.
- [ ] **A UART's own flow control.** A board row routes RTS and CTS, and no engine turns the controller's
      flow control on: `kos_uart_config` has no field for it.
- [ ] **`uartserve` and `uartserve_console` on esp32-wroom.** On esp32c6-wroom they have shown the set-up and the
      transmitter of a UART served beside the console. Its bytes, both ways, need a wire on either board.
- [ ] `kos_uart_open` by name takes its own board row where two share a UART. The I2C and SPI opens take the
      first row over the device, whichever name they were given.
- [ ] `rootauth` wherever a capture of it exists, and `selftest` on teensy41, picopi and pizero2350: their
      authority arms now claim an interrupt line where they muxed a pin (M11.8).
- [ ] **UART receive has run on frdmk64f, pizero2350, picopi, rx72m and milkv-duo alone**, since the bench tools
      send no byte. Give them a host sender, then:
      - run `uartirqwit` on every other board with a UART driver; the cable of f411disco carries no wire
        to the board's receive pin;
      - on every part, show a byte with a framing, parity or break error dropped and counted (rx72m has
        shown a break), and an overrun counted in `rx_dropped`; a noisy byte counted in `rx_noise` on f411disco, blackpill and
        frdmk64f needs a line that is noisy and still frames;
      - send a byte to the CDC console of pizero2350. teensy41 has taken a few, from a terminal's echo.
- [ ] **A boot and a `selftest` since the Arm boards share their reset code and vector tables:** f411disco,
      blackpill, frdmk64f, teensy41, picopi, pizero2350 and both its AMP nodes. The due too, whose memory
      set-up at reset also changed; its unit is faulty.
- [ ] **`gpioblink`** on f411disco, blackpill, frdmk64f, teensy41, picopi and pizero2350. With it `k64dspi` on frdmk64f, whose
      chip select is now a handle of the GPIO class. On picopi it is the first run of a window made of eighths of an
      MPU region, and on f411disco of the 256-byte bit-band window.
- [ ] **`selftest` and `userbench` with the interrupt lines that M11.8.3 leaves to an application:** f411disco, picopi and pizero2350.
- [ ] **`spiloop` and `spiloop_own`** on picopi and pizero2350, with MOSI wired to MISO: GP19 to GP16 on the
      Pico, GPIO11 to GPIO12, header pins 19 and 21, on the other. No board has run the PL022 SPI driver. A
      logic analyser then shows the chip select around a whole transfer and the clock in the four modes.
- [ ] **`reclaimwit_init`**, where the init itself faults: every board with memory protection but xmc4800-relax, rx72m and
      esp32c6-wroom.
- [ ] **The due** owes all of these as well. Its unit is faulty.
- [ ] **`gpiowatch`** on f411disco (PD13 and PD14), blackpill (PB12 and PB13), frdmk64f (PTC2 and PTC3, header pins D6 and D7),
      teensy41 (pins 11 and 12), picopi (GPIO14 and 15) and pizero2350 (GPIO17 and 27). Nothing may be on those pins meanwhile.
      - No wire is needed where an output hears itself, as the manuals say. If a board hears nothing, wire each of its two
        pins to a third and drive that one, and correct the column of `docs/reference/gpio.md`.
      - On frdmk64f it is the first run of a closed edge that raises a DMA request in place of its interrupt, and on
        f411disco and blackpill of one that interrupts once more: step 11, two rises before the ack.
- [ ] **A pin watched on esp32-wroom-smp by a task of each core**, and by one of the APP CPU alone, whose enables are others.
- [ ] **What the ESP32 does with a pin's edge while its `INT_ENA` is 0.** Its manual does not say (TRM v5.8, Register 6.16), so the
      kernel leaves the enable on and pays one more interrupt, and `gpiowatch` passes so. To know whether that interrupt is needed, on esp32-wroom (one core) with nothing on GPIO18, add this to `gpiowatch` right
      after its pins open: they are outputs at 0 there, their input buffer on, and the chip lets the task write these registers.
      1. Write 0x80 to `GPIO_PIN18_REG` (0x3FF440D0): `INT_TYPE` 1, a rise, and `INT_ENA` 0.
      2. Write 1 << 18 to `GPIO_STATUS_W1TC_REG` (0x3FF4404C), then read `GPIO_STATUS_REG` (0x3FF44044): bit 18 must be 0.
      3. `kos_gpio_set` the pin, and read `GPIO_IN_REG` (0x3FF4403C): bit 18 must be 1, or the input is off and the rest says nothing.
      4. Read `GPIO_STATUS_REG`. **First answer:** bit 18 is 1 if the edge latches with the enable off.
      5. `kos_gpio_clear` the pin and clear the status as in 2. Write 0x2080 to `GPIO_PIN18_REG`: the same, enabled for the APP CPU, which does not
         run here, so nobody takes the interrupt. `kos_gpio_set` the pin and read the status: bit 18 must be 1.
      6. Write 0x80 to `GPIO_PIN18_REG` and read the status again. **Second answer:** bit 18 is still 1 if a latched edge outlives its enable.
      7. Write 0 to `GPIO_PIN18_REG`, clear the status and the pin, and let the app go on.
      A pin from GPIO32 on has its bit, less 32, in `GPIO_STATUS1_REG` (0x3FF44050), `GPIO_STATUS1_W1TC_REG` (0x3FF44058) and `GPIO_IN1_REG` (0x3FF44040).
      First answer 1: `LATCHES_DISABLED` of the chip's `pin_irq.cc` is true, and the extra interrupt goes. First 0 and second 1: the code is
      right as it is. Both 0: a closed edge must be kept in RAM and replayed by `GPIO_STATUS_W1TS_REG`, as `stm32f411` does by `EXTI_SWIER`.
- [ ] **Pins that interrupt the LP CPU of the ESP32-C6.** It hears the LP IO MUX, GPIO0 to GPIO7 (TRM v1.2, 3.3.1), and the build
      refuses every pin's line there today.
- [ ] **A pin's line raised by software** (`kos_irq_raise`): the STM32F411 (`EXTI_SWIER`) and both RPs (`PROCn_INTF`) can, and answer
      `-KOS_ENOTSUP` as the others.
- [ ] **The glitch filter of a pin** on the parts that have one (K64F `PORTx_DFER`, SAM3X8E, RX72M `IRQFLTE`, ESP32-C6): a noisy line
      interrupts on each glitch today.
- [ ] **The GPIO class on the nRF51**, once its manual is among the documents this project reads from, and the
      section numbers of the PL061 manual in `docs/reference/gpio.md`, for the same reason. With them, the sentence that says its
      `GPIORIS` latches an edge that `GPIOIE` masks, which the emulator alone shows.
- [ ] **By eye, the terminal panic's LED blink:** teensy41, esp32-wroom, esp32c6-wroom, xmc4800-relax,
      f411disco, blackpill, and picopi on an official Pico (the bench's clone has no LED on GPIO25).
- [ ] **The `usbcon` program on picopi, pizero2350 and teensy41** (`usbcdcwit`, `wallclock_usb`, `selftest_usbcon`), and there
      killed with a `restart` while the host sends. Host tests alone have run its controllers' code.
- [ ] **A rate at each end of the divisor's range**, on every UART engine that programs one.
- [ ] **A capture crossing a 32-bit wrap of the clock** on f411disco, teensy41 and rx72m, whose wrap is
      now counted by the overflow interrupt; `sam3x8e` once a due works.
- [ ] `rebootdemo` with a plain reset on frdmk64f, xmc4800-relax, esp32-wroom, esp32c6-wroom and rx72m, unless a
      capture of it is on record.
- [ ] A selftest whose arm panics or faults handing the board back to its bootloader (picopi, pizero2350,
      teensy41), unless a capture of it is on record.
- [ ] **A plain reboot on teensy41 (AIRCR).**
      `rebootdemo` lands in the boot device there and never reaches it.
- [ ] **A failed USB bring-up ends the console, and the kernel says so on the pin UART** (`dma` left out of the
      composition): teensy41.
- [ ] **The USB console across an unplug, a replug and a host suspend** (picopi, pizero2350, teensy41).
      Waits for a bench that powers the board from another supply. After a replug the stream resumes
      with the identity rows and loses at most one packet, counted in `tx_dropped`; after a suspend it
      resumes with no identity rows and no gap; `irq_wakes` and `irq_spurious` stay flat while idle.
- [ ] **A contained fault under teardown pressure** (`contained-fault-keeps-the-console`): a second fault
      landing between a fault redirect and its stub. Needs an enforcing board.
- [ ] **A driver slain while its IRQ line is armed.** Host and sim tests hold it (`tests/unit/taskdeath`,
      `sim_driver_death`); on hardware the wake races the device.
- [ ] **Clock gate, then configure: a lost write.** On the K64F a register store just after its clock
      gate was dropped at `-Os`; a consumed read-back of the gate fixes it (a `(void)` cast reads
      nothing). A read-modify-write on a block just ungated is worse: a stale read is written back. Sites to audit: `ccu4_clock_init` (the gate, then
      `GIDLC`, written once) and `module_clock_enable` then the first `KSCFG` write (XMC4800);
      `gpt_clock_init` (RT1062); `tim2_clock_init`, and `console_usart_init` with its pin setup, a
      read-modify-write (STM32F411); `led_rmt::init`, one too (ESP32-C6).

### RP2040 (picopi)

- [ ] `uartirqwit` on picopi and pizero2350, whose UART engine shares its open checks with the others.
- [ ] On picopi and pizero2350, an entry without a chip reset, which finds the core on PLL_SYS: a throwaway
      image prints a line, then from a privileged thread puts the core back as a reset leaves it and jumps to
      vector 1: PRIMASK set, SysTick off, every NVIC line disabled and its pending bit cleared, MPU_CTRL 0, on
      the RP2350 MSPLIM and PSPLIM 0, MSP from vector 0, CONTROL 0 (SPSEL included), an ISB, then BASEPRI
      (RP2350) and PRIMASK 0. A second banner passes. A control image does the same after moving clk_sys to
      clk_ref by hand: silence counts against the PLL's reset only where the control prints its banner.
- [ ] **On the RP parts a crystal that never starts leaves the console garbled.** clk_peri then runs off
      the ring oscillator while `uart_frame_set` programs the crystal's divisors, and the UART engine
      refuses its open.
- [ ] A J-Link finds the debug port of a running KickOS and cannot power it up, so a reflash needs
      a power cycle into BOOTSEL. The cause is unknown; that both cores asleep gate the debug bus is a
      guess.
- [ ] On the PL011: the flush asleep on BUSY, and stick parity. QEMU's PL011 never sets BUSY.
- [ ] A driver granted UART1 echoing bytes through a loopback wire: its reset released by
      `kos_periph_enable`, its clock from `kos_periph_clock_hz`.

### RP2350 (pizero2350)

- [ ] pizero2350-amp2: node 1 faulting on the UART that ACCESSCTRL gives to node 0. No composition puts
      the `uart` program on a node of that partition yet.
- [ ] **One boot in several hundred ran 4 to 5 times slower**, its baud rate and sleeps right, and never
      again. The first suspect is the flash read mode the boot ROM settles on by trial: EBh, BBh, 0Bh
      and 03h at divisor 3, then at 6, 12 and 24 (datasheet 5.2.7, Table 452). A PLL_SYS that never locks
      leaves the core on the ring oscillator, 48 MHz nominal and 18.4 to 96 MHz (8.3.1), but SysTick is
      then programmed for 48 MHz and the sleeps would run long. From the kernel, once per boot over 2000
      reboots or more, print the time of a fixed loop and: CLK_SYS_CTRL (0x4001003c), whose AUXSRC (bits
      7:5) is 0 on the PLL and 2 on the ring oscillator; PLL_SYS CS (0x40050000), whose bit 31 is LOCK;
      QMI M0_TIMING (0x400d000c), M0_RFMT (0x400d0010) and M0_RCMD (0x400d0014), whose divisor, width or
      command a slow flash mode changes.
- [ ] Stick parity on the PL011.
- [ ] A pin of the upper bank (GPIO32 to 47) muxed on the board, whose SD card and HDMI sit there: none
      has been.
- [ ] A `KICKOS_SPLIM_PLANT` capture that goes red with the stack limits restored after SP.
- [ ] pizero2350-flat: the PMSAv8 regions rounded by the chip file's granule.
- [ ] **The watchdog stays closed to tasks until someone needs it** (`owner: kernel` in
      `platform/rp2350/chip.yaml`). Its ACCESSCTRL register resets to privileged access only. Granting it
      needs the boot to set that register's `SU` bit, `owner: kernel` dropped, and a run where a task that
      holds it reads one of its registers. The TRNG and SHA256 registers reset the same way and need the same before a chip file describes them.
- [ ] A task granted `/raw/dma` cannot use it: the block starts in reset, and `kos_periph_enable` releases the
      UARTs and the SPIs alone (`arch_periph_enable`, the RP2040's too). Release it there, then a run where the holder reads
      one of its registers.

### K64F (frdmk64f)

- [ ] `uartirqwit`, and `k64dspi`, `k64dspi_close` and `k64dspi_death`, on the board: the UART engine shares its
      open checks and its flush with the others, and the SPI engine muxes its pins at its open.
- [ ] DSPI1 and DSPI2 enter `platform/mk64f/chip.yaml` with their clock gates and bridge slots. The
      engine already drives whichever DSPI its window is.
- [ ] No board has run the SPI rates only the double baud rate bit reaches: a `K64DSPI_LOOPBACK` build of
      `k64dspi` whose client asks for 30, 20 and 12 MHz instead of 1, each opened at the rate asked and echoing
      every byte. A logic analyser on SCK then shows which half is short at 20 MHz in each of the four modes,
      which the reference manual leaves open.
- [ ] The K64 data sheet (K64P144M120SF5) gives the highest DSPI clock as a master and the input setup time.
      Read both against the 17 ns half of 30 and 20 MHz, and state them in
      `docs/reference/bus-service.md`.
- [ ] Its presets carry one console transport. `CONFIG_CONSOLE_BOTH`, as on `xmc4800-relax`, would keep
      RTT when a driver takes the UART.
- [ ] The UART overrun recovery (`C3.ORIE`, `system/driver/mk64f/uart_k64.cc`): after a host flood at 115200
      that raises `rx_dropped`, a known line received with nothing transmitted in between, and
      `irq_spurious` flat. Needs the host sender (*Several boards*) and a slow reader.
- [ ] An instruction fetch refused by the SYSMPU: a dump that names no chip address.
- [ ] `k64dspi`, built with `K64DSPI_LOOPBACK` and without: its loopback client is now the XMC4800's too.

### i.MX RT1062 (teensy41)

- [ ] The GPIO class drives GPIO1 to GPIO4. `IOMUXC_GPR_GPR26` to `29` hand each pad to GPIO6 to GPIO9 instead,
      which the core reaches faster and which would let two tasks split one pad bank; no word of
      `kos_pinmux_set` carries that choice. GPIO5 and its three pads are not in the chip file.
- [ ] Idle spins: `arch_idle_wait` is a `nop`, since WFI stops SysTick, the wake source. Move the next
      event to a GPT1 compare and restore WFI. Power only.
- [ ] Each task's code window is the whole 8 MiB of flash, kernel constants and boot header included.
- [ ] `usbcon` ending on USBSTS.SEI and coming back by its `restart`. Nothing here makes the
      controller's bus-master read fail.
- [ ] `usbcon` taking its DMA memory again after the controller's reset: an enumeration from power-on, then the
      program killed in a loop while the host sends.
- [ ] LPUART6's RX daisy routing its input to the console's RX pin. Needs a reader, so it goes with the
      LPUART engine.

### ESP32 (esp32-wroom, esp32-wroom-smp)

- [ ] **After a software reboot the ROM's boot log is garbled.** Over 986 reboots in one capture on
      esp32-wroom no `entry` line of the ROM was whole, and the kernel came up every time. `arch_reboot`
      resets the digital core alone, so the chip is probably still on the PLL when the ROM sets its
      UART. The kernel then also programs that PLL again with the core on it. Going back to the crystal
      before the reset is the fix to try.
- [ ] **Move `kickos_lx6_fault_report` onto the panic stack.** It runs on the stack that faulted, so it
      cannot report that thread's own overflow, and it holds the lx6 kernel-stack floor at 1088
      above one core instead of 1024. Owed with it: a planted thread-stack fault on esp32-wroom-smp.
- [ ] On a scope: an 8N2 frame (CONF0.STOP_BIT_NUM = 3), and the engine's top rate, the manual giving
      none.
- [ ] UART2 echoing through a loopback wire, at a rate and a frame it programs.
- [ ] A capture with telemetry on: none carries the trace timestamps, read from the TIMG0 counter.
- [ ] esp32-wroom-smp: `tests/integration/check_smp_doorbell.sh` from a `KICKOS_WITNESS_DOORBELL` tree, and
      by eye a panic with a task on the other core driving the LED pin.
- [ ] Red captures, each with its fix taken out of `arch/xtensa/chip/esp32/startup.S`: `fp_switch`
      without the `F_BR` save, and with its control arm planted for f0-f15; `alloca_after_block` without
      the `EXCCAUSE_ALLOCA` branch, on one core and on -smp; `user_cas_scompare1` without the
      `F_SCOMPARE1` save, on both. The green runs exist.

### ESP32-C6 (esp32c6-wroom)

- [ ] No DMA window is admitted. It needs APM rows for the bus masters in REE2 over the buffers a
      composition declares, and a way to stop a transfer the APM refuses.
- [ ] The amp2 LP node runs from HP SRAM, the LP CPU not reaching flash, and its build links every image
      the HP node's does. Building only the images it runs is the one way left to give it room.
- [ ] `uartecho` with GPIO18 wired to GPIO19: the line then comes back through the RXD pin of the row, whose
      routing no run shows without a wire. The arms that expect silence need the wire off.
- [ ] The APM backstop: an LP CPU record on a path other than HP_APM_M2 stopping node 1, a path turned
      off by a master that keeps re-latching doing the same, and the LP CPU's master ID on HP_APM_M0,
      LP_APM and LP_APM0 (witnessed on HP_APM_M2 and HP_APM_M3).
- [ ] An amp2 selftest with the LP arm of `.Ltrap_from_m_ctx` (`arch/riscv/rv32imac/switch.S`) removed:
      `amp_share_crossing` reads node 1's word as 0x53440001.
- [ ] The dummy `sc` at `.Lrestore` (same file). First record whether the core's `mret` keeps a
      reservation. If it does, write an arm where a thread cut between its `lr.w` and `sc.w` must see
      the `sc.w` fail, red with the dummy deleted. If not, it is owed to a core that does.
- [ ] By eye: a panic with the RMT granted to a task that left it transmitting, and a task enabling the
      RMT with `kos_periph_enable` and driving the WS2812 through it.

### XMC4800 (xmc4800-relax)

- [ ] The USIC UART engine programs a rate and a frame, and receives; today it runs the kernel's divisor
      at 8N1, transmit only, so it opens the console's channel and no other.
- [ ] A driver granted U1C0 setting its FDR, BRG and CCR through `kos_periph_reg_write` and echoing at
      its own baud through a loopback wire.
- [ ] **The trace timestamps may be constant.** `arch_trace_now` reads the DWT cycle counter there, and in a bench
      image that counter always read as its own control register. Not confirmed on a telemetry build. The kernel's
      clock already avoids the counter: use the same timer, and correct `telemetry.md`, which calls this
      board cycle-accurate.
- [ ] `conreclaim` in its present form, where a test driver holds the console when it dies.
- [ ] The result mask of the USIC baud divider (`FDR_RESULT_MASK`): a write of a configuration bit inside the masked
      span that must read as discarded.
- [ ] `xmcssc` at the slowest clock its bound admits: a word's receive time against `SLOW_WORD_US`.

### STM32F4 (f411disco, blackpill)

- [ ] `f411spi` with the fast pads its board file states, and its loopback, with PA7 wired to PA6: the board's
      cable is being repaired. The speed itself is not checked against the datasheet, which the documents
      folder lacks.
- [ ] USART1, USART6, and USART2's RTS and CTS have no pin in the chip file: their alternate functions are in
      the datasheet alone.
- [ ] *(small)* **Debug in sleep:** set `DBGMCU`'s `DBG_SLEEP` and `DBG_STOP` in a debug build, so a
      probe reaches an STM32 that idles in WFI.
- [ ] `uartirqwit` on f411disco, whose UART engine shares its open checks and its flush with the others.
- [ ] A start by `st-flash write` sometimes halts the chip, so the capture starts the image by a read under
      reset. 34 clean starts in a row are owed to show that it helps: 2 of 23 starts by `write` halted, so
      fewer could be luck.
- [ ] A rate above pclk/16 (OVER8), and a parity error the transmit path meets.
- [ ] blackpill, no capture since its probe failed: the clock bring-up reaching the PLL, a whole last
      line of a panic dump, `rebootdemo` through AIRCR, and the console handover with `selftest_uart`.

### RX72M (rx72m)

- [ ] Newlib's string instructions may read up to 3 bytes past a string. A selftest arm with a string
      ending on a granted window's last byte must show whether the MPU faults; if it does, build user
      code and newlib with `-mno-allow-string-insns`, whose multilib `kickos-rx-multilib.patch` removes.
- [ ] The UART engine's `write` (`system/driver/rx72m/uart_sci.cc`) reads `SSR` right after a `TDR` write, and RX
      I/O writes are posted. If the read can pass the write, a byte is overwritten. Unproven; a read-back
      of `TDR`'s block closes it.
- [ ] The SCI engine's modulated divisor (SEMR.BRME and MDDR), which its 16-byte window does not reach.
- [ ] A six-clock bit (ABCSE), and the kernel console on its HOCO fallback, which takes that bit too.
- [ ] `i2cscan` on RIIC1: an empty bus, then a device on CN1 pin 10 (SCL1) and CN4 pin 5 (SDA1). It
      needs pull-ups on P20 and P21, and answers `-KOS_EBUSY` at open without them. Something on the board
      holds P21 low against the chip's own pull-up, so `pull: up` on the row does not do.
- [ ] On a scope: an address NACK ending in a STOP, a device stretching past `until` and the STOP or
      reset after it, open's nine pulses, a read continued by a repeated START (`ICCR2.RS` written under
      the WAIT low-hold), and a deadline passing in the middle of a write.
- [ ] Open with SDA held low by a device; `kos_i2c_bus_close` putting the channel back in module stop,
      and the open after it.
- [ ] On a scope: RIIC1's edges with the high drive its row states. P20 and P21 have no lower one (UM Table
      22.2), so nothing is expected to move.
- [ ] The SCI pins whose table states CTS alone or RTS alone (P74, P75, P80, P83, PB4, PB5, PC4, PC5) are not in
      the chip file, which names a pin that takes either.
- [ ] P53 and P65 have no PmnPFS register, so the chip file does not name them and no task can hold
      them.
- [ ] `ucasrewind` from a `KICKOS_WITNESS_REWIND` build with the `mov.l r15, 8[r0]` write-back dropped,
      going red on the word (command in `docs/reference/bench.md`). The green run exists.
- [ ] The system's end masking interrupts (`mvtipl #15`, `arch/rx/chip/rx72m/chip_rx72m.cc`): no capture
      shows it, `sysdefault`'s stopping at main's line.

### x86_64 (qemu-x86_64)

- [ ] **What the port still owes:**
      - The arena is the largest single span of conventional memory (`pick_arena`,
        `arch/x86/x86_64/entry_x86_64.cc`), so with memory on both sides of 4 GiB the smaller side is
        lost. Several spans need work in `arch_ram_alloc` and the frame pool.
      - The boot stack (`g_boot_stack`, `landed_kernel_x86_64.cc`) has no guard below it. Its depth
        is bounded by the `trap_redzone` gate.
      - The adopted page-table root lies in memory UEFI lets the OS take back. Nothing asserts that the
        port never frees it.
      - The timer calibration takes the i8254 rate as a constant (`pit_hz`, `chip_q35.cc`) with no
        second source.
      - The xAPIC window is read without checking that the adopted map covers it
        (`apic_x86_64.cc`), and no run takes that path on a processor with x2APIC.
      - An NMI or a machine check inside either `swapgs` window of `trap_x86_64.S` runs on the user gs
        base, and its report is lost.
      - The TSC is assumed invariant; `CPUID.80000007H:EDX[8]` is never read.
      - An image 0 with no bss is refused by `pe_fragment` (`tools/image-link.py`) unless its data ends
        on a page. Theoretical: libc always brings a bss.
- [ ] **Q35 COM2 to COM4 interrupts through the I/O APIC.** The kernel drives none
      (`platform/q35/chip.yaml`), so a driver granted one of them polls it.

### rv64 (qemu-riscv64), or a 16550

- [ ] Telemetry cannot be enabled, `CHIP_VIRT_RV64` selecting no `HAS_TRACE_CLOCK` (`arch/Kconfig`).
- [ ] **The rv64 PLIC context is derived from the core index**, `2 x index + 1` in `plic_context`
      (`arch/riscv/chip/virt_rv64/chip_virt_rv64.cc`), true under `-bios none` on QEMU `virt` alone. The
      rv64 S-mode work moves it to a hart to context table in the chip file, with the source count.

Owed to a real part:

- [ ] A PLIC completion sent for a source its context has disabled is ignored, and one sent before the
      driver quieted a level source forwards it again, so the rearm sends it; `plic::init` completes a
      claim left open by whatever ran before. `tests/unit/rv64plic` holds both on a model.
- [ ] The barrier ahead of a line's enable: `fence o,o` (PLIC, ESP32-C6), `dsb` (GICv2, GICv3), `extw`
      (LX6). An emulator runs in program order, so no run on one goes red without it.
- [ ] The 16550's flush asleep on TEMT for a FIFO still shifting, a boot that programmed no divisor, and stick
      parity.

### Milk-V Duo (milkv-duo), CV1800B

- [ ] The devices past UART0, the GPIO ports, the I2C and SPI controllers, the USB core and the Ethernet MAC: each names its PLIC source in
      `platform/cv1800b/chip.yaml` (Table 3-5).
- [ ] **What answers at 0x57 on I2C0**, inside the chip: a read gives 32 bits of 0, then 1s, and it refuses
      a 4-byte address in both byte orders. If it is the debug port's way to the registers or the memory, `bus_master`
      stays on `i2c0` (`platform/cv1800b/chip.yaml`); if not, it goes. I2C3 and I2C4 are not scanned yet, for want of a
      second pair of wires.
- [ ] **The Ethernet PHY is started by the boot loader alone.** After a reset of the PHY its clock does not come back, and the
      MAC then never leaves its own reset. BMCR's reset, a negotiation and a loopback do not help (measured). What is missing is
      what to write to the PHY's own registers, which the datasheet does not list (5.2 has no register, and the memory map
      calls 0x03009000 reserved). Without it, no loader but one that starts the PHY gives this port.
- [ ] Ethernet over a cable, which takes a board that carries the PHY's pins to a connector: 10 Mbit/s, half duplex and a
      negotiation. Nor was its DMA aimed outside memory. Measured looped back at 100 Mbit/s, on an idle system: a send that copies
      takes 5 us for 60 bytes and 96 us for 1518, a receive 13 and 294; a lent frame takes 1.2 us to send and 1 to receive at
      any length; from the interrupt to the thread, 1.2 us, 1.6 at worst.
- [ ] **`memcpy` moves one byte at a time in a program on this board**: newlib is built for size there. By words of 8 bytes the
      same 1518 bytes out of uncached memory take 37 us in place of 294, and into it 7 in place of 96.
- [ ] I2C with a device that is not this chip's own, and with resistors on the bus.
- [ ] SPI with a real device, and at 46.875 MHz: the datasheet asks for 9.5 ns of input setup (Table 2-24), and a slow
      device needs `RX_SAMPLE_DLY`, which the class has no setting for.
- [ ] SPI1 on the camera connector's pads goes through a second selector, which `kos_pinmux_set` does not write.
- [ ] `spiloop` on the `spi` program, `spiloop_own` and `ssiloop`: the open arms the interrupt line of the block.
- [ ] **The USB console across an unplug and a replug, and a host suspend.** It reads no VBUS, so an unplug is a
      suspend to it. Nor has a run shown an endpoint stopped with a packet in it, but by a reset of the core.
- [ ] **The kernel resets the USB core as its driver dies, and a DMA of the core under way would then hang the system** (datasheet,
      3.1.2.5). `usbcon` never starts that DMA, but a program that holds `usb0` can.
- [ ] A host that sends faster than the app reads fills `usbcon`'s 4 KiB receive queue, and the newest bytes are dropped and
      counted, as on every USB console. The core can hold the host back instead: arm the bulk OUT endpoint only with room
      for a packet.
- [ ] `userbench` moves by about a quarter with where the image puts its code and data: 1.5 KiB more kernel data alone
      made a call between tasks 14 % slower, at equal instructions. Find what shares the cache's sets before reading
      a small difference on this board.
- [ ] The second C906, as an AMP node (`roadmap.md`).
- [ ] **A restart from the host.** The board's RUN pad stops the part, and a pulse did not start it again. Until
      then a run is bounded by a watchdog started from U-Boot (`tools/uboot-load.py --before`).

### AArch64: any real Cortex-A53, or a later core where named

- [ ] A table detach and a space destroy flush every core's TLB (`invalidate_all` in `aspace_armv8a.cc`).
      Use the by-ASID form once silicon can measure the gain. Timing only.
- [ ] The EL2 seat (`arch/arm64/common/el2.cc`), where QEMU resets the state already right or does not
      enforce it: MDCR_EL2, CNTHCTL_EL2 with E2H clear, ICC_SRE_EL2, HSTR_EL2, HACR_EL2, VTTBR_EL2,
      VPIDR_EL2, VMPIDR_EL2, SCTLR_EL1, and the imx8mp's SCR_EL3 write ahead of it.
- [ ] PMUSERENR_EL0 closed to EL0, a misaligned SP faulting at EL1 and EL0 (SCTLR_EL1.SA, SA0), and an
      image built without `-mstrict-align` on `el2.cc` failing.
- [ ] A trap the kernel itself takes to EL2, handed back as an undefined instruction. `el2_trap` drives
      the path from EL0 alone.
- [ ] A core whose HCR_EL2.E2H is RES1, one with the activity monitors (AMUSERENR_EL0), and a
      GICv2-driver kernel on a core that has the GIC system registers.
- [ ] The EL2 seat leaves `ZCR_EL2`, `SMCR_EL2`, `MPAM2_EL2` and `MPAMHCR_EL2` as reset. Write them when
      the kernel first enables SVE, SME or MPAM for a task.

### i.MX 8M Plus (imx8mp-evk), no board on the bench

- [ ] The boot, with the DRAM blocks derived from the layout; the walker giving back the tables an unmap
      empties; the selftest's granule seat; the GICv3 refusal through the console gate; the alias-sync
      data-integrity arm, also after an uncached frame map whose task ended halfway through it;
      `rebootdemo` through WDOG1.
- [ ] This chip's own entry at EL1 and at EL2, which QEMU takes only for a Linux Image the port does not
      build yet.
- [ ] Releasing the secondary cores is unwritten: no model can start one. The register sequence is in
      `docs/reference/boards.md`; write it when the board is on the bench.
- [ ] The system counter's own enable is never written. Out of reset a stopped counter reads a constant
      beside a plausible frequency, which hangs a bounded wait.
- [ ] A driver's 16-bit store into its ENET window raising an SError that ends its task alone, and the
      EL0 entry and return cost from `userbench`.
- [ ] The UART bring-up: clock root, baud and pads; the console handover with the pads from the board
      file; a console on a UART the loader did not bring up, the boot-span EL refusal printing on it;
      a driver granted UART2 muxing its pads and echoing; UART4's RX with input select 8.
- [ ] ENET1, of which nothing has run on silicon. Owed there: its pads and their mux, `ENET_REF_CLK_ROOT` and the
      direction of the transmit clock (`IOMUXC_GPR1`), the PHY's address, wiring and reset on the real EVK, and an address
      of its own from the fuses. To confirm: `ECR.DBSWP` set, which the manual both asks of a little-endian chip and
      forbids to change (IMX8MPRM Rev. 3, 11.6.4.1.6.3); which of the sources 118 and 119 is the first ring's;
      coalescing; the address filter; and a frame shorter than 60 bytes padded by the MAC.
- [ ] `platform/imx8mp/chip.yaml` names the UART pads alone. Name every pad: its GPIO is ALT0 on some and
      ALT5 on others, which one `gpio` list for the chip cannot say. Goes with this chip's driver work.
- [ ] The watchdogs: a boot with no firmware still up past 16 s; under the vendor firmware, what
      `kos_periph_enable` on a granted WDOG2 does. The store is the kernel's own
      (`arch/arm64/chip/imx8mp/chip_imx8mp.cc`), so a refusal more likely ends the system than the task.

### Arduino Due (sam3x8e), the unit is faulty

- [ ] `rebootdemo` through AIRCR, and by eye a panic with the LED pin left multi-driven by a task.

## Build, size and toolchain

- [ ] **Link-time optimisation of the kernel**, the first size option, for the MCU families that measure
      a gain (about 15 percent on microbit and f411disco). The default build stays without it. It does
      not link today: `Reset_Handler` is referenced only from the vector table. Before it is turned on:
      - `used` on every symbol only assembly, a linker script or a compiler libcall names (the fault
        reports, memcpy, memset, memmove, memcmp among them);
      - the stack-depth and trap red-zone gates reading the LTO build, inlining growing frames;
      - fat objects, since `tools/image-link.py` reads marks with nm, and gcc-ar and gcc-ranlib;
      - task images, whose partial link bypasses it and which `uatomic` fails on microbit;
      - why the app image loses libgcc's unwinder, and whether user C++ exceptions still work;
      - `userbench` on f411disco and picopi, and the longest masked section on qemu-arm64 icount: smaller
        must not be slower in the worst case.
- [ ] **Small size cuts that keep behaviour**, measured again after LTO. Flash: the chip's MPU rules as
      compile-time constants, shared list bodies, the console's fixed IRQ line. RAM: one region
      descriptor per domain, one head pointer per priority, 16-bit pool free lists, 32-bit wait-word
      keys on non-translating parts. Flash again: libgcc's 64-bit division (`__udivmoddi4`, 830 bytes on
      Cortex-M4) is linked into the kernel and into a task image; the kernel calls it from `arch_init`,
      `arch_timer_arm` and the formatter's `emit_uint`, and from `arch_cpu_clock_set` where a chip has one.
- [ ] **Short diagnostics as an integrator's option**, off by default: error codes by name, kernel
      diagnostics in a short column, an assertion as file and line. About 3 to 4 KiB on microbit. One
      unit test that every code carries both forms, one image test in short mode, and the option's help
      naming the lines that change.
- [ ] **Linking `kickos_core` alone gets usage requirements and no archives.** It is still exported. Say
      so in `cmake/KickOSConfig.cmake.in` or make it a configure error.
- [ ] **A build without optimisation fails three rules on arm64:** `CMAKE_BUILD_TYPE=Debug` boots, but
      `arm64_entry`, `no_alloc` and, on qemu-arm64, `kernel_got` go red. Not looked into.
- [ ] **A board's provisioning is repeated once per variant and nothing compares the copies**
      (`boards/*/configs/*/defconfig`). A gate would hold each variant to its board's `base` outside an
      allowlist, once something declares which symbols a variant owns. A variant as `base` plus a
      fragment is refused: it breaks the `savedefconfig` round trip.
- [ ] **Apply the "is this a knob?" rule once over every Kconfig symbol:** a hardware fact earns one only
      if another option's availability or default depends on it. Known open case: the console backend
      choice behind `KICKOS_CONSOLE`, a fact on a board with one transport.
- [ ] **A reproducible image is not proven.** The app stamp folds `__DATE__` and `__TIME__`
      (`user/include/kickos/app.h`) and the banner the build time (`cmake/build_stamp.cmake`), so two
      builds differ. GCC and CMake both read `SOURCE_DATE_EPOCH`, the common way to fix them. Compare two
      builds under it, fix what still differs, and document it.
- [ ] **The next toolchain release:**
      - rv32 and rv64 default to Zifencei in `--with-arch`;
      - an origin and licence header on the three `gnurx-*.patch` files and on `kickos-rx-multilib.patch`;
      - `package()` in `conan/toolchain/conanfile.py` ships the licence texts, which `README.md` already
        claims for `licenses/COPYING.NEWLIB`: COPYING3, COPYING.RUNTIME, COPYING3.LIB, binutils COPYING*,
        COPYING.NEWLIB, COPYING.LIBGLOSS; the `license` attribute names GPL-3.0-or-later for the
        executables;
      - newlib, libstdc++ and libgcc build with `-Os` on riscv and `-O2` elsewhere: measure an `-Os` nano
        build on microbit, then make the families agree or write the reason in
        `docs/reference/boards.md` (*The KickOS toolchain*);
      - seven files still point at the deleted toolchain design note, and CI keys the toolchain cache on
        them, so the pointers go only with a rebuild: `conandata.yml`, `conanfile.py` and the patches
        `kickos-rx-dfpu-compare`, `kickos-x86_64-binds-local` and `kickos-x86_64-pe-defweak-reloc` under
        `conan/toolchain/`, `tools/check-x86_64-no-got.sh` and `tools/check-x86_64-weak-undef.sh`.
- [ ] **A user should not need Conan to get a prebuilt toolchain.** Settle on a plain archive that
      `KICKOS_TOOLCHAIN` points at, Conan kept for building from source. Whatever form it takes, check the
      download against a per-host sha256 pinned in the tree: `tools/kickos-toolchain.sh` restores it
      unchecked.
- [ ] **A toolchain without the board's multilib passes the full newlib check.**
      `kickos_require_toolchain_newlib` (`cmake/cross_newlib.cmake`) looks for the full `libc.a` with
      `-print-file-name`, which falls back to the default multilib. Use `_kickos_multilib_file`, as the
      nano branch does.
- [ ] **The linker's `.gnu.warning` output is ignored.** One once announced a missing `__getreent`
      that crashed every Xtensa stdio call. `-Wl,--fatal-warnings`, or a check of the link's output.
- [ ] **KickOS's own code traps a divide by zero on RISC-V, AArch64 and RX**, whose divide never does:
      build the kernel and userspace with `-fsanitize=integer-divide-by-zero
      -fsanitize-trap=integer-divide-by-zero` (2 bytes of text in all on qemu-riscv). An app's choice stays
      its own. `faultsurvive_div0` and `faultsurvive_ldiv0` change
      (`tests/integration/gates/faultsurvive.cmake`).
- [ ] **The sim runs on the KickOS toolchain, not glibc.** The sim exists to run a user's payload as on a
      board. On glibc its pthread calls block the one host thread, its time calls miss a wall clock set
      through KickOS, and `abort` ends the host process. Move its user side to newlib and the KickOS
      threads model; the sim kernel still needs the host's `CLOCK_MONOTONIC`.
- [ ] **Out-of-tree boards are not supported.** `KICKOS_BOARDS_DIR` (`cmake/kickos.cmake`) is the
      repository's own `boards/`, with no override, so a user must edit KickOS to add a board. Make it
      a list a consumer extends.
- [ ] **Pin GitHub Actions to commit SHAs**, not moving tags.

## Tests and gates

- [ ] **A run bounded by `timeout` alone can leave its emulator behind** (`run_image` without
      `KOS_SILENCE_S`, `tests/lib/gate.sh`): one that ignores SIGTERM, or one that a wrapper runs as
      its child. The polled runs stop the whole process group; give this path the same stop.
- [ ] **No test drives a debugger or reads an emulator's log** (`docs/constitution.md`, article 9).
      Replace each with an image or a host test: `*_callrace` (`check_callrace.sh`), `*_codewindow_past_*` (`check_codewindow.sh`),
      `*_faultpendsvc` (`check_fault_pendsvc.sh`), `*_privwindow*` (`check_privwindow.sh`), and the
      `pspguard` arms that take a gdb (`tests/integration/gates/pspguard.cmake`). `*_gdb_space` and
      `*_gdb_main` (`check_gdb_space.sh`) test `tools/gdb/kickos.py` itself.
      The verdict of six more rests on QEMU's log: `check_smp_doorbell.sh`, `check_smp_threads.sh`,
      `check_arm64_el2.sh`, `check_trapnest.sh` (that a trap nested), `check_console_restart.sh` (that the
      kernel took the UART back) and `check_amp_partition.sh` on a machine entered at EL2.
- [ ] **Shorten the closing chain.** Run the selftests that never failed under repetition fewer times,
      and keep the full stress run for kernel changes. Parked until a more stable version: keeping an
      image test's verdict while its image and its judge are unchanged.
- [ ] **Give every image gate a time bound of its own, then delete the job-level `QEMU_TIMEOUT` pins
      in `ci.yml`.** More than half of `tests/integration/check_*.sh` set none and rest on the pin.
      Scripts are shared by several jobs, so each bound is measured and is the worst of its jobs.
- [ ] **Tests that rest on a fixed time.** Each must wait on its event; moving the margin is not a repair.
      - `reboot_reset`'s 12 s `QEMU_TIMEOUT` (`tests/integration/check_reboot.sh`) and the planted
        console of `capture_teardown`;
      - `restart_witness`: a 500 ms sleep in its sensor lets the watcher read the first death before the next start;
      - the SMP arms `threads_reach_every_core` and `slice_preempts_every_core`;
      - a loaded host breaks two more: the one-core `stress` gates keep the 20 s default
        (`tests/integration/gates/stress.cmake`), and `image_restart_churn`'s 1,000 cycles can push the
        whole selftest past ctest's limit.
- [ ] **Move `panicgate`'s text-format cases 2, 4 and 5 to unit tests**, if they check a computation alone.
- [ ] **Replace `tests/unit/initwalk`'s scripted fake kernel with the real kernel** through a bridge.
      `fake_rules.cc` tests the fake alone and goes with it, but for its one case on a console flush.
- [ ] **The GIC routing write and the rv64 PLIC context choice have no host test.** `arch_irq_route` and
      `arch_irq_unmask` (`arch/arm64/common/arch_arm64_gicv2.cc`, `arch_arm64_gicv3.cc`) need their
      register writes in a header over the MMIO seam, as `tests/unit/rv64plic` has; `plic_context` sits in
      a file no host build takes. Nothing goes red on a value that names another core.
- [ ] **No arm observes an interrupt group on arm64.** A backend that grouped the timer PPI and the
      doorbell SGI apart would hang with every gate green. With the GIC's security extensions the GICv2
      driver leaves the doorbell in the group reset gives it, and no run starts QEMU with `secure=on`,
      whose EL3 entry the `virt` port refuses. Decide whether a group becomes readable.
- [ ] **No emulated run drains a buffered console at a panic.** The sim's ring is always empty by then;
      only a host case (`tests/unit/consoleown/panic_race.cc`) holds it. The headers of
      `tests/integration/check_fault_dump.sh` and `user/apps/common/fault/main.cc` claim that the sim
      shows it, and must not.
- [ ] **`appdata_no_kernel` cannot compare high-half addresses.** Its awk carries them as doubles
      (`h2n`), which lose the low bits, so the MMU images have no window check for their kernel-placed
      section.
- [ ] **Most refusals of the kernel test fixture have no death case.** `KICKOS_EXPECT_FIXTURE_REFUSAL`
      covers the no-waker and leaked-lock ones; the others in `tests/unit/kfixture` and `reset()`'s
      sweep refusal are untested.
- [ ] **Rules that only a comment and a silicon run hold:** the clear-then-unmask order of
      `rearm_locked` (`kernel/irq/irq.cc`), a wait's result read only after the lock is released and
      `wq_confirm_resume` returns, a stack reused only once its thread is off its core, the first byte
      the RX72M console must write itself, no read-back wait on the RX CMTW start bit, the MPU before
      the cache on the RT1062, the TOR entry in place of an all-ones NAPOT on the ESP32-C6, and the
      GPIO-matrix half of that chip's pin mux refusals. Each wants a test where a host can hold it.
- [ ] **On the sim a raw mutex call on an unmapped word kills the host process** (`word_on_host` in
      `kernel/syscall/word.cc`). Every other pointer syscall there refuses host memory.
- [ ] **On the multi-instance sim a static mutex word contended across instances** resolves another
      kernel's thread id. Low.
- [ ] **`sem_units_across_cores` can time nothing:** its clock starts after the workers exist, so the
      printed figure may be 0 ms. The counts it checks hold.
- [ ] **`confused_deputy`'s partial says the arena is too small** for the grandchild's stack where the
      refusal is a thread slot.

### Properties no run shows

- armv8a: that the reserved ASID keeps a stale user entry from hitting; QEMU's TLB has no ASID. The
  same holds for a missing remote TLB invalidate on rv64.
- x86_64: a real NMI or machine check at ring 3.
- Cache maintenance: no emulator models a data cache, so `uncached_alias_sync` can fail only on a real
  one: `milkv-duo` is the one board with page tables that has it, the Teensy 4.1 the one region board.
- The descriptor-budget refusal of the three region backends: no part is near either limit.
- The sim's `grant_reserved` 4 KiB case: encodability refuses it first.
- A mutex word whose dead holder's id matches a live thread after 2^24 to 2^29 reuses of one slot
  (`docs/reference/architecture.md`, "What the mutex word reports, and to whom").
- A space's data copied while a sibling updates the heap: no arm can time it.
- Code under `KICKOS_TELEMETRY` that is not record emission: no gate compares the two builds.
- `cancel_target`'s refusal of idle: no handle names idle.
- A cooperative cancel (`KOS_CANCEL_KILL`) of a sleeping thread: the on-target arms slay a sleeping task and
  kill only threads parked on something else.
- A slain thread's death writes nothing on its user stack: the stub checks that it runs on its kernel block, and
  no arm poisons the user stack to show it.
- A task kill interrupting another core: it is owed only while that core is still on the dying space, which
  scheduling decides, so no arm may require it.

## Docs

- [ ] **Move `docs/design-m10-composition.md` to `docs/reference/`.** It describes the chip, board and
      composition files as they are, so it is a reference page under the wrong name. Move it once no open
      branch edits it, and drop "M10.1 adds" from its list of authorities. *The Kconfig split* shrinks to its
      one rule: Kconfig configures the kernel, the composition the user side.
- [ ] **The journey's PL022 capstone.** Chapter 18 walks the `spi` program on the K64F. The PL022 engine, a
      client and an emulator gate now run on `qemu` (`spiflash`). What is left is the chapter that
      walks them.
- [ ] **At the ABI freeze, one full doc and comment pass.** `tests/static/check_doc_names.sh` proves a
      name exists, never that the sentence around it is true.

## Refused or parked ideas

- **Three cuts that look right and are not:** the arm64 EL2 feature table (without it a selftest arm goes red on
  a Cortex-A710 entered at EL2), the arm64 ticket lock's draw in C (GCC calls a helper that lives in the
  application's text), and the shared RP2040/RP2350 UART helpers in one file (the second image of the RP2350
  has no console, and does not link).
- **More MHz on the STM32F411:** it runs at 84 MHz by choice; 96 or 100 only if someone needs it.
- **The per-source interrupt mask of the ESP32** (an internal interrupt number in the map register):
  slower than `INTENABLE`, and a write on the bus inside an ISR. It becomes the answer if two
  peripherals must share one CPU interrupt.
- **A lint for GNU-only operands in shell tools** (`dd`, `sed`, `find`): nothing sees one today. The
  maintainer's call, and it must accept a script that states its needs, as `tools/esp-x86_64.sh` does.
- **Zeroing the teardown depth in `cap_slab_init`** so the test fixture can abandon a sweep: refused,
  shipped code does not grow for a fixture.
- **Keeping `endpoint_call` within four arguments** to save the stacked word: tried, nothing measured.
