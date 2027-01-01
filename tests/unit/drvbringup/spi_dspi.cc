// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The DSPI engine (system/driver/mk64f/spi_dspi.cc) with the FRDM-K64F's board rows, over a model of two of the
// modules: the class contract every engine owes. The model is of the K64 Sub-Family Reference Manual, Rev. 4
// ("RM"), chapter 50, with offsets and bits written out. dspi_stall.cc has what is this controller's own.
//
// What this cannot witness: a real part's timing (frdmk64f).

#include <spi_contract.h>

#include <board_devices.h>
#include <kickos/chip_mmap.h>

#include <dspi_class.h>

namespace mmap = kickos::mk64f::mmap;
namespace spi = kickos::test::spi;

namespace
{
    constexpr uint32_t CLOCK_HZ = 60000000u;
    constexpr uintptr_t OTHER_AT = mmap::DSPI0_BASE + 0x1000u;
    constexpr uintptr_t PORT_AT = mmap::GPIOA_BASE + 2u * mmap::GPIO_STRIDE;
    constexpr kos_pin_t CS_PIN = 68u; // PTC4
    constexpr uint32_t CS_BIT = 1u << 4;
    constexpr kos_pin_t SECOND_PIN = 69u; // PTC5, which the board does not name
    constexpr uint32_t SECOND_BIT = 1u << 5;
    constexpr uint32_t CLEARS = (1u << 11) | (1u << 10); // MCR's CLR_TXF and CLR_RXF, which read 0
    // The engine polls, so it is a read that takes the time.
    constexpr int64_t READ_NS = 200;

    struct Dspi : spi::Part
    {
        bool gated = true;
        uint32_t mcr = 0x4001u;
        uint32_t ctar0 = 0x78000000u;

        bool halted() const { return (mcr & 1u) != 0u; }

        // The Running state, which HALT ends at the end of the frame in the shifter (RM 50.4.1).
        bool enabled() const override { return (mcr & 0x4000u) == 0u and (not halted() or shifting); }
        // Told to stop is all a block with no clock can be: its frame never ends.
        bool stopped() const override { return halted() and (not shifting or clock_dead); }
        bool interrupts() const override { return false; }
        bool raises() const override { return false; }
        bool cpol() const override { return (ctar0 & (1u << 26)) != 0u; }
        bool cpha() const override { return (ctar0 & (1u << 25)) != 0u; }
        uint32_t bits() const override { return ((ctar0 >> 27) & 0xFu) + 1u; }

        // RM Tables 50-3 and 50-4.
        uint32_t divider() const override
        {
            constexpr uint32_t PRESCALER[] = {2u, 3u, 5u, 7u};
            uint32_t const br = ctar0 & 0xFu;
            uint32_t scaler = 1u << br;
            if (br < 3u)
            {
                scaler = 2u * (br + 1u);
            }
            return PRESCALER[(ctar0 >> 16) & 3u] * scaler / (1u + (ctar0 >> 31));
        }

        void power(bool on) override { gated = not on; }

        uint32_t read(uintptr_t offset) override
        {
            misuses += gated;
            spi::advance(spi::g_now + READ_NS);
            switch (offset)
            {
                case 0x0Cu:
                {
                    return ctar0;
                }
                case 0x2Cu:
                {
                    return (static_cast<uint32_t>(enabled()) << 30) | (static_cast<uint32_t>(tx.size()) << 12)
                           | (static_cast<uint32_t>(rx.size()) << 4);
                }
                case 0x38u:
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
            misuses += gated;
            switch (offset)
            {
                case 0x00u:
                {
                    // HALT and MDIS alone may change in the Running state (RM 50.3.1).
                    misuses += enabled() and ((value ^ mcr) & ~0x4001u) != 0u;
                    misuses += (value & ~(0x80000001u | CLEARS)) != 0u;
                    if ((value & (1u << 11)) != 0u)
                    {
                        tx.clear();
                    }
                    if ((value & (1u << 10)) != 0u)
                    {
                        rx.clear();
                    }
                    mcr = value & ~CLEARS;
                    start();
                    break;
                }
                case 0x0Cu:
                {
                    misuses += enabled(); // the Stopped state is the safe one (RM 50.4.1)
                    ctar0 = value;
                    break;
                }
                case 0x34u:
                {
                    misuses += value > 0xFFFFu; // a chip select of the module's own, another CTAR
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

    // Port C (RM 55.2).
    struct Frdm : spi::Board
    {
        uint32_t level = 0u;
        uint32_t direction = 0u;
        bool routed = false; // the pad is the port's
        bool second = false; // PTC5 is an output too

        void settle()
        {
            spi::select(routed and (direction & CS_BIT) != 0u and (level & CS_BIT) == 0u);
            spi::select(second and (level & SECOND_BIT) == 0u, true);
        }

        uint32_t port_read(uintptr_t at) override
        {
            if (at == PORT_AT)
            {
                return level;
            }
            EXPECT_EQ(at, PORT_AT + 0x14u);
            return direction;
        }

        void port_write(uintptr_t at, uint32_t value) override
        {
            if (at == PORT_AT + 0x14u)
            {
                direction = value;
            }
            else if (at == PORT_AT + 0x04u)
            {
                level |= value;
            }
            else
            {
                EXPECT_EQ(at, PORT_AT + 0x08u);
                level &= ~value;
            }
            settle();
        }

        void pad_write(kos_pin_t pin, uint32_t word) override
        {
            if (pin == CS_PIN)
            {
                routed = ((word >> 8) & 7u) == 1u;
                settle();
            }
        }
    };

    struct FrdmBench
    {
        static constexpr char RAW[] = "/raw/dspi0";
        static constexpr char OTHER_RAW[] = "/raw/dspi1";
        static constexpr uint32_t PLACE = 1u;
        static constexpr uint32_t OTHER_PLACE = 2u;
        static constexpr uint32_t PORT_PLACE = 3u;
        static constexpr uint32_t FAST_HZ = 30000000u;
        static constexpr uint32_t SLOW_HZ = 1000u;
        static constexpr int32_t MEGAHERTZ = 937500;
        // The frame in the shifter runs to its end, 12 ms in this model, and a deadline is read every 256 polls.
        static constexpr int64_t STOP_NS = 13000000;
        static constexpr uint8_t BITS_MIN = 8u;
        static constexpr bool LSB_FIRST = true;
        static constexpr kos_pin_t PINS[] = {CS_PIN, 97u, 98u, 99u};
        static constexpr char SELECT[] = "PTC4";
        static constexpr uint32_t LEFTOVER_HZ = 1000000u;
        static constexpr bool CLOCK_IS_A_CALL = true;

        Dspi part[2];
        Frdm frdm;

        void power_on()
        {
            uintptr_t const bases[] = {mmap::DSPI0_BASE, OTHER_AT};
            for (uint32_t i = 0u; i < 2u; i++)
            {
                part[i].base = bases[i];
                part[i].extent = 0x1000u;
                part[i].line_bit = 1u << i;
                part[i].clock_hz = CLOCK_HZ;
                part[i].depth = 4u;
                spi::g_parts.push_back(&part[i]);
            }
            spi::g_board = &frdm;
            spi::g_clock_hz = CLOCK_HZ;
            spi::g_places = {{PLACE, &part[0]}, {OTHER_PLACE, &part[1]}};
            kickos::test::g_window = {PLACE, mmap::DSPI0_BASE, 0x1000u, KOS_WINDOW_DEVICE, RAW};
            kickos::test::g_second = {OTHER_PLACE, OTHER_AT, 0x1000u, KOS_WINDOW_DEVICE, OTHER_RAW};
            // kos_window_get answers for the places from 0 on without a gap.
            kickos::test::g_added = {{0u, 0x20000000u, 0x100u, KOS_WINDOW_DEVICE, nullptr},
                                     {PORT_PLACE, PORT_AT, mmap::GPIO_STRIDE, KOS_WINDOW_DEVICE, nullptr}};
        }

        void drop_port() { kickos::test::g_added.pop_back(); }

        void wire_second(struct kos_spi_bus& bus)
        {
            frdm.level |= SECOND_BIT;
            frdm.second = true;
            spi::add_chip_select<kickos::mk64f::board::device>(bus, SECOND_PIN);
        }
    };
}

uint32_t kickos::mk64f::driver::dspi_rx_count(uintptr_t regs)
{
    return (mmio_read(regs + 0x2Cu, 4u) >> 4) & 0xFu;
}

namespace kickos::test::spi
{
    GTEST_ALLOW_UNINSTANTIATED_PARAMETERIZED_TEST(SpiPaced);
    INSTANTIATE_TYPED_TEST_SUITE_P(Dspi, SpiContract, FrdmBench);
    INSTANTIATE_TYPED_TEST_SUITE_P(Dspi, SpiLeftover, FrdmBench);

    class DspiPolled : public SpiContract<FrdmBench>
    {
    };

    // The clock is read once in 256 polls, each of a few register reads, and the frame takes 9 us.
    TEST_F(DspiPolled, a_deadline_is_met_within_the_polls_between_two_looks_at_the_clock)
    {
        std::vector<uint8_t> buf = pattern(6000u, 1u);
        kos_monotonic_t const until = in_ms(2);
        EXPECT_EQ(send(&this->device, buf, until), -KOS_ETIMEDOUT);
        EXPECT_GE(g_now, until.ns);
        EXPECT_LT(g_now, until.ns + 300000);
    }

    TEST_F(DspiPolled, a_dead_block_is_given_up_in_a_bounded_time)
    {
        this->part().clock_dead = true;
        int64_t const start = g_now;
        std::vector<uint8_t> buf = pattern(9u, 1u);
        EXPECT_EQ(send(&this->device, buf), -KOS_EIO);
        EXPECT_LT(g_now - start, 1000000000);
    }

    TEST_F(DspiPolled, the_device_of_a_thread_that_ended_gets_its_last_byte_whole)
    {
        std::vector<uint8_t> lost = pattern(60u, 0x80u);
        g_dies_at = g_now + 200000;
        EXPECT_THROW((void)send(&this->device, lost), Death);
        ASSERT_TRUE(g_selected and this->part().shifting);
        g_edges.clear();
        this->exchange_alone(4u, 2u);
        ASSERT_EQ(g_edges.size(), 3u);
        EXPECT_FALSE(g_edges[0].asserted);
        EXPECT_FALSE(g_edges[0].busy);
    }

    TEST_F(DspiPolled, a_block_that_does_not_stop_is_eio_with_the_old_chip_select_released)
    {
        std::vector<uint8_t> buf = pattern(60u, 0x80u);
        g_dies_at = g_now + 200000;
        EXPECT_THROW((void)send(&this->device, buf), Death);
        ASSERT_TRUE(g_selected);
        this->part().clock_dead = true;
        EXPECT_EQ(send(&this->device, buf), -KOS_EIO);
        EXPECT_FALSE(g_selected);
    }

    // Left by a driver that died with a frame in the shifter and no clock to end it.
    TEST_F(DspiPolled, an_open_that_cannot_stop_the_block_leaves_it_off)
    {
        std::vector<uint8_t> lost = pattern(60u, 0x80u);
        g_dies_at = g_now + 200000;
        EXPECT_THROW((void)send(&this->device, lost), Death);
        this->part().clock_dead = true;

        EXPECT_EQ(this->open_bus(), -KOS_EIO);
        EXPECT_TRUE(static_cast<Dspi&>(this->part()).gated);
        EXPECT_EQ(this->bus.regs, 0u);

        this->part().clock_dead = false;
        ASSERT_EQ(this->open_bus(), 0);
        ASSERT_GT(this->open_device(1000000u), 0);
        this->exchange(9u, 1u);
    }
}
