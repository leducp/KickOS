// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The DW_apb_ssi engine (system/driver/dw_ssi/spi_dw_ssi.cc) as the CV1800B seats it, with the Milk-V Duo's
// board rows, over a model of two of the blocks: the class contract every engine owes, then what is this
// controller's own. The model is of the CV1800B/CV1801B preliminary datasheet, 12.3.7, and where that is
// silent of the RP2040 datasheet, RP-008371-DS-1, 4.10 ("DW"). Offsets and bits are written out.
//
// The chip translates: no window is at its physical address.
//
// What this cannot witness: a real part's timing, and whether its clock is the one stated (ssiloop).

#include <spi_contract.h>

#include <board_devices.h>
#include <kickos/chip_limits.h>

namespace spi = kickos::test::spi;

namespace
{
    constexpr uint32_t CLOCK_HZ = 187500000u;
    constexpr uintptr_t SPI2_AT = 0x3000410000u;
    constexpr uintptr_t SPI0_AT = 0x3000430000u;
    constexpr uintptr_t PORT_AT = 0x3000450000u;
    constexpr uint32_t CS_BIT = 1u << 18; // PWR_GPIO[18]
    constexpr kos_pin_t CS_PIN = 4u * 32u + 18u;
    constexpr uint32_t SECOND_BIT = 1u << 19; // PWR_GPIO[19], which the board does not name
    constexpr kos_pin_t SECOND_PIN = CS_PIN + 1u;
    constexpr uint32_t LOOP = 1u << 11;

    struct DwSsi : spi::Part
    {
        bool in_reset = false;
        bool deaf = false; // the block answers, but takes no store
        uint32_t ctrlr0 = 0x7u;
        uint32_t ssienr = 0u;
        uint32_t ser = 0u;
        uint32_t baudr = 0u;
        uint32_t rxftlr = 0u;
        uint32_t imr = 0x3Fu;
        uint32_t resets = 0u;
        uint32_t accesses = 0u;

        bool enabled() const override { return (ssienr & 1u) != 0u; }
        bool interrupts() const override { return not in_reset and imr != 0u; }
        bool raises() const override { return not in_reset and (risr() & imr) != 0u; }
        bool cpol() const override { return (ctrlr0 & (1u << 7)) != 0u; }
        bool cpha() const override { return (ctrlr0 & (1u << 6)) != 0u; }
        uint32_t bits() const override { return (ctrlr0 & 0xFu) + 1u; }
        uint32_t divider() const override { return baudr; }
        bool selects() const override { return ser != 0u; }

        void power(bool on) override
        {
            if (on)
            {
                in_reset = false;
                return;
            }
            resets++;
            halt();
            in_reset = true;
            ctrlr0 = 0x7u;
            ssienr = 0u;
            ser = 0u;
            baudr = 0u;
            rxftlr = 0u;
            imr = 0x3Fu;
        }

        void halt()
        {
            tx.clear();
            rx.clear();
            shifting = false;
        }

        uint32_t risr() const
        {
            uint32_t bits = 0u;
            if (rx.size() >= rxftlr + 1u)
            {
                bits |= 1u << 4;
            }
            if (tx.empty()) // TXFTLR 0
            {
                bits |= 1u << 0;
            }
            return bits;
        }

        uint32_t read(uintptr_t offset) override
        {
            accesses++;
            misuses += in_reset;
            if (deaf)
            {
                return 0u;
            }
            switch (offset)
            {
                case 0x10u:
                {
                    return ser;
                }
                case 0x14u:
                {
                    return baudr;
                }
                case 0x24u:
                {
                    return static_cast<uint32_t>(rx.size());
                }
                case 0x28u:
                {
                    // Not at once for a frame that waits (DW 4.10.9.1.2).
                    return static_cast<uint32_t>(shifting);
                }
                case 0x2Cu:
                {
                    return imr;
                }
                case 0x60u:
                {
                    uint32_t const got = pop();
                    if ((ctrlr0 & LOOP) != 0u)
                    {
                        return ~got & frame_mask();
                    }
                    return got;
                }
                default:
                {
                    ADD_FAILURE() << "a read of register 0x" << std::hex << offset;
                    return 0u;
                }
            }
        }

        // A register the block takes a write of only while it is disabled.
        void configure(uint32_t& reg, uint32_t value)
        {
            if (enabled())
            {
                misuses++;
                return;
            }
            reg = value;
        }

        void write(uintptr_t offset, uint32_t value) override
        {
            accesses++;
            misuses += in_reset;
            if (deaf)
            {
                return;
            }
            switch (offset)
            {
                case 0x00u:
                {
                    // TMOD both ways and FRF Motorola; no frame under four bits.
                    misuses += (value & 0xFFFFF730u) != 0u or (value & 0xFu) < 3u;
                    configure(ctrlr0, value);
                    break;
                }
                case 0x08u:
                {
                    ssienr = value;
                    if (not enabled())
                    {
                        halt();
                    }
                    start();
                    break;
                }
                case 0x10u:
                {
                    ser = value & 1u;
                    start();
                    break;
                }
                case 0x14u:
                {
                    misuses += value > 0xFFFFu;
                    configure(baudr, value & 0xFFFEu);
                    break;
                }
                case 0x1Cu:
                {
                    misuses += value >= depth;
                    rxftlr = value; // enabled or not, as measured on the part
                    break;
                }
                case 0x2Cu:
                {
                    imr = value & 0x3Fu;
                    break;
                }
                case 0x60u:
                {
                    misuses += not enabled();
                    push(value);
                    break;
                }
                default:
                {
                    ADD_FAILURE() << "a write of register 0x" << std::hex << offset;
                    break;
                }
            }
        }
    };

    // PWR_GPIO, whose level and direction registers are the whole port's (12.5.5).
    struct Duo : spi::Board
    {
        uint32_t level = 0u;
        uint32_t direction = 0u;
        uint32_t function = 6u; // PWR_SPINOR1_CS_X at reset
        uint32_t accesses = 0u;
        uint32_t others = ~CS_BIT; // the pins no bus drives

        void settle()
        {
            spi::select(function == 3u and (direction & CS_BIT) != 0u and (level & CS_BIT) == 0u);
            spi::select(((others | level) & SECOND_BIT) == 0u, true);
        }

        uint32_t port_read(uintptr_t at) override
        {
            accesses++;
            if (at == PORT_AT)
            {
                return level;
            }
            EXPECT_EQ(at, PORT_AT + 4u);
            return direction;
        }

        void port_write(uintptr_t at, uint32_t value) override
        {
            accesses++;
            if (at == PORT_AT)
            {
                EXPECT_EQ(value & others, level & others) << "another pin of the port moved";
                level = value;
            }
            else
            {
                EXPECT_EQ(at, PORT_AT + 4u);
                EXPECT_EQ(value & ~CS_BIT, direction & ~CS_BIT) << "another pin of the port turned";
                direction = value;
            }
            settle();
        }

        void pad_write(kos_pin_t pin, uint32_t word) override
        {
            if (pin == CS_PIN)
            {
                function = word >> 12;
                settle();
                return;
            }
            EXPECT_EQ(word >> 12, 1u) << "SPI2 is function 1 of pin " << pin;
        }
    };

    struct DuoBench
    {
        static constexpr char RAW[] = "/raw/spi2";
        static constexpr char OTHER_RAW[] = "/raw/spi0";
        static constexpr uint32_t PLACE = 1u;
        static constexpr uint32_t OTHER_PLACE = 2u;
        static constexpr uint32_t PORT_PLACE = 3u;
        static constexpr uint32_t FAST_HZ = 46875000u;
        static constexpr uint32_t SLOW_HZ = 2861u;
        static constexpr int32_t MEGAHERTZ = 997340;
        static constexpr int64_t STOP_NS = 1000000;
        static constexpr uint8_t BITS_MIN = 4u;
        static constexpr bool LSB_FIRST = false;
        static constexpr kos_pin_t PINS[] = {CS_PIN, KICKOS_PIN_SD1_CLK, KICKOS_PIN_SD1_CMD, KICKOS_PIN_SD1_D0};
        static constexpr char SELECT[] = "SD1_D3";
        static constexpr uint32_t LEFTOVER_HZ = 1000000u;
        static constexpr bool CLOCK_IS_A_CALL = false;

        DwSsi part[2];
        Duo duo;

        void power_on()
        {
            uintptr_t const bases[] = {SPI2_AT, SPI0_AT};
            for (uint32_t i = 0u; i < 2u; i++)
            {
                part[i].base = bases[i];
                part[i].extent = 0x10000u;
                part[i].line_bit = 1u << i;
                part[i].clock_hz = CLOCK_HZ;
                part[i].depth = 8u;
                spi::g_parts.push_back(&part[i]);
            }
            duo.level = 0x10u;
            duo.direction = 0x30u;
            spi::g_board = &duo;
            spi::g_clock_hz = CLOCK_HZ;
            spi::g_places = {{PLACE, &part[0]}, {OTHER_PLACE, &part[1]}};
            kickos::test::g_window = {PLACE, SPI2_AT, 0x10000u, KOS_WINDOW_DEVICE, RAW};
            kickos::test::g_second = {OTHER_PLACE, SPI0_AT, 0x10000u, KOS_WINDOW_DEVICE, OTHER_RAW};
            // kos_window_get answers for the places from 0 on without a gap.
            kickos::test::g_added = {{0u, 0x3000400000u, 0x1000u, KOS_WINDOW_DEVICE, "/raw/gpio0"},
                                     {PORT_PLACE, PORT_AT, 0x1000u, KOS_WINDOW_DEVICE, "/raw/gpio4"}};
        }

        void drop_port() { kickos::test::g_added.pop_back(); }

        void wire_second(struct kos_spi_bus& bus)
        {
            duo.level |= SECOND_BIT;
            duo.direction |= SECOND_BIT;
            duo.others &= ~SECOND_BIT;
            spi::add_chip_select<kickos::cv1800b::board::device>(bus, SECOND_PIN);
        }
    };

    class SpiDwSsi : public spi::SpiContract<DuoBench>
    {
    protected:
        DwSsi& block()
        {
            return bench.part[0];
        }
    };
}

namespace kickos::test::spi
{
    INSTANTIATE_TYPED_TEST_SUITE_P(DwSsi, SpiContract, DuoBench);
    INSTANTIATE_TYPED_TEST_SUITE_P(DwSsi, SpiPaced, DuoBench);
    INSTANTIATE_TYPED_TEST_SUITE_P(DwSsi, SpiLeftover, DuoBench);
}

TEST_F(SpiDwSsi, the_rate_is_the_fastest_the_divider_reaches_at_or_under_the_request)
{
    static_assert(CS_PIN == KICKOS_PIN_SD1_D3);
    struct Case
    {
        uint32_t asked;
        int32_t rate;
    };
    // 46.875 MHz is the datasheet's ceiling, over a divider of 4: 2 would be twice it.
    Case const edges[] = {
        {UINT32_MAX, 46875000}, {46875001u, 46875000}, {46875000u, 46875000}, {46874999u, 31250000},
        {31250000u, 31250000},  {31249999u, 23437500}, {1000000u, 997340},    {997340u, 997340},
        {2862u, 2862},          {2861u, 2861},         {2860u, -KOS_ENOTSUP}, {1u, -KOS_ENOTSUP},
        {0u, -KOS_EINVAL},
    };
    for (Case const& c : edges)
    {
        EXPECT_EQ(device_rc(spi::config_of(c.asked)), c.rate) << c.asked;
    }
    for (uint64_t asked = 2700u; asked < 50000000u; asked += asked / 97u + 1u)
    {
        int32_t best = -KOS_ENOTSUP;
        for (uint32_t baudr = 4u; baudr <= 65534u; baudr += 2u)
        {
            if (CLOCK_HZ / baudr <= asked)
            {
                best = static_cast<int32_t>(CLOCK_HZ / baudr);
                break;
            }
        }
        ASSERT_EQ(device_rc(spi::config_of(static_cast<uint32_t>(asked))), best) << asked;
    }
}

TEST_F(SpiDwSsi, a_transfer_shorter_than_the_level_still_sleeps_on_the_line)
{
    for (size_t n = 1u; n <= 4u; n++)
    {
        uint32_t const before = spi::g_waits;
        exchange(n, 0x51u);
        EXPECT_EQ(spi::g_waits - before, 1u) << n;
    }
}

TEST_F(SpiDwSsi, the_open_goes_through_the_block_s_reset)
{
    block().ctrlr0 = 0x3C7u;
    block().imr = 0x3Fu;
    uint32_t const before = block().resets;
    ASSERT_EQ(open_bus(), 0);
    EXPECT_EQ(block().resets, before + 1u);
    EXPECT_FALSE(block().interrupts()) << "every source is unmasked by the reset";
    EXPECT_FALSE(block().enabled());
}

TEST_F(SpiDwSsi, a_block_that_takes_no_store_is_not_opened)
{
    block().deaf = true;
    spi::g_disabled.clear();
    EXPECT_EQ(open_bus(), -KOS_EIO);
    EXPECT_EQ(bus.regs, 0u);
    EXPECT_TRUE(block().in_reset);
}

TEST_F(SpiDwSsi, a_block_whose_clock_is_unknown_is_not_opened)
{
    spi::g_clock_hz = 0u;
    EXPECT_EQ(open_bus(), -KOS_ENOTSUP);
    EXPECT_EQ(bus.regs, 0u);
}

// What ssiloop rests on: the low half of a device's first private word is the CTRLR0 of its transfers.
TEST_F(SpiDwSsi, the_loop_bit_set_in_a_device_s_word_reaches_the_block)
{
    device.prog[0] |= LOOP;
    std::vector<uint8_t> buf = spi::pattern(30u, 0x77u);
    std::vector<uint8_t> const sent = buf;
    ASSERT_EQ(spi::send(&device, buf), 0);
    EXPECT_EQ(buf, sent);
}

// A disable drops what the block holds, so nothing of a stalled transfer delays the next one.
TEST_F(SpiDwSsi, a_begin_after_a_transfer_that_stalled_starts_at_once)
{
    ASSERT_GT(open_device(DuoBench::SLOW_HZ), 0);
    std::vector<uint8_t> buf = spi::pattern(60u, 0x80u);
    block().clock_dead = true;
    ASSERT_EQ(spi::send(&device, buf), -KOS_EIO);
    block().clock_dead = false;
    block().wire.clear();
    int64_t const cut = spi::g_now;
    ASSERT_EQ(kos_spi_begin(&device, spi::in_ms(1)), 0);
    EXPECT_EQ(spi::g_now, cut);
    EXPECT_TRUE(block().wire.empty());
    EXPECT_EQ(kos_spi_end(&device), 0);
}

TEST_F(SpiDwSsi, the_block_stays_enabled_between_two_transfers_of_a_transaction)
{
    ASSERT_EQ(kos_spi_begin(&device, spi::in_ms(500)), 0);
    for (size_t n : {2u, 30u})
    {
        exchange(n, 0x15u);
        EXPECT_TRUE(block().enabled()) << n;
        EXPECT_FALSE(block().interrupts()) << n;
        EXPECT_FALSE(block().busy()) << n;
    }
    EXPECT_EQ(kos_spi_end(&device), 0);
    EXPECT_FALSE(block().enabled());
}

// The grant of the port is asked for at the device open, and by a transfer that finds a chip select left asserted.
TEST_F(SpiDwSsi, a_transfer_on_a_bus_at_rest_asks_for_no_window)
{
    uint32_t asked = 0u;
    kickos::test::g_on_window_call = [&]() { asked++; };
    exchange(9u, 0x15u);
    exchange(9u, 0x25u);
    kickos::test::g_on_window_call = nullptr;
    EXPECT_EQ(asked, 0u);
}

TEST_F(SpiDwSsi, a_device_open_touches_no_register)
{
    uint32_t const before = block().accesses;
    size_t const muxed = spi::g_muxed.size();
    uint32_t const port = bench.duo.accesses;
    ASSERT_GT(open_device(2000000u, 3u), 0);
    EXPECT_EQ(block().accesses, before);
    EXPECT_EQ(spi::g_muxed.size(), muxed);
    EXPECT_EQ(bench.duo.accesses, port);
}
