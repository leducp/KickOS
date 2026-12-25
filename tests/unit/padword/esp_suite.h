// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The pin word of the ESP32 and the ESP32-C6 over a fake register file. The including test states the
// part's own values in kickos::test::esp.

#ifndef KICKOS_TESTS_UNIT_PADWORD_ESP_SUITE_H
#define KICKOS_TESTS_UNIT_PADWORD_ESP_SUITE_H

#include "fake_file.h"

#include <gtest/gtest.h>

namespace kickos::test::esp
{
    namespace pm = kickos::esppinmux;
    using File = FakeFile<uint32_t>;

    constexpr uint32_t PIN = 18u;
    constexpr uint32_t FUN_IE = 1u << 9;
    constexpr uint32_t FUN_WPU = 1u << 8;
    constexpr uint32_t ROUTED = 1u << 7;
    constexpr uint32_t HIGH = 0x38u;

    constexpr uint32_t hears(uint32_t signal) { return pm::IN_ROUTE | FUN_IE | (signal << 16); }
    constexpr uintptr_t in_sel(uint32_t signal) { return IN_SEL + 4u * signal; }
    constexpr uintptr_t out_sel(uint32_t pin) { return OUT_SEL + 4u * pin; }

    class EspPadWord : public ::testing::Test
    {
      protected:
        void SetUp() override { File::clear(); }

        void write(uint32_t pin, uint32_t word)
        {
            ASSERT_EQ(pm::refusal<Chip>(pin, word), 0);
            pm::write<Chip, File::at>(pin, word);
        }
    };

    TEST_F(EspPadWord, an_output_signal_is_selected_before_the_pad_is_given_to_the_matrix)
    {
        write(PIN, GPIO_FUNCTION | DRIVES | (UART1_TX << 24));
        EXPECT_EQ(File::file[out_sel(PIN)], UART1_TX);
        EXPECT_EQ(File::file[PAD_18], GPIO_FUNCTION);
        EXPECT_TRUE(File::before(out_sel(PIN), PAD_18));
        EXPECT_EQ(File::file.count(ENABLE_W1TC), 0u);
    }

    TEST_F(EspPadWord, an_input_signal_takes_the_pad_once_its_buffer_is_on)
    {
        write(PIN, PLAIN_GPIO | hears(UART1_RX));
        EXPECT_EQ(File::file[in_sel(UART1_RX)], ROUTED | PIN);
        EXPECT_EQ(File::file[PAD_18], GPIO_FUNCTION | FUN_IE);
        EXPECT_EQ(File::file[out_sel(PIN)], SIMPLE);
        EXPECT_EQ(File::file[ENABLE_W1TC], 1u << PIN) << "a pad that hears alone must not drive";
    }

    TEST_F(EspPadWord, one_pad_drives_a_signal_and_is_heard_by_another)
    {
        write(PIN, GPIO_FUNCTION | DRIVES | (UART1_TX << 24) | hears(UART1_RX));
        EXPECT_EQ(File::file[in_sel(UART1_RX)], ROUTED | PIN);
        EXPECT_EQ(File::file[out_sel(PIN)], UART1_TX);
        EXPECT_EQ(File::file.count(ENABLE_W1TC), 0u);
    }

    TEST_F(EspPadWord, a_pad_given_another_word_is_heard_no_more_and_the_input_idles_high)
    {
        write(PIN, PLAIN_GPIO | hears(UART1_RX));
        write(19u, PLAIN_GPIO);
        EXPECT_EQ(File::file[in_sel(UART1_RX)], ROUTED | PIN) << "another pad's word";
        write(PIN, PLAIN_GPIO);
        EXPECT_EQ(File::file[in_sel(UART1_RX)], ROUTED | HIGH);
    }

    TEST_F(EspPadWord, a_function_that_reaches_an_input_past_the_matrix_takes_it_back)
    {
        File::file[in_sel(UART0_RX)] = ROUTED | HIGH;
        write(DIRECT_RX_PIN, FUN_IE);
        EXPECT_EQ(File::file[in_sel(UART0_RX)], 0u);
    }

    TEST_F(EspPadWord, the_open_drain_is_the_pin_register_s_and_the_rest_of_it_is_kept)
    {
        File::file[PIN_REG + 4u * PIN] = 0x380u;
        write(PIN, PLAIN_GPIO | pm::OPEN_DRAIN | FUN_WPU);
        EXPECT_EQ(File::file[PIN_REG + 4u * PIN], 0x384u);
        EXPECT_EQ(File::file[PAD_18], GPIO_FUNCTION | FUN_WPU);
        write(PIN, PLAIN_GPIO);
        EXPECT_EQ(File::file[PIN_REG + 4u * PIN], 0x380u);
    }

    TEST_F(EspPadWord, an_open_drain_is_set_before_the_output_signal_changes)
    {
        write(PIN, GPIO_FUNCTION | DRIVES | (UART1_TX << 24) | pm::OPEN_DRAIN);
        EXPECT_TRUE(File::before(PIN_REG + 4u * PIN, out_sel(PIN)));
    }

    TEST_F(EspPadWord, a_signal_without_its_arm_and_a_sleep_setting_are_refused)
    {
        EXPECT_EQ(pm::refusal<Chip>(PIN, PLAIN_GPIO | (UART1_RX << 16)), -KOS_EINVAL);
        EXPECT_EQ(pm::refusal<Chip>(PIN, GPIO_FUNCTION | (UART1_TX << 24)), -KOS_EINVAL);
        EXPECT_EQ(pm::refusal<Chip>(PIN, DRIVES | (UART1_TX << 24)), -KOS_EINVAL) << "off the matrix";
        EXPECT_EQ(pm::refusal<Chip>(PIN, PLAIN_GPIO | (1u << 2)), -KOS_EINVAL);
        EXPECT_EQ(pm::refusal<Chip>(PIN, GPIO_FUNCTION) != 0, Chip::OUT_ARM_REQUIRED);
    }
}

#endif
