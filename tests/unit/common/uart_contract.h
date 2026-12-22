// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// What every engine of the UART class <kickos/driver/uart.h> owes its caller whatever its
// controller, as one typed suite run against each engine over a register model of its part. An
// engine's test instantiates it with a bench:
//
//   struct Bench
//   {
//       static constexpr uint32_t BAUD;     // a rate its open accepts, 0 where it programs none
//       void power_on();                    // a channel its open accepts, its grants held
//       int32_t open(struct kos_uart*, struct kos_uart_config const*); // on its window's place
//       void refuse(struct kos_uart_config*); // the next open refuses, as late as the engine can
//       uint32_t writes();                  // its register writes and platform calls so far
//   };

#ifndef KICKOS_TESTS_UNIT_COMMON_UART_CONTRACT_H
#define KICKOS_TESTS_UNIT_COMMON_UART_CONTRACT_H

#include <kickos/driver/uart.h>
#include <kickos/sys/errno.h>

#include <gtest/gtest.h>

#include <stdint.h>

namespace kickos::test::uart
{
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
            cfg.stats = &stats;
            cfg.baud = Bench::BAUD;
            cfg.data_bits = 8u;
            cfg.parity = KOS_UART_PARITY_NONE;
            cfg.stop_bits = 1u;
        }
    };

    TYPED_TEST_SUITE_P(UartContract);

    TYPED_TEST_P(UartContract, a_refused_open_leaves_the_object_unbound)
    {
        this->uart.regs = 0xDEAD0000u;
        this->bench.refuse(&this->cfg);
        EXPECT_LT(this->bench.open(&this->uart, &this->cfg), 0);
        EXPECT_EQ(this->uart.regs, 0u);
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

    TYPED_TEST_P(UartContract, a_close_unbinds_the_object_and_a_second_one_writes_nothing)
    {
        ASSERT_GT(this->bench.open(&this->uart, &this->cfg), 0);
        ASSERT_NE(this->uart.regs, 0u);
        EXPECT_EQ(kos_uart_close(&this->uart), 0);
        EXPECT_EQ(this->uart.regs, 0u);
        uint32_t const writes = this->bench.writes();
        EXPECT_EQ(kos_uart_close(&this->uart), 0);
        EXPECT_EQ(this->bench.writes(), writes) << "a store through an unbound object";
    }

    REGISTER_TYPED_TEST_SUITE_P(UartContract, a_refused_open_leaves_the_object_unbound,
                                a_malformed_request_is_refused_unbound_before_any_write,
                                a_close_unbinds_the_object_and_a_second_one_writes_nothing);
}

#endif
