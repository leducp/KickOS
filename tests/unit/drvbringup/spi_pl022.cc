// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The PL022 engine (system/driver/pl022spi/spi_pl022.cc) with the RP2040's Pico board rows, over a
// model of two of the parts (RP2040 datasheet RP-008371-DS-1, 4.4): the class contract every engine owes,
// then what is this controller's own.
//
// What this cannot witness: a real part's timing (picopi and pizero2350).

#include <spi_contract.h>

#include <board_devices.h>
#include <kickos/chip_mmap.h>

#include "pl022_regs.h"

#include <memory>

namespace pl022 = kickos::pl022;
namespace mmap = kickos::rp2040::mmap;
namespace spi = kickos::test::spi;

namespace
{
    constexpr uint32_t CLOCK_HZ = 125000000u;
    constexpr kos_pin_t CS_PIN = 17u;
    constexpr uint32_t CS_BIT = 1u << CS_PIN;
    constexpr kos_pin_t SECOND_PIN = 20u; // the board names none
    constexpr uint32_t SECOND_BIT = 1u << SECOND_PIN;
    constexpr uint32_t WORD_HIGH = 0x80000u; // platform/rp2040/chip.yaml, `gpio` output
    constexpr uintptr_t SIO_SET = mmap::SIO_BASE + 0x14u;
    constexpr uintptr_t SIO_CLEAR = mmap::SIO_BASE + 0x18u;

    struct Pl022 : spi::Part
    {
        uint32_t cr0 = 0u;
        uint32_t cr1 = 0u;
        uint32_t cpsr = 0u;
        uint32_t imsc = 0u;
        uint32_t dmacr = 0u;

        // Table 497, the bits written out.
        bool enabled() const override { return (cr1 & 2u) != 0u; }
        bool interrupts() const override { return imsc != 0u; }
        bool raises() const override { return (ris() & imsc) != 0u; }
        bool cpol() const override { return (cr0 & (1u << 6)) != 0u; }
        bool cpha() const override { return (cr0 & (1u << 7)) != 0u; }
        uint32_t bits() const override { return (cr0 & 0xFu) + 1u; }
        uint32_t divider() const override { return cpsr * (1u + ((cr0 >> 8) & 0xFFu)); }
        void power(bool) override {}

        uint32_t ris() const
        {
            if (rx.size() >= pl022::RX_LEVEL)
            {
                return pl022::INT_RX;
            }
            return 0u;
        }

        uint32_t read(uintptr_t offset) override
        {
            switch (offset)
            {
                case pl022::CR0:
                {
                    return cr0;
                }
                case pl022::CR1:
                {
                    return cr1;
                }
                case pl022::CPSR:
                {
                    return cpsr;
                }
                case pl022::RIS:
                {
                    return ris();
                }
                case pl022::SR:
                {
                    uint32_t flags = 0u;
                    if (busy())
                    {
                        flags |= pl022::SR_BSY;
                    }
                    if (not rx.empty())
                    {
                        flags |= pl022::SR_RNE;
                    }
                    return flags;
                }
                case pl022::DR:
                {
                    return pop();
                }
                default:
                {
                    ADD_FAILURE() << "a read of register 0x" << std::hex << offset;
                    return 0u;
                }
            }
        }

        void write(uintptr_t offset, uint32_t value) override
        {
            switch (offset)
            {
                case pl022::CR0:
                {
                    misuses += enabled(); // 4.4.3.2
                    misuses += (value & 0x30u) != 0u; // FRF, another format than Motorola's
                    cr0 = value;
                    break;
                }
                case pl022::CPSR:
                {
                    misuses += enabled() or (value & 1u) != 0u or value < 2u or value > 254u;
                    cpsr = value;
                    break;
                }
                case pl022::CR1:
                {
                    misuses += (value & ~2u) != 0u; // the loop back, a slave
                    cr1 = value;
                    start();
                    break;
                }
                case pl022::DR:
                {
                    push(value);
                    break;
                }
                case pl022::IMSC:
                {
                    imsc = value;
                    break;
                }
                case pl022::ICR:
                {
                    break;
                }
                case pl022::DMACR:
                {
                    dmacr = value;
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

    struct Pico : spi::Board
    {
        uint32_t port_read(uintptr_t at) override
        {
            ADD_FAILURE() << "a read of 0x" << std::hex << at;
            return 0u;
        }

        void port_write(uintptr_t at, uint32_t value) override
        {
            EXPECT_TRUE(at == SIO_SET or at == SIO_CLEAR) << "a write of 0x" << std::hex << at;
            EXPECT_TRUE(value == CS_BIT or value == SECOND_BIT) << value;
            spi::select(at == SIO_CLEAR, value == SECOND_BIT);
        }

        void pad_write(kos_pin_t pin, uint32_t word) override
        {
            if (pin == CS_PIN)
            {
                spi::select((word & WORD_HIGH) == 0u);
            }
        }
    };

    struct PicoBench
    {
        static constexpr char RAW[] = "/raw/spi0";
        static constexpr char OTHER_RAW[] = "/raw/spi1";
        static constexpr uint32_t PLACE = 1u;
        static constexpr uint32_t OTHER_PLACE = 2u;
        static constexpr uint32_t SIO_PLACE = 3u;
        static constexpr uint32_t FAST_HZ = 62500000u;
        static constexpr uint32_t SLOW_HZ = 2000u;
        static constexpr int32_t MEGAHERTZ = 992063;
        static constexpr int64_t STOP_NS = 1000000;
        static constexpr uint8_t BITS_MIN = 4u;
        static constexpr bool LSB_FIRST = false;
        static constexpr kos_pin_t PINS[] = {CS_PIN, 18u, 19u, 16u};
        static constexpr char SELECT[] = "GPIO17";
        static constexpr uint32_t LEFTOVER_HZ = 1000000u;
        static constexpr bool CLOCK_IS_A_CALL = true;

        Pl022 part[2];
        Pico pico;

        void power_on()
        {
            uintptr_t const bases[] = {mmap::SPI0_BASE, mmap::SPI1_BASE};
            for (uint32_t i = 0u; i < 2u; i++)
            {
                part[i].base = bases[i];
                part[i].extent = pl022::EXTENT;
                part[i].line_bit = 1u << i;
                part[i].clock_hz = CLOCK_HZ;
                part[i].depth = 8u;
                spi::g_parts.push_back(&part[i]);
            }
            spi::g_board = &pico;
            spi::g_clock_hz = CLOCK_HZ;
            spi::g_places = {{PLACE, &part[0]}, {OTHER_PLACE, &part[1]}};
            kickos::test::g_window = {PLACE, mmap::SPI0_BASE, 0x4000u, KOS_WINDOW_DEVICE, RAW};
            kickos::test::g_second = {OTHER_PLACE, mmap::SPI1_BASE, 0x4000u, KOS_WINDOW_DEVICE, nullptr};
            // kos_window_get answers for the places from 0 on without a gap.
            kickos::test::g_added = {{0u, 0x20000000u, 0x100u, KOS_WINDOW_DEVICE, nullptr},
                                     {SIO_PLACE, mmap::SIO_BASE, 0x40u, KOS_WINDOW_DEVICE, nullptr}};
        }

        void drop_port() { kickos::test::g_added.pop_back(); }

        void wire_second(struct kos_spi_bus& bus)
        {
            spi::add_chip_select<kickos::rp2040::board::device>(bus, SECOND_PIN);
        }
    };

    class SpiPl022 : public spi::SpiContract<PicoBench>
    {
    };
}

namespace kickos::test::spi
{
    INSTANTIATE_TYPED_TEST_SUITE_P(Pl022, SpiContract, PicoBench);
    INSTANTIATE_TYPED_TEST_SUITE_P(Pl022, SpiPaced, PicoBench);
    INSTANTIATE_TYPED_TEST_SUITE_P(Pl022, SpiLeftover, PicoBench);
}

TEST_F(SpiPl022, the_rate_is_the_fastest_the_divider_reaches_at_or_under_the_request)
{
    struct Case
    {
        uint32_t asked;
        int32_t rate;
    };
    Case const edges[] = {
        {UINT32_MAX, 62500000}, {62500000u, 62500000}, {62499999u, 31250000}, {31250000u, 31250000},
        {31249999u, 20833333},  {20833333u, 20833333}, {4000000u, 3906250},   {1000000u, 992063},
        {992063u, 992063},      {1923u, 1922},         {1922u, 1922},         {1921u, -KOS_ENOTSUP},
        {1u, -KOS_ENOTSUP},     {0u, -KOS_EINVAL},
    };
    for (Case const& c : edges)
    {
        EXPECT_EQ(device_rc(spi::config_of(c.asked)), c.rate) << c.asked;
    }
    for (uint64_t asked = 1900u; asked < 70000000u; asked += asked / 97u + 1u)
    {
        int32_t best = -KOS_ENOTSUP;
        for (uint32_t cpsr = 2u; cpsr <= 254u; cpsr += 2u)
        {
            for (uint32_t scr = 0u; scr <= 255u; scr++)
            {
                uint32_t const rate = CLOCK_HZ / (cpsr * (scr + 1u));
                if (rate <= asked)
                {
                    best = std::max(best, static_cast<int32_t>(rate));
                    break;
                }
            }
        }
        ASSERT_EQ(device_rc(spi::config_of(static_cast<uint32_t>(asked))), best) << asked;
    }
}

TEST_F(SpiPl022, the_open_turns_the_dma_requests_off)
{
    bench.part[0].dmacr = 3u;
    ASSERT_EQ(open_bus(), 0);
    EXPECT_EQ(bench.part[0].dmacr, 0u);
}

TEST_F(SpiPl022, a_block_that_never_goes_idle_is_not_opened)
{
    part().clock_dead = true;
    std::vector<uint8_t> buf = spi::pattern(9u, 1u);
    ASSERT_EQ(spi::send(&device, buf), -KOS_EIO);
    EXPECT_EQ(open_bus(), -KOS_EIO);
    EXPECT_EQ(bus.regs, 0u);
}

// At 2000 Hz the eight frames a stalled transfer left take 48 ms to go, which the next begin waits for.
TEST_F(SpiPl022, a_deadline_that_passes_while_old_frames_go_out_begins_nothing)
{
    ASSERT_GT(open_device(2000u), 0);
    std::vector<uint8_t> buf = spi::pattern(60u, 0x80u);
    part().clock_dead = true;
    ASSERT_EQ(spi::send(&device, buf), -KOS_EIO);
    part().clock_dead = false;
    part().wire.clear();
    EXPECT_EQ(kos_spi_begin(&device, spi::in_ms(5)), -KOS_ETIMEDOUT);
    EXPECT_FALSE(spi::g_selected);
    EXPECT_FALSE(part().wire.empty());
    for (spi::Frame const& f : part().wire)
    {
        EXPECT_FALSE(f.selected) << "a byte reached the device";
    }
    exchange(6u, 0x20u);
}
