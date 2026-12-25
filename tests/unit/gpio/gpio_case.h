// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// What one chip's GPIO does, as its manual says it: the registers each call reads and leaves, and
// the words the kernel is given.

#ifndef KICKOS_TESTS_UNIT_GPIO_GPIO_CASE_H
#define KICKOS_TESTS_UNIT_GPIO_GPIO_CASE_H

#include <kickos/driver/gpio.h>

#include <stdint.h>

#include <initializer_list>

// A register of the port's window.
struct Reg
{
    uint32_t at;
    uint32_t value;
};

// The registers a call finds, all others 0, and those that differ from 0 once it has run.
struct Step
{
    std::initializer_list<Reg> before;
    std::initializer_list<Reg> after;
};

constexpr uint32_t WORD_NONE = 0xFFFFFFFFu; // the pad has no such setting
constexpr kos_pin_t NO_PIN = 0xFFFFFFFFu;

constexpr uint32_t NO_REG = 0xFFFFFFFFu;

// The registers of a port that says itself which way a pin goes, as the model of the pins reads them.
struct ModelRegs
{
    uint32_t out = NO_REG;
    uint32_t set = NO_REG;
    uint32_t clear = NO_REG;
    uint32_t direction = NO_REG;
    uint32_t output = NO_REG; // sets bits of the direction
    uint32_t input = NO_REG;  // clears them
    bool masked = false;      // the PL061: the data's address is its mask, and an input drops a level
};

struct GpioCase
{
    char const* window;    // the grant that reaches the pins
    kos_pin_t pins[2];     // two one access reaches together
    kos_pin_t elsewhere;   // one it does not
    uint32_t bits[2];      // the pins' bits, in the handle's masks
    uint32_t width;        // of a register, in bytes
    Step set;              // the first pin
    Step clear;            // the first pin
    Step toggle;           // both
    Step write;            // both, the first to 0 and the second to 1
    Step output = {};      // both, on a port the model reads
    Step input = {};       // both, the same
    std::initializer_list<Reg> levels; // the first pin high, the second low
    uint32_t read;
    uint32_t input_word;   // with the pad a pin has when nothing states it
    uint32_t output_word;     // at 1
    uint32_t output_low_word; // at 0
    uint32_t release_word;
    uint32_t pulled_up;     // an input
    uint32_t pulled_output; // an output
    uint32_t drained;      // an output
    struct kos_gpio_offer offer;
    uint32_t drain = 0u;   // the word's open drain, on a port the model reads
    ModelRegs regs = {};
    kos_pin_t input_only;  // a pin with no output
};

#endif
