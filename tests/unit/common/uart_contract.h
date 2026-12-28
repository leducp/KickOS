// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// What every engine of the UART class <kickos/driver/uart.h> owes its caller whatever its
// controller, as one typed suite run against each engine over a register model of its part. An
// engine's test instantiates it with a bench:
//
//   struct Bench
//   {
//       static constexpr Part PART;         // its controller: what it must do is stated HERE
//       static constexpr uint32_t BAUD;     // a rate its open accepts, 0 where it programs none
//       static constexpr RateEdge EDGES[];  // requests on its model's clock: see RateEdge
//       void power_on();                    // a channel its open accepts, its grants held
//       // on its window's place, `device` being what the open is told the channel is
//       int32_t open(struct kos_uart*, struct kos_uart_config const*, char const* device = nullptr);
//       void refuse(struct kos_uart_config*); // the next open refuses, as late as the engine can
//       uint32_t writes();                  // its register writes and platform calls so far
//       void receive_noisy(unsigned char);  // where flags_noise(PART): a byte with that flag alone
//   };
//
// Where turns_on(PART), the bench's kos_periph_enable answers through block_enable, and its
// register model reports each access to block_access.

#ifndef KICKOS_TESTS_UNIT_COMMON_UART_CONTRACT_H
#define KICKOS_TESTS_UNIT_COMMON_UART_CONTRACT_H

#include <kickos/driver/uart.h>
#include <kickos/sys.h>
#include <kickos/sys/errno.h>

#include "../../../system/driver/front/uart_engine.h"

#include <gtest/gtest.h>

#include <stdint.h>

#include <utility>
#include <vector>

namespace kickos::test::uart
{
    namespace engine = kickos::uart::engine;

    // What the engine asked of kos_pinmux_set, and what the kernel answers.
    struct Pins
    {
        std::vector<std::pair<uint32_t, uint32_t>> routed;
        int rc = 0;
    };
    inline Pins g_pins;

    // The channel's block: off until the engine asks for it, or on since the boot.
    struct Block
    {
        bool on = false;
        int rc = 0;                    // what the kernel answers
        uint32_t place = 0xFFFFFFFFu;  // where it was asked
        uint32_t accesses = 0;
        uint32_t early = 0;            // accesses made with the block off
    };
    inline Block g_block;

    inline int block_enable(uint32_t place)
    {
        g_block.place = place;
        if (g_block.rc == 0)
        {
            g_block.on = true;
        }
        return g_block.rc;
    }

    inline void block_access()
    {
        g_block.accesses++;
        if (not g_block.on)
        {
            g_block.early++;
        }
    }

    // The raw device board_rows/board_devices.h wires, by its first row and by its second.
    constexpr char const* WIRED_RAW = "/raw/wired";
    constexpr char const* WIRED_SECOND = "/dev/uart2";

    enum class Part
    {
        PL011,
        NS16550,
        STM32F4,
        K64,
        SCI,
        ESP32,
        ESP32C6,
        USIC
    };

    // Whether the controller's parity unit holds the parity bit at 1 or at 0: Arm DDI 0183G
    // (r1p5) Table 3-11, SPS; TI PC16550D SNLS378C 8.6.2, bit 5. No other part's manual has
    // one; the ESP32's CONF0 has a parity enable and an odd select alone (ESP32 TRM v5.8,
    // Register 19.9).
    constexpr bool sticks(Part part)
    {
        return part == Part::PL011 or part == Part::NS16550;
    }

    // Whether its receiver flags noise on a byte: RM0383 Rev 4 sec.19.6.1, NF; K64 Sub-Family
    // Reference Manual (K64P144M120SF5RM, Rev. 5) 52.3.5, NF.
    constexpr bool flags_noise(Part part)
    {
        return part == Part::STM32F4 or part == Part::K64;
    }

    // Whether its engine routes the pins of its board row: the NS16550's machines have none.
    constexpr bool routes_pins(Part part)
    {
        return part != Part::NS16550;
    }

    // Whether its block has a gate: the NS16550's machines have none.
    constexpr bool turns_on(Part part)
    {
        return part != Part::NS16550;
    }

    // Whether its chip answers -KOS_EBUSY for the console's block. The K64F's and the RP's
    // enable that one for its holder like any other.
    constexpr bool console_is_busy(Part part)
    {
        return turns_on(part) and part != Part::K64 and part != Part::PL011;
    }

    // The receive counters its engine measures. The USIC engine receives nothing.
    constexpr uint32_t measures(Part part)
    {
        if (part == Part::USIC)
        {
            return 0u;
        }
        uint32_t counters = KOS_UART_STAT_RX_BYTES | KOS_UART_STAT_RX_DROPPED
                            | KOS_UART_STAT_RX_FRAMING | KOS_UART_STAT_RX_PARITY;
        if (flags_noise(part))
        {
            counters |= KOS_UART_STAT_RX_NOISE;
        }
        return counters;
    }

    // A request and what it must give. At an end of the divider's range `taken` is the last
    // request that still rounds to the end setting, `rate` what the channel then runs at and
    // `refused` the next request past it. Inside the range `taken` is a request whose nearest
    // setting is not the one below it, and `refused` is 0.
    struct RateEdge
    {
        uint32_t taken;
        int32_t rate;
        uint32_t refused;
    };

    template <typename Bench>
    class UartContract : public ::testing::Test
    {
      protected:
        Bench bench;
        struct kos_uart_stats stats = {};
        struct kos_uart uart = {};
        struct kos_uart_config cfg = {};

        void SetUp() override
        {
            bench.power_on();
            g_pins = {};
            g_block = {};
            cfg.stats = &stats;
            cfg.baud = Bench::BAUD;
            cfg.data_bits = 8u;
            cfg.parity = KOS_UART_PARITY_NONE;
            cfg.stop_bits = 1u;
        }
    };

    // A place no bench holds a window at.
    constexpr uint32_t EMPTY_PLACE = 9u;

    TYPED_TEST_SUITE_P(UartContract);

    TYPED_TEST_P(UartContract, a_refused_open_leaves_the_object_unbound)
    {
        this->uart.regs = 0xDEAD0000u;
        this->uart.ep = 7u;
        this->bench.refuse(&this->cfg);
        EXPECT_LT(this->bench.open(&this->uart, &this->cfg), 0);
        EXPECT_EQ(this->uart.regs, 0u);
        EXPECT_EQ(this->uart.ep, 0u);
    }

    // The first check of every open: nothing of the part is read or written yet.
    TYPED_TEST_P(UartContract, a_malformed_request_is_refused_unbound_before_any_write)
    {
        this->uart.regs = 0xDEAD0000u;
        this->cfg.rsv = 1u;
        uint32_t const writes = this->bench.writes();
        EXPECT_EQ(this->bench.open(&this->uart, &this->cfg), -KOS_EINVAL);
        EXPECT_EQ(this->uart.regs, 0u);
        EXPECT_EQ(this->bench.writes(), writes);
    }

    TYPED_TEST_P(UartContract, a_place_with_no_device_window_is_refused_unbound_before_any_write)
    {
        this->uart.regs = 0xDEAD0000u;
        uint32_t const writes = this->bench.writes();
        EXPECT_EQ(engine::open_window(&this->uart, EMPTY_PLACE, nullptr, &this->cfg), -KOS_EBADF);
        EXPECT_EQ(this->uart.regs, 0u);
        EXPECT_EQ(this->bench.writes(), writes);
    }

    TYPED_TEST_P(UartContract, a_close_unbinds_the_object_and_a_second_one_writes_nothing)
    {
        this->uart.ep = 7u;
        ASSERT_GT(this->bench.open(&this->uart, &this->cfg), 0);
        ASSERT_NE(this->uart.regs, 0u);
        EXPECT_EQ(this->uart.ep, 0u) << "the calls after the open would go to a service";
        EXPECT_EQ(engine::close(&this->uart), 0);
        EXPECT_EQ(this->uart.regs, 0u);
        uint32_t const writes = this->bench.writes();
        EXPECT_EQ(engine::close(&this->uart), 0);
        EXPECT_EQ(this->bench.writes(), writes) << "a store through an unbound object";
    }

    TYPED_TEST_P(UartContract, stick_parity_is_framed_or_refused_with_nothing_written)
    {
        for (uint8_t parity : {KOS_UART_PARITY_MARK, KOS_UART_PARITY_SPACE})
        {
            this->bench.power_on();
            this->cfg.parity = parity;
            uint32_t const writes = this->bench.writes();
            int32_t const opened = this->bench.open(&this->uart, &this->cfg);
            if (sticks(TypeParam::PART))
            {
                EXPECT_GT(opened, 0);
            }
            else
            {
                EXPECT_EQ(opened, -KOS_ENOTSUP);
                EXPECT_EQ(this->bench.writes(), writes);
            }
        }
    }

    TYPED_TEST_P(UartContract, a_rate_runs_at_the_nearest_setting_or_is_refused_unwritten)
    {
        for (RateEdge const& edge : TypeParam::EDGES)
        {
            this->bench.power_on();
            this->cfg.baud = edge.taken;
            EXPECT_EQ(this->bench.open(&this->uart, &this->cfg), edge.rate) << edge.taken;
            if (edge.refused == 0u)
            {
                continue;
            }
            this->bench.power_on();
            this->uart = {};
            this->cfg.baud = edge.refused;
            uint32_t const writes = this->bench.writes();
            EXPECT_EQ(this->bench.open(&this->uart, &this->cfg), -KOS_ENOTSUP) << edge.refused;
            EXPECT_EQ(this->bench.writes(), writes) << edge.refused;
        }
    }

    TYPED_TEST_P(UartContract, an_open_states_the_receive_counters_its_controller_measures)
    {
        this->bench.refuse(&this->cfg);
        ASSERT_LT(this->bench.open(&this->uart, &this->cfg), 0);
        EXPECT_EQ(kos_counter_load(&this->stats.measured), 0u) << "stated by a refused open";
        this->SetUp();
        ASSERT_GT(this->bench.open(&this->uart, &this->cfg), 0);
        EXPECT_EQ(kos_counter_load(&this->stats.measured), measures(TypeParam::PART));
    }

    TYPED_TEST_P(UartContract, a_noisy_byte_is_delivered_and_counted_where_the_receiver_flags_it)
    {
        if constexpr (flags_noise(TypeParam::PART))
        {
            ASSERT_GT(this->bench.open(&this->uart, &this->cfg), 0);
            this->bench.receive_noisy(0x41u);
            unsigned char got[2] = {};
            EXPECT_EQ(engine::read(&this->uart, got, sizeof(got)), 1u);
            EXPECT_EQ(got[0], 0x41u);
            EXPECT_EQ(kos_counter_load(&this->stats.rx_noise), 1u);
            EXPECT_EQ(kos_counter_load(&this->stats.rx_bytes), 1u);
        }
    }

    TYPED_TEST_P(UartContract, an_open_routes_each_pin_of_its_row_with_the_row_s_word)
    {
        if constexpr (routes_pins(TypeParam::PART))
        {
            using Routed = std::vector<std::pair<uint32_t, uint32_t>>;
            ASSERT_GT(this->bench.open(&this->uart, &this->cfg, WIRED_RAW), 0);
            EXPECT_EQ(g_pins.routed, (Routed{{5u, 0x1105u}, {6u, 0x1106u}, {7u, 0x1107u}}));
            this->SetUp();
            ASSERT_GT(this->bench.open(&this->uart, &this->cfg, WIRED_SECOND), 0);
            EXPECT_EQ(g_pins.routed, (Routed{{8u, 0x1108u}, {9u, 0x1109u}}))
                << "two rows over one device: the name picks its own";
        }
    }

    TYPED_TEST_P(UartContract, a_pin_refused_refuses_the_open_with_nothing_written)
    {
        if constexpr (routes_pins(TypeParam::PART))
        {
            g_pins.rc = -KOS_EACCES;
            uint32_t const writes = this->bench.writes();
            EXPECT_EQ(this->bench.open(&this->uart, &this->cfg, WIRED_RAW), -KOS_EACCES);
            EXPECT_EQ(this->uart.regs, 0u);
            // These two benches count the enable of the block, a platform call.
            if (TypeParam::PART != Part::K64 and TypeParam::PART != Part::PL011)
            {
                EXPECT_EQ(this->bench.writes(), writes);
            }
        }
    }

    TYPED_TEST_P(UartContract, a_board_name_no_row_carries_is_refused_with_no_pin_routed)
    {
        if constexpr (routes_pins(TypeParam::PART))
        {
            EXPECT_EQ(this->bench.open(&this->uart, &this->cfg, "/dev/uart9"), -KOS_ENOENT);
            EXPECT_EQ(this->uart.regs, 0u);
            EXPECT_TRUE(g_pins.routed.empty());
        }
    }

    TYPED_TEST_P(UartContract, a_channel_no_row_wires_keeps_its_pins)
    {
        ASSERT_GT(this->bench.open(&this->uart, &this->cfg, "/raw/unwired"), 0);
        EXPECT_TRUE(g_pins.routed.empty());
    }

    TYPED_TEST_P(UartContract, an_open_turns_its_block_on_before_it_reaches_a_register)
    {
        if constexpr (turns_on(TypeParam::PART))
        {
            ASSERT_GT(this->bench.open(&this->uart, &this->cfg), 0);
            EXPECT_EQ(g_block.place, this->uart.window) << "the block is named by its place";
            EXPECT_GT(g_block.accesses, 0u);
            EXPECT_EQ(g_block.early, 0u);
            this->SetUp();
            this->cfg.baud = 0u;
            (void)this->bench.open(&this->uart, &this->cfg);
            EXPECT_TRUE(g_block.on);
            EXPECT_EQ(g_block.early, 0u) << "the divisor in place is read behind the enable too";
        }
    }

    TYPED_TEST_P(UartContract, a_block_that_does_not_turn_on_refuses_the_open_with_no_register_reached)
    {
        if constexpr (turns_on(TypeParam::PART))
        {
            for (int const rc : {-KOS_EBADF, -KOS_EIO, -KOS_ENOTSUP})
            {
                this->SetUp();
                this->uart.regs = 0xDEAD0000u;
                g_block.rc = rc;
                EXPECT_EQ(this->bench.open(&this->uart, &this->cfg, WIRED_RAW), rc);
                EXPECT_EQ(this->uart.regs, 0u);
                EXPECT_EQ(g_block.accesses, 0u) << rc;
                EXPECT_TRUE(g_pins.routed.empty()) << rc;
            }
        }
    }

    TYPED_TEST_P(UartContract, the_console_s_block_is_opened_running)
    {
        if constexpr (console_is_busy(TypeParam::PART))
        {
            g_block.on = true;
            g_block.rc = -KOS_EBUSY;
            EXPECT_GT(this->bench.open(&this->uart, &this->cfg), 0);
            EXPECT_NE(this->uart.regs, 0u);
        }
    }

    REGISTER_TYPED_TEST_SUITE_P(UartContract, a_refused_open_leaves_the_object_unbound,
                                a_malformed_request_is_refused_unbound_before_any_write,
                                a_place_with_no_device_window_is_refused_unbound_before_any_write,
                                a_close_unbinds_the_object_and_a_second_one_writes_nothing,
                                stick_parity_is_framed_or_refused_with_nothing_written,
                                a_rate_runs_at_the_nearest_setting_or_is_refused_unwritten,
                                an_open_states_the_receive_counters_its_controller_measures,
                                a_noisy_byte_is_delivered_and_counted_where_the_receiver_flags_it,
                                an_open_routes_each_pin_of_its_row_with_the_row_s_word,
                                a_pin_refused_refuses_the_open_with_nothing_written,
                                a_board_name_no_row_carries_is_refused_with_no_pin_routed, a_channel_no_row_wires_keeps_its_pins,
                                an_open_turns_its_block_on_before_it_reaches_a_register,
                                a_block_that_does_not_turn_on_refuses_the_open_with_no_register_reached,
                                the_console_s_block_is_opened_running);
}

extern "C" int kos_pinmux_set(kos_pin_t pin, uint32_t word)
{
    kickos::test::uart::g_pins.routed.emplace_back(pin, word);
    return kickos::test::uart::g_pins.rc;
}

#endif
