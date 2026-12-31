// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// Sophgo CV1800B, on one of its two C906. "datasheet" below is the CV1800B/CV1801B preliminary
// datasheet, "C906" the XuanTie C906 user manual (openc906, 2024-06-27).
//
// THE MMIO ADDRESSES BELOW ARE VIRTUAL: KICKOS_RV64_VA_BASE plus the physical address, the same
// delta the kernel window uses (rv64_start.inc). Every leaf that names them is U-clear.

#include <kickos/arch/arch.h>
#include <arch_reboot_tail.h>
#include <kickos/diag.h>
#include <kickos/arch/console_poll.h>
#include "crt_tail.h"
#include "rv64_plic.h"
#include <kickos/console_tx.h>
#include <kickos/io/mmio.h>
#include <kickos/sys/abi.h>
#include <kickos/arch/amp_shared.h>
#include <kickos/arch/clk_q32.h> // KICKOS_NS_PER_SEC (canonical 1e9 ns/sec)
#include <kickos/arch/doorbell_protocol.h>
#include <kickos/chip_limits.h>
#include <kickos/chip_mmap.h>

#include <stdint.h>

#include "boot_layout.ld.h"
#include "eth_gate.h"
#include "i2c_gate.h"
#include "node_lock.h"
#include "pinmux.h"
#include "regs/ns16550.h"
#include "spi_gate.h"
#include "usb_gate.h"

#if KICKOS_NUM_CORES != 1
#error "the CV1800B's second C906 is no peer of the first: one core per kernel"
#endif

#if KICKOS_AMP_NODE
#include "irq.h"
#include "mailbox.h"
#endif

// An own-image node given no console touches no UART on any path.
#if KICKOS_AMP_OWN_IMAGE && !KICKOS_CONSOLE_CHIP
#define CV1800B_CONSOLE 0
#else
#define CV1800B_CONSOLE 1
#endif
#if defined(KICKOS_AMP_CONSOLE_UART) && KICKOS_AMP_CONSOLE_UART > 0
#error "KICKOS_AMP_CONSOLES names a UART this kernel drives no console on: it has /raw/uart0 alone"
#endif

// The node whose kernel drives the diagnostic LED, and which no composition closes to a device.
#if KICKOS_AMP_OWN_IMAGE && KICKOS_AMP_NODE_ID != 0
#define CV1800B_FIRST_NODE 0
#else
#define CV1800B_FIRST_NODE 1
#endif

extern "C"
{
    void kickos_rv64_init(void);

    extern uint64_t kickos_rv64_root[];

    void kickos_rv64_aspace_boot(uint64_t* boot_root, uintptr_t window_delta,
                                 arch_phys_addr_t pa_lo, arch_phys_addr_t pa_hi,
                                 unsigned phys_bits, uint64_t const* type_bits);

    extern uintptr_t _sidata, _sdata, _edata, _sbss, _ebss;

    // The app's zero range, in the app's own VIRTUAL addresses: no space maps that half yet, so
    // Reset_Handler reaches it through the kernel's alias of the same frames.
    extern uintptr_t __kickos_appbss_start[], __kickos_appbss_end[];
}

namespace
{
    // LINK-TIME WORDS, VOLATILE: kernel text must not materialise an app-half address, and a
    // missed one links silently (tests/static/check_riscv_kernel_apphalf.sh).
    uintptr_t* const volatile g_appbss_lo = __kickos_appbss_start;
    uintptr_t* const volatile g_appbss_hi = __kickos_appbss_end;

    constexpr uintptr_t DEV_VA = KICKOS_RV64_VA_BASE;

    // Indexed by arch_map_memtype.
    constexpr uint64_t LEAF_TYPE_BITS[] = {KICKOS_RV64_PTE_NORMAL, KICKOS_RV64_PTE_NOCACHE,
                                           KICKOS_RV64_PTE_DEVICE};

    namespace ns = kickos::ns16550;
    constexpr uintptr_t UART0_PA = KICKOS_RV64_UART0_PA;
    constexpr uintptr_t UART0_BASE = DEV_VA + UART0_PA;
    constexpr uintptr_t UART_LSR = UART0_BASE + ns::REG_LSR;
    constexpr uint32_t UART_POLL_BOUND = KICKOS_RV64_UART_POLL_BOUND;

#if CV1800B_CONSOLE
    int ns16550_tx_slot_free(void) { return (r32(UART0_BASE + ns::REG_USR) & ns::USR_TFNF) != 0; }
    void ns16550_tx_push(uint8_t b) { r32(UART0_BASE + ns::REG_THR) = b; }
    // Raised while the FIFO is empty.
    void ns16550_tx_irq_enable(void) { r32(UART0_BASE + ns::REG_IER) = ns::IER_ETBEI; }
    // IER does not gate the busy interrupt, which a task's LCR write raises on this line (regs/ns16550.h). The
    // drain ends here with the ring empty, so the read of USR that clears it is here too.
    void ns16550_tx_irq_disable(void)
    {
        r32(UART0_BASE + ns::REG_IER) = 0;
        uint32_t const seen = r32(UART0_BASE + ns::REG_USR);
        (void)seen;
    }

    constexpr uintptr_t CONSOLE_WIN_BASE = UART0_PA;
    constexpr size_t CONSOLE_WIN_SIZE = KICKOS_LAYOUT_UART0_SIZE;

    // The divisor the loader left, captured by Reset_Handler. Both zero = not captured.
    uint32_t g_console_dll = 0;
    uint32_t g_console_dlm = 0;

    // LCR drops a write while the part is busy (regs/ns16550.h), so each is read back, with the
    // receiver off its pin by the loopback and its FIFO reset. Caller has flushed.
    bool lcr_set(uint32_t value)
    {
        for (uint32_t spin = 0; spin < UART_POLL_BOUND; spin++)
        {
            r32(UART0_BASE + ns::REG_LCR) = value;
            if (r32(UART0_BASE + ns::REG_LCR) == value)
            {
                return true;
            }
            uint32_t const seen = r32(UART0_BASE + ns::REG_USR); // clears the dropped write's interrupt
            (void)seen;
            r32(UART0_BASE + ns::REG_FCR) = ns::FCR_ENABLE | ns::FCR_RX_RESET;
        }
        return false;
    }

    void capture_divisor(void)
    {
        uint32_t const mcr = r32(UART0_BASE + ns::REG_MCR);
        uint32_t const lcr = r32(UART0_BASE + ns::REG_LCR);
        r32(UART0_BASE + ns::REG_MCR) = mcr | ns::MCR_LOOP;
        if (lcr_set(lcr | ns::LCR_DLAB))
        {
            g_console_dll = r32(UART0_BASE + ns::REG_DLL);
            g_console_dlm = r32(UART0_BASE + ns::REG_DLM);
            (void)lcr_set(lcr);
        }
        r32(UART0_BASE + ns::REG_MCR) = mcr;
    }
#endif

    namespace eth_gate = kickos::cv1800b::eth_gate;
    namespace i2c_gate = kickos::cv1800b::i2c_gate;
    namespace pinmux = kickos::cv1800b::pinmux;
    namespace spi_gate = kickos::cv1800b::spi_gate;
    namespace usb_gate = kickos::cv1800b::usb_gate;
    using kickos::cv1800b::mmap::ETH0_BASE;
    using kickos::cv1800b::mmap::USB0_BASE;
#define KICKOS_CV1800B_PAD_LISTED(id) and pinmux::plan(id, pinmux::GPIO << pinmux::FUNCTION_SHIFT).rc == 0
    static_assert(true KICKOS_CHIP_PINS(KICKOS_CV1800B_PAD_LISTED), "a pin of the chip file has no row in PADS");
#undef KICKOS_CV1800B_PAD_LISTED

    // The pad first: a pin never carries its new function on its old pull and drive.
    void pad_write(pinmux::Plan const& p)
    {
        if (p.control != 0u)
        {
            r32(DEV_VA + p.control) = p.control_value;
        }
        r32(DEV_VA + p.function) = p.function_value;
    }

    // The console's pins, their pads at the reset value.
    constexpr pinmux::Plan CONSOLE_TX = pinmux::plan(
        KICKOS_BOARD_CONSOLE_TX_PORT * KICKOS_CHIP_PORT_PINS + KICKOS_BOARD_CONSOLE_TX_BIT,
        KICKOS_BOARD_CONSOLE_TX_SELECT << pinmux::FUNCTION_SHIFT);
    constexpr pinmux::Plan CONSOLE_RX = pinmux::plan(
        KICKOS_BOARD_CONSOLE_RX_PORT * KICKOS_CHIP_PORT_PINS + KICKOS_BOARD_CONSOLE_RX_BIT,
        KICKOS_BOARD_CONSOLE_RX_SELECT << pinmux::FUNCTION_SHIFT);
    static_assert(CONSOLE_TX.rc == 0 and CONSOLE_RX.rc == 0, "the console's pins are none of PADS");

#if defined(KICKOS_BOARD_LED_BIT) && CV1800B_FIRST_NODE
    constexpr uintptr_t LED_PORT = DEV_VA + KICKOS_BOARD_LED_PORT_BASE;
    constexpr uintptr_t LED_DR = LED_PORT + 0x00;  // GPIO_SWPORTA_DR (datasheet, 12.5.5)
    constexpr uintptr_t LED_DDR = LED_PORT + 0x04; // GPIO_SWPORTA_DDR, 1: an output
    constexpr uint32_t LED_BIT = 1u << KICKOS_BOARD_LED_BIT;
    constexpr pinmux::Plan LED = pinmux::plan(KICKOS_BOARD_LED_PORT * KICKOS_CHIP_PORT_PINS + KICKOS_BOARD_LED_BIT,
                                              pinmux::GPIO << pinmux::FUNCTION_SHIFT);
    static_assert(LED.rc == 0, "the diagnostic LED is none of PADS");
#endif

#if CV1800B_CONSOLE
    console_tx_backend const ns16550_console_backend = {
        ns16550_tx_slot_free, ns16550_tx_push, ns16550_tx_irq_enable, ns16550_tx_irq_disable,
        &kickos_console_tx_storage};
#endif

#if KICKOS_AMP_NODE
    using kickos::cv1800b::irq::MAILBOX_IRQ;
#endif

    constexpr uint32_t lesser(uint32_t a, uint32_t b)
    {
        if (a < b)
        {
            return a;
        }
        return b;
    }

    namespace plic = kickos::rv64::plic;
    constexpr uintptr_t PLIC_BASE = DEV_VA + KICKOS_LAYOUT_PLIC_BASE;
    // The controller of the second core ends at the mailbox's line, the last of C906L_intr_num in Sophgo's
    // CV180X-Interrupt-v1.xlsx: a load of the enable word past it faults (measured).
#if KICKOS_AMP_NODE && KICKOS_AMP_SELF_CORE != 0
    constexpr uint32_t PLIC_SOURCES = 61;
    static_assert(PLIC_SOURCES == MAILBOX_IRQ, "not the numbers of the second core");
#else
    constexpr uint32_t PLIC_SOURCES = 101; // datasheet, Table 3-5
#endif
    // The kernel's lines a source can raise. A mask of any other touches no register.
    constexpr uint32_t PLIC_LINES = lesser(KICKOS_IRQ_FREE_BASE, PLIC_SOURCES + 1u);
    constexpr uint32_t PLIC_CONTEXT = 1;   // hart 0's supervisor context (C906, 10.1), of each core's own PLIC

    constexpr uint64_t TIME_HZ = KICKOS_CHIP_TIMEBASE_HZ;
    constexpr uint64_t NS_PER_TICK = kickos::KICKOS_NS_PER_SEC / TIME_HZ;
    static_assert(kickos::KICKOS_NS_PER_SEC % TIME_HZ == 0,
                  "a timebase that does not divide a second exactly makes NS_PER_TICK lossy");

    // The supervisor comparator (C906, 9.1), two words: STIP is `time > STIMECMP`.
    constexpr uintptr_t STIMECMPL = DEV_VA + KICKOS_RV64_CLINT_PA + 0xD000;
    constexpr uintptr_t STIMECMPH = STIMECMPL + 4;
    constexpr uint32_t STIMECMP_NEVER = 0xFFFFFFFFu;

    // The device accesses so far are over.
    void device_settle(void)
    {
        __asm volatile("fence iorw, iorw" ::: "memory");
    }

    // Whether this kernel reaches the clocks, the resets and the pads. The composition of a node may close them
    // to it (`own_devices_only`), and a store there would then stop it.
    bool system_blocks_open(void)
    {
#if CV1800B_FIRST_NODE
        return true;
#else
        return arch_window_gate_open(kickos::cv1800b::mmap::CLKGEN_BASE, sizeof(uint32_t)) != 0;
#endif
    }

#if KICKOS_AMP_OWN_IMAGE
    KICKOS_AMP_SHARED("chip") constinit kickos::cv1800b::NodeLock g_switch_lock{};

    struct Pair
    {
        static void fence(void) { arch_ipi_fence(); }
        static bool peer_runs(void) { return kickos_amp_peer_runs() != 0; }
    };

    void switch_take(void) { g_switch_lock.take<Pair>(KICKOS_AMP_NODE_ID); }
    void switch_give(void) { g_switch_lock.give<Pair>(KICKOS_AMP_NODE_ID); }

    // Held over the accesses to CLKGEN and RSTGEN, whose words hold bits of the devices of both nodes.
    // always_inline: a constructor left out of line has no size in what trap_redzone reads.
    struct SwitchLock
    {
        [[gnu::always_inline]] SwitchLock() { switch_take(); }
        [[gnu::always_inline]] ~SwitchLock() { switch_give(); }
    };
#else
    struct SwitchLock
    {
        SwitchLock() {} // written out, or the compiler warns of each lock that nothing reads
    };
#endif

    // The devices of the chip file's `switched_by`.
    constexpr uintptr_t SWITCHED[] = {KICKOS_CHIP_SWITCHED_DEVICES};
    constexpr uint32_t SWITCHED_COUNT = sizeof(SWITCHED) / sizeof(SWITCHED[0]);

    constexpr bool switched(uintptr_t base)
    {
        for (uintptr_t const device : SWITCHED)
        {
            if (device == base)
            {
                return true;
            }
        }
        return false;
    }

    constexpr bool all_switched()
    {
        for (uintptr_t const base : i2c_gate::BASES)
        {
            if (not switched(base))
            {
                return false;
            }
        }
        for (uintptr_t const base : spi_gate::BASES)
        {
            if (not switched(base))
            {
                return false;
            }
        }
        return switched(USB0_BASE) and switched(ETH0_BASE);
    }
    static_assert(all_switched() and SWITCHED_COUNT == i2c_gate::COUNT + spi_gate::COUNT + 2u,
                  "the chip file's `switched_by` and what arch_periph_enable drives are not the same devices");

#if KICKOS_AMP_NODE
    namespace mailbox = kickos::cv1800b::mailbox;
    constexpr uintptr_t MAILBOX = DEV_VA + kickos::cv1800b::mmap::MAILBOX_BASE;

    // The ring goes, then the claim, then the window is read: a ring from here on interrupts again.
    void doorbell_service(void)
    {
        uint32_t const rung = mailbox::take(MAILBOX, KICKOS_AMP_SELF_CORE);
        plic::complete_enabled(PLIC_BASE, PLIC_CONTEXT, MAILBOX_IRQ);
        device_settle();
        if ((rung & mailbox::REFUSED) != 0u)
        {
            kickos_amp_node_stopped(1u);
        }
        kickos_doorbell_service();
    }
#endif

    // WDT0, whose timeout resets the system (datasheet, 3.8.6).
    constexpr uintptr_t WDT_CR = DEV_VA + KICKOS_LAYOUT_WDT0_BASE;
    constexpr uintptr_t WDT_TORR = WDT_CR + 0x04;
    constexpr uintptr_t WDT_CRR = WDT_CR + 0x0C;
    constexpr uint32_t WDT_CR_ENABLE = 1u << 0;
    constexpr uint32_t WDT_CR_PULSE_256 = 7u << 2;
    constexpr uint32_t WDT_TORR_SHORTEST = 0; // 2^16 cycles of the 25 MHz crystal, 2.6 ms
    constexpr uint32_t WDT_CRR_RESTART = 0x76;
}

extern "C"
{

bool arch_aspace_entry_memtype(void)
{
    return true; // rv64_chip_machine_init sets mxstatus.MAEE
}

void arch_init(void)
{
    // Ahead of kickos_rv64_init, which enables sie.STIE: a comparator the loader left in the past
    // would interrupt with no deadline set.
    arch_timer_disarm();

    kickos_rv64_init();

    kickos_rv64_aspace_boot(kickos_rv64_root, KICKOS_RV64_VA_BASE,
                            KICKOS_RV64_DRAM_BASE, KICKOS_RV64_KERNEL_RAM_END,
                            KICKOS_RV64_PHYS_ADDR_BITS, LEAF_TYPE_BITS);
}

[[gnu::hot]]
uint64_t arch_clock_now(void)
{
    uint64_t t = 0;
    __asm volatile("csrr %0, time" : "=r"(t));
    return t * NS_PER_TICK;
}

// Dividing rather than multiplying keeps a UINT64_MAX deadline from overflowing. The high word is
// parked first, so no pair of old and new halves is a deadline already past. Without the settle the
// core still sees the interrupt the stores have just withdrawn.
[[gnu::hot]]
void arch_timer_arm(uint64_t deadline_ns)
{
    uint64_t const ticks = deadline_ns / NS_PER_TICK;
    r32(STIMECMPH) = STIMECMP_NEVER;
    r32(STIMECMPL) = static_cast<uint32_t>(ticks);
    r32(STIMECMPH) = static_cast<uint32_t>(ticks >> 32);
    device_settle();
}

[[gnu::hot]]
void arch_timer_disarm(void)
{
    r32(STIMECMPH) = STIMECMP_NEVER;
    r32(STIMECMPL) = STIMECMP_NEVER;
    device_settle();
}

bool arch_console_write_sync(char const* buf, size_t n)
{
#if CV1800B_CONSOLE
    return kickos::console_poll::write<ns16550_tx_slot_free, ns16550_tx_push>(buf, n);
#else
    (void)buf;
    (void)n;
    return false;
#endif
}

console_tx_backend const* arch_console_tx_backend(int* irq_line)
{
#if CV1800B_CONSOLE
    *irq_line = KICKOS_BOARD_CONSOLE_LINE_IRQ;
    return &ns16550_console_backend;
#else
    *irq_line = -1;
    return nullptr;
#endif
}

// TEMT: the FIFO and the shift register are both idle.
void arch_console_flush_sync(void)
{
#if CV1800B_CONSOLE
    uint32_t spin = 0;
    while ((r32(UART_LSR) & ns::LSR_TEMT) == 0 and spin < UART_POLL_BOUND)
    {
        spin++;
    }
#endif
}

void arch_console_reclaim_window(uintptr_t* base, size_t* size)
{
#if CV1800B_CONSOLE
    *base = CONSOLE_WIN_BASE;
    *size = CONSOLE_WIN_SIZE;
#else
    *base = 0;
    *size = 0;
#endif
}

// Panic-path reclaim: absolute stores only, no read-modify-write, safe to repeat from a nested
// fault. The software reset comes first: LCR would drop its writes with one character unread, and
// the divisor would then go out as two characters. With no divisor captured the part is not reset.
void arch_console_reclaim(void)
{
#if CV1800B_CONSOLE
    if (g_console_dll != 0 or g_console_dlm != 0)
    {
        r32(UART0_BASE + ns::REG_SRR) = ns::SRR_ALL;
        r32(UART0_BASE + ns::REG_MCR) = ns::MCR_LOOP;
        r32(UART0_BASE + ns::REG_LCR) = ns::LCR_DLAB | ns::LCR_WLS_8;
        r32(UART0_BASE + ns::REG_DLL) = g_console_dll;
        r32(UART0_BASE + ns::REG_DLM) = g_console_dlm;
    }
    // Clears DLAB (THR reads as the divisor) and break (the pin held at space).
    r32(UART0_BASE + ns::REG_LCR) = ns::LCR_WLS_8;
    r32(UART0_BASE + ns::REG_IER) = 0;
    r32(UART0_BASE + ns::REG_FCR) = ns::FCR_ENABLE;
    r32(UART0_BASE + ns::REG_MCR) = ns::MCR_DTR | ns::MCR_RTS; // loopback holds the pin at mark
    // Last: a task may have given the pins another function.
    if (system_blocks_open())
    {
        pad_write(CONSOLE_TX);
        pad_write(CONSOLE_RX);
    }
#endif
}

// The I2C, SPI and Ethernet controllers alone: the other blocks run on what the loader left them.
uint32_t arch_periph_clock_hz(uintptr_t base)
{
    if (not system_blocks_open())
    {
        return 0;
    }
    if (i2c_gate::index_of(base) != i2c_gate::COUNT)
    {
        return i2c_gate::clock_hz(DEV_VA);
    }
    if (spi_gate::index_of(base) != spi_gate::COUNT)
    {
        return spi_gate::clock_hz(DEV_VA);
    }
    if (base == ETH0_BASE)
    {
        return eth_gate::CLOCK_HZ;
    }
    return 0;
}

int arch_periph_enable(uintptr_t base)
{
    if (CV1800B_CONSOLE and base == UART0_PA)
    {
        return -KOS_EBUSY;
    }
    if (not system_blocks_open() and switched(base))
    {
        return -KOS_EPERM;
    }
    uint32_t const i2c = i2c_gate::index_of(base);
    uint32_t const spi = spi_gate::index_of(base);
    bool running = false;
    if (i2c != i2c_gate::COUNT)
    {
        SwitchLock const lock;
        running = i2c_gate::enable(DEV_VA, i2c);
    }
    else if (spi != spi_gate::COUNT)
    {
        SwitchLock const lock;
        running = spi_gate::enable(DEV_VA, spi);
    }
    else if (base == USB0_BASE)
    {
        SwitchLock const lock;
        running = usb_gate::enable(DEV_VA);
    }
    else if (base == ETH0_BASE)
    {
        SwitchLock const lock;
        running = eth_gate::enable(DEV_VA);
    }
    else
    {
        return -KOS_ENOTSUP;
    }
    if (not running)
    {
        return -KOS_EIO;
    }
    return 0;
}

// The reset ends a transfer, a dead holder's included, lets go of an I2C bus and takes the USB device off
// its own. A reset with an access or a DMA of the block under way hangs the system (3.1.2.5), so ETH0 is
// left as it is: its DMA goes on when its driver dies.
int arch_periph_disable(uintptr_t base)
{
    if (not system_blocks_open() and switched(base))
    {
        return -KOS_EPERM;
    }
    uint32_t const i2c = i2c_gate::index_of(base);
    uint32_t const spi = spi_gate::index_of(base);
    if (i2c != i2c_gate::COUNT)
    {
        device_settle();
        SwitchLock const lock;
        i2c_gate::reset(DEV_VA, i2c);
    }
    else if (spi != spi_gate::COUNT)
    {
        device_settle();
        SwitchLock const lock;
        spi_gate::reset(DEV_VA, spi);
    }
    else if (base == USB0_BASE)
    {
        device_settle();
        SwitchLock const lock;
        usb_gate::reset(DEV_VA);
    }
    return 0;
}

// KOS_SYS_PINMUX_SET over the pads the chip file lists (pinmux.h holds the func encoding).
int arch_pinmux_set(uint32_t pin, uint32_t func)
{
    if (not system_blocks_open())
    {
        return -KOS_EPERM;
    }
    pinmux::Plan const p = pinmux::plan(pin, func);
    if (p.rc == 0)
    {
        pad_write(p);
    }
    return p.rc;
}

#if defined(KICKOS_BOARD_LED_BIT) && CV1800B_FIRST_NODE
// The port has no register for one pin: read-modify-writes, so a task of
// another node that writes the port at the same moment can lose its change.
void arch_diag_led_set(int on)
{
    uint32_t level = 0;
    if ((on != 0) == (KICKOS_BOARD_LED_ACTIVE_LOW == 0))
    {
        level = LED_BIT;
    }
    r32(LED_DR) = (r32(LED_DR) & ~LED_BIT) | level;
}

void arch_diag_led_init(void)
{
    arch_diag_led_set(0);
    r32(LED_DDR) = r32(LED_DDR) | LED_BIT;
    pad_write(LED);
}
#endif

int arch_rv_hw_init(void)
{
    plic::init(PLIC_BASE, PLIC_CONTEXT, PLIC_LINES, PLIC_SOURCES);
#if KICKOS_AMP_NODE
    mailbox::open(MAILBOX, KICKOS_AMP_SELF_CORE);
    // The controller may still hold a ring of before (measured), which would be claimed as one of now.
    plic::line_unmask(PLIC_BASE, PLIC_CONTEXT, PLIC_LINES, MAILBOX_IRQ);
    int const old = plic::line_take(PLIC_BASE, PLIC_CONTEXT);
    if (old == MAILBOX_IRQ)
    {
        plic::complete_enabled(PLIC_BASE, PLIC_CONTEXT, MAILBOX_IRQ);
    }
#endif
    return 1;
}

[[gnu::hot]]
void arch_rv_hw_mask(int line)
{
    plic::line_mask(PLIC_BASE, PLIC_CONTEXT, PLIC_LINES, line);
}

[[gnu::hot]]
void arch_rv_hw_unmask(int line)
{
    plic::line_unmask(PLIC_BASE, PLIC_CONTEXT, PLIC_LINES, line);
}

[[gnu::hot]]
int arch_rv_hw_take(void)
{
    int const line = plic::line_take(PLIC_BASE, PLIC_CONTEXT);
#if KICKOS_AMP_NODE
    if (line == MAILBOX_IRQ)
    {
        doorbell_service();
        return 0;
    }
#endif
    return line;
}

// Nothing on this board stops the machine, so it waits for a reset.
void arch_shutdown(int status)
{
    (void)status;
    __asm volatile("csrci sstatus, 0x2" ::: "memory");
    while (true)
    {
        __asm volatile("wfi");
    }
}

int arch_reboot(uint32_t outcome)
{
    if (outcome != KOS_SHUTDOWN_REBOOT)
    {
        return -KOS_ENOSYS;
    }
    __asm volatile("csrci sstatus, 0x2" ::: "memory");
    r32(WDT_TORR) = WDT_TORR_SHORTEST;
    r32(WDT_CR) = WDT_CR_PULSE_256 | WDT_CR_ENABLE;
    r32(WDT_CRR) = WDT_CRR_RESTART;
    kickos::arch::reset_settle();
    kickos::arch::reboot_failed(kickos::diag::kResetNotTaken);
}

void Reset_Handler(void)
{
    uintptr_t* src = &_sidata;
    uintptr_t* dst = &_sdata;
    while (dst < &_edata)
    {
        *dst++ = *src++;
    }
    for (uintptr_t* b = &_sbss; b < &_ebss; b++)
    {
        *b = 0;
    }
    // The app's .bss is NOLOAD and owes a zero, taken through the kernel window rather than at
    // the app virtual address, which no root maps yet.
    uintptr_t const app_alias = KICKOS_RV64_APP_LOAD_DELTA + KICKOS_RV64_VA_BASE;
    uintptr_t* const abss = reinterpret_cast<uintptr_t*>(
        reinterpret_cast<uintptr_t>(g_appbss_lo) + app_alias);
    uintptr_t* const abss_end = reinterpret_cast<uintptr_t*>(
        reinterpret_cast<uintptr_t>(g_appbss_hi) + app_alias);
    for (uintptr_t* b = abss; b < abss_end; b++)
    {
        *b = 0;
    }
#if CV1800B_CONSOLE
    arch_console_flush_sync();
    r32(UART0_BASE + ns::REG_IER) = 0;
    r32(UART0_BASE + ns::REG_FCR) = ns::FCR_ENABLE;
    capture_divisor();
#endif
    // Ahead of arch_init, for node 0 to clear before node 1 runs. Node 1's call is a no-op.
    arch_amp_shared_zero();
    kickos_crt_tail();
}

}
