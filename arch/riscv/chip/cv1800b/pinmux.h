// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The CV1800B pads KOS_SYS_PINMUX_SET reaches, and the registers one call writes for each. "pinout" is
// Sophgo's CV180xb-Pinout-v1.xlsx: sheet 1 gives each pad's function register, sheet 3 its pad control
// register, that register's bits and its reset value.
//
// func encoding:
//   bit[2]      PU, pull up      } written as they are where bit 4 is set; where it is clear they must
//   bit[3]      PD, pull down    } be 0, and the pad gets the pull it has at reset
//   bit[10]     HE, bus holder   }
//   bit[4]      the word states the pull
//   bits[7:5]   DS, the drive, exclusive-or 2: 0 is the reset value, 2
//   bits[9:8]   ST, the Schmitt trigger
//   bit[11]     SL, slow slew
//   bits[14:12] the function, 3 being the pad's GPIO
// Every other bit is refused, as is one the pad has no field for: the 1.8 V pads have no DS[2], the
// 3.3 V ones no ST[1] and no HE, and the Ethernet and audio pads no pad control at all.

#ifndef KICKOS_ARCH_RISCV_CHIP_CV1800B_PINMUX_H
#define KICKOS_ARCH_RISCV_CHIP_CV1800B_PINMUX_H

#include <kickos/chip_limits.h>
#include <kickos/chip_mmap.h>
#include <kickos/sys/errno.h>

#include <stdint.h>

namespace kickos::cv1800b::pinmux
{
    constexpr uint32_t FUNCTION_SHIFT = 12u;
    constexpr uint32_t FUNCTION_MASK = 0x7u;
    constexpr uint32_t GPIO = 3u;

    constexpr uint32_t PULL_STATED = 1u << 4;

    constexpr uint32_t PAD_PU = 1u << 2;
    constexpr uint32_t PAD_PD = 1u << 3;
    constexpr uint32_t PAD_DS_RESET = 2u << 5;
    constexpr uint32_t PAD_HE = 1u << 10;
    constexpr uint32_t PAD_PULL = PAD_PU | PAD_PD | PAD_HE;
    constexpr uint32_t PAD_SL = 1u << 11;

    // Which fields a pad's control register has. All pads of a kind reset alike, but for the pull.
    enum class Kind : uint8_t
    {
        IO18,  // a "1.8V GPIO": DS[1:0], ST[1:0], HE
        IO33,  // an "18OD33 IO": DS[2:0], ST[0]
        FIXED, // an "ETH GPIO" or "AUDIO GPIO": no such register
    };

    constexpr uint32_t pad_fields(Kind kind)
    {
        switch (kind)
        {
            case Kind::IO18:
            {
                return PAD_PULL | (3u << 5) | (3u << 8) | PAD_SL;
            }
            case Kind::IO33:
            {
                return PAD_PU | PAD_PD | (7u << 5) | (1u << 8) | PAD_SL;
            }
            default:
            {
                return 0u;
            }
        }
    }

    struct Pad
    {
        uint8_t pin;
        Kind kind;
        uint16_t function; // its register's offset in PINMUX
        uint32_t control;  // its register, physical, or 0
        uint32_t reset_pull;
    };

    inline constexpr Pad PADS[] = {
        {KICKOS_PIN_SD0_CLK, Kind::IO33, 0x000u, 0x03001A00u, PAD_PD},
        {KICKOS_PIN_SD0_CMD, Kind::IO33, 0x004u, 0x03001A04u, PAD_PD},
        {KICKOS_PIN_SD0_D0, Kind::IO33, 0x008u, 0x03001A08u, PAD_PD},
        {KICKOS_PIN_SD0_D1, Kind::IO33, 0x00Cu, 0x03001A0Cu, PAD_PD},
        {KICKOS_PIN_SD0_D2, Kind::IO33, 0x010u, 0x03001A10u, PAD_PD},
        {KICKOS_PIN_SD0_D3, Kind::IO33, 0x014u, 0x03001A14u, PAD_PD},
        {KICKOS_PIN_SD0_CD, Kind::IO33, 0x018u, 0x03001900u, PAD_PU},
        {KICKOS_PIN_SD0_PWR_EN, Kind::IO33, 0x01Cu, 0x03001904u, PAD_PD},
        {KICKOS_PIN_SPK_EN, Kind::IO33, 0x020u, 0x03001908u, PAD_PD},
        {KICKOS_PIN_UART0_TX, Kind::IO33, 0x024u, 0x0300190Cu, PAD_PU},
        {KICKOS_PIN_UART0_RX, Kind::IO33, 0x028u, 0x03001910u, PAD_PU},
        {KICKOS_PIN_SPINOR_HOLD_X, Kind::IO33, 0x02Cu, 0x03001914u, PAD_PD},
        {KICKOS_PIN_SPINOR_SCK, Kind::IO33, 0x030u, 0x03001918u, PAD_PD},
        {KICKOS_PIN_SPINOR_MOSI, Kind::IO33, 0x034u, 0x0300191Cu, PAD_PU},
        {KICKOS_PIN_SPINOR_WP_X, Kind::IO33, 0x038u, 0x03001920u, PAD_PU},
        {KICKOS_PIN_SPINOR_MISO, Kind::IO33, 0x03Cu, 0x03001924u, PAD_PU},
        {KICKOS_PIN_SPINOR_CS_X, Kind::IO33, 0x040u, 0x03001928u, PAD_PD},
        {KICKOS_PIN_IIC0_SCL, Kind::IO33, 0x04Cu, 0x03001934u, PAD_PU},
        {KICKOS_PIN_IIC0_SDA, Kind::IO33, 0x050u, 0x03001938u, PAD_PU},
        {KICKOS_PIN_AUX0, Kind::IO33, 0x054u, 0x0300193Cu, PAD_PD},
        {KICKOS_PIN_PWR_SEQ2, Kind::IO18, 0x068u, 0x05027010u, PAD_PD},
        {KICKOS_PIN_SD1_GPIO1, Kind::IO33, 0x084u, 0x05027030u, PAD_PD},
        {KICKOS_PIN_SD1_GPIO0, Kind::IO33, 0x088u, 0x05027034u, PAD_PD},
        {KICKOS_PIN_SD1_D3, Kind::IO33, 0x08Cu, 0x05027038u, PAD_PD},
        {KICKOS_PIN_SD1_D2, Kind::IO33, 0x090u, 0x0502703Cu, PAD_PD},
        {KICKOS_PIN_SD1_D1, Kind::IO33, 0x094u, 0x05027040u, PAD_PD},
        {KICKOS_PIN_SD1_D0, Kind::IO33, 0x098u, 0x05027044u, PAD_PD},
        {KICKOS_PIN_SD1_CMD, Kind::IO33, 0x09Cu, 0x05027048u, PAD_PD},
        {KICKOS_PIN_SD1_CLK, Kind::IO33, 0x0A0u, 0x0502704Cu, PAD_PD},
        {KICKOS_PIN_ADC1, Kind::IO18, 0x0A8u, 0x03001804u, PAD_PD},
        {KICKOS_PIN_USB_VBUS_DET, Kind::IO18, 0x0ACu, 0x03001808u, 0u},
        {KICKOS_PIN_PAD_ETH_TXP, Kind::FIXED, 0x0C0u, 0u, 0u},
        {KICKOS_PIN_PAD_ETH_TXM, Kind::FIXED, 0x0C4u, 0u, 0u},
        {KICKOS_PIN_PAD_ETH_RXP, Kind::FIXED, 0x0C8u, 0u, 0u},
        {KICKOS_PIN_PAD_ETH_RXM, Kind::FIXED, 0x0CCu, 0u, 0u},
        {KICKOS_PIN_PAD_MIPIRX4N, Kind::IO18, 0x0D4u, 0x03001C04u, PAD_PD},
        {KICKOS_PIN_PAD_MIPIRX4P, Kind::IO18, 0x0D8u, 0x03001C08u, PAD_PD},
        {KICKOS_PIN_PAD_MIPIRX3N, Kind::IO18, 0x0DCu, 0x03001C0Cu, PAD_PD},
        {KICKOS_PIN_PAD_MIPIRX3P, Kind::IO18, 0x0E0u, 0x03001C10u, PAD_PD},
        {KICKOS_PIN_PAD_MIPIRX2N, Kind::IO18, 0x0E4u, 0x03001C14u, PAD_PD},
        {KICKOS_PIN_PAD_MIPIRX2P, Kind::IO18, 0x0E8u, 0x03001C18u, PAD_PD},
        {KICKOS_PIN_PAD_MIPIRX1N, Kind::IO18, 0x0ECu, 0x03001C1Cu, PAD_PD},
        {KICKOS_PIN_PAD_MIPIRX1P, Kind::IO18, 0x0F0u, 0x03001C20u, PAD_PD},
        {KICKOS_PIN_PAD_MIPIRX0N, Kind::IO18, 0x0F4u, 0x03001C24u, PAD_PD},
        {KICKOS_PIN_PAD_MIPIRX0P, Kind::IO18, 0x0F8u, 0x03001C28u, PAD_PD},
        {KICKOS_PIN_PAD_AUD_AINL_MIC, Kind::FIXED, 0x120u, 0u, 0u},
        {KICKOS_PIN_PAD_AUD_AOUTR, Kind::FIXED, 0x12Cu, 0u, 0u},
    };

    // The writes one call makes: rc 0 and each register, by its physical address, with its value, or a
    // refusal and no write.
    struct Plan
    {
        int rc;
        uintptr_t control; // 0 for a pad without
        uint32_t control_value;
        uintptr_t function;
        uint32_t function_value;
    };

    constexpr Plan plan(uint32_t pin, uint32_t func)
    {
        Plan p = {-KOS_EINVAL, 0, 0, 0, 0};
        for (Pad const& pad : PADS)
        {
            if (pad.pin != pin)
            {
                continue;
            }
            uint32_t const function = func >> FUNCTION_SHIFT;
            uint32_t control = func & ((1u << FUNCTION_SHIFT) - 1u) & ~PULL_STATED;
            if (function > FUNCTION_MASK or (control & ~pad_fields(pad.kind)) != 0u)
            {
                return p;
            }
            if ((func & PULL_STATED) == 0u)
            {
                if ((control & PAD_PULL) != 0u)
                {
                    return p;
                }
                control |= pad.reset_pull;
            }
            p.rc = 0;
            if (pad.kind != Kind::FIXED)
            {
                p.control = pad.control;
                p.control_value = control ^ PAD_DS_RESET;
            }
            p.function = mmap::PINMUX_BASE + pad.function;
            p.function_value = function;
            return p;
        }
        return p;
    }
}

#endif
