// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The XMC4800 USIC SSC engine (system/driver/xmc4800/spi_usic.cc) over a model of two channels that clocks words in
// time: what the next thread finds on a bus whose thread ended. usic_stall.cc has what is this controller's own.
//
// The model is of the XMC4700/XMC4800 Reference Manual, V1.3 ("RM"), chapter 18, with offsets and bits written out.
//
// What this cannot witness: a real channel's timing (xmc4800-relax).

#include <spi_contract.h>

#include <kickos/driver/held_line.h>

namespace spi = kickos::test::spi;

namespace
{
    constexpr uint32_t PERIPH_HZ = 144000000u;
    constexpr uintptr_t CHANNEL_AT = 0x40030200u;
    constexpr uintptr_t OTHER_AT = 0x48020000u;
    constexpr uint32_t CHANNEL_SIZE = 0x200u;
    constexpr uint32_t TDV = 1u << 7;
    constexpr uint32_t MSLS = 1u << 0;
    constexpr uint32_t RIF = 1u << 14;
    constexpr uint32_t AIF = 1u << 15;

    struct Usic : spi::Part
    {
        uint32_t ccr = 0u;
        uint32_t fdr = 0u;
        uint32_t brg = 0u;
        uint32_t sctr = 0u;
        uint32_t tcsr = 0u;
        uint32_t pcr = 0u;
        uint32_t psr = 0u;
        bool frame = false;     // the internal MSLS
        bool first = false;     // the word in the shifter opened it
        uint32_t taken_pcr = 0u; // PCR as the frame took it at its start (RM 18.4.2.1)
        uint32_t taken_tcsr = 0u;

        bool enabled() const override { return (ccr & 0xFu) == 1u; }
        bool interrupts() const override { return (ccr & (RIF | AIF)) != 0u; }
        bool raises() const override { return false; } // an event is a pulse, which the host banks
        bool cpol() const override { return false; }
        bool cpha() const override { return false; }
        uint32_t bits() const override { return ((sctr >> 24) & 0xFu) + 1u; }
        bool selects() const override { return (tcsr & (3u << 10)) == 1u << 10; } // TDEN

        // RM eq.18.2 and 18.8.
        uint32_t divider() const override
        {
            uint32_t const step = fdr & 0x3FFu;
            if (step == 0u)
            {
                return 0u;
            }
            return 2u * (((brg >> 16) & 0x3FFu) + 1u) * 1024u / step;
        }

        void power(bool) override {}

        void select_lines()
        {
            uint32_t lines = 0u;
            if (frame)
            {
                lines = taken_pcr >> 16;
            }
            if (this == spi::g_parts[0])
            {
                spi::select((lines & (1u << 0)) != 0u);
                spi::select((lines & (1u << 3)) != 0u, true);
            }
        }

        void end_frame()
        {
            frame = false;
            psr &= ~MSLS;
            select_lines();
        }

        void frame_starts() override
        {
            first = not frame or (tcsr & (1u << 5)) != 0u or (psr & MSLS) == 0u; // SOF, or PSR.MSLS cleared
            if (first)
            {
                end_frame();
                taken_pcr = pcr;
                frame = true;
                psr |= MSLS;
                select_lines();
            }
            taken_tcsr = tcsr;
            tcsr &= ~(TDV | (1u << 5) | (1u << 6)); // RM p.18-188 and 18-189
        }

        void frame_received() override
        {
            if (first)
            {
                psr |= AIF;
            }
            else
            {
                psr |= RIF;
            }
            if (interrupts())
            {
                spi::g_banked |= line_bit;
            }
        }

        // End-of-frame control (RM 18.4.3.6): TCSR.EOF, PSR.MSLS cleared meanwhile, or no PCR.FEM and no word.
        void frame_ends() override
        {
            bool const holds = (taken_pcr & (1u << 3)) != 0u;
            if ((taken_tcsr & (1u << 6)) != 0u or (psr & MSLS) == 0u or (not holds and tx.empty()))
            {
                end_frame();
            }
        }

        uint32_t read(uintptr_t offset) override
        {
            switch (offset)
            {
                case 0x0Cu:
                {
                    return 1u;
                }
                case 0x10u:
                {
                    return fdr;
                }
                case 0x14u:
                {
                    return brg;
                }
                case 0x38u:
                {
                    return tcsr;
                }
                case 0x40u:
                {
                    return ccr;
                }
                case 0x48u:
                {
                    return psr;
                }
                case 0x54u:
                {
                    if (rx.empty())
                    {
                        return 0u;
                    }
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
                case 0x0Cu: // KSCFG
                case 0x18u: // INPR
                case 0x1Cu: // DX0CR
                {
                    break;
                }
                case 0x34u:
                {
                    sctr = value;
                    break;
                }
                case 0x38u:
                {
                    tcsr = (value & ~TDV) | (tcsr & TDV);
                    start();
                    break;
                }
                case 0x3Cu:
                {
                    pcr = value;
                    break;
                }
                case 0x4Cu:
                {
                    psr &= ~(value & (MSLS | RIF | AIF));
                    if ((value & MSLS) != 0u and not shifting)
                    {
                        end_frame();
                    }
                    break;
                }
                case 0x68u:
                {
                    if ((value & 3u) == 2u) // MTDV
                    {
                        tcsr &= ~TDV;
                        tx.clear();
                    }
                    break;
                }
                case 0x80u:
                {
                    tx.assign(1u, value & frame_mask());
                    tcsr |= TDV;
                    start();
                    break;
                }
                default:
                {
                    ADD_FAILURE() << "a write of register 0x" << std::hex << offset;
                    break;
                }
            }
        }

        void write_privileged(uintptr_t offset, uint32_t value) override
        {
            switch (offset)
            {
                case 0x10u:
                {
                    fdr = value;
                    break;
                }
                case 0x14u:
                {
                    brg = value;
                    break;
                }
                case 0x40u:
                {
                    ccr = value;
                    if (not enabled())
                    {
                        shifting = false;
                        end_frame();
                    }
                    start();
                    break;
                }
                default:
                {
                    ADD_FAILURE() << "a privileged write of register 0x" << std::hex << offset;
                    break;
                }
            }
        }
    };

    struct NoPins : spi::Board
    {
        uint32_t port_read(uintptr_t at) override
        {
            ADD_FAILURE() << "a read of 0x" << std::hex << at;
            return 0u;
        }

        void port_write(uintptr_t at, uint32_t) override { ADD_FAILURE() << "a write of 0x" << std::hex << at; }

        void pad_write(kos_pin_t pin, uint32_t) override { ADD_FAILURE() << "pin " << pin; }
    };

    struct RelaxBench
    {
        static constexpr char RAW[] = "/raw/usic0/ch1";
        static constexpr uint32_t PLACE = 1u;
        static constexpr uint32_t OTHER_PLACE = 2u;
        static constexpr uint32_t LEFTOVER_HZ = 0u;
        static constexpr bool CLOCK_IS_A_CALL = true;

        Usic part[2];
        NoPins none;

        void power_on()
        {
            uintptr_t const bases[] = {CHANNEL_AT, OTHER_AT};
            for (uint32_t i = 0u; i < 2u; i++)
            {
                part[i].base = bases[i];
                part[i].extent = CHANNEL_SIZE;
                part[i].line_bit = 1u << i;
                part[i].clock_hz = PERIPH_HZ;
                part[i].depth = 2u; // the receive side, RBUF0 and RBUF1
                spi::g_parts.push_back(&part[i]);
            }
            spi::g_board = &none;
            spi::g_clock_hz = PERIPH_HZ;
            spi::g_places = {{PLACE, &part[0]}, {OTHER_PLACE, &part[1]}};
            kickos::test::g_window = {PLACE, CHANNEL_AT, CHANNEL_SIZE, KOS_WINDOW_DEVICE, RAW};
        }

        // The rows of tests/unit/common/board_rows name selo0 and selo3.
        void wire_second(struct kos_spi_bus&) {}
    };
}

uint16_t kickos::driver::held_line(char const*)
{
    return 1u;
}

namespace kickos::test::spi
{
    GTEST_ALLOW_UNINSTANTIATED_PARAMETERIZED_TEST(SpiContract);
    GTEST_ALLOW_UNINSTANTIATED_PARAMETERIZED_TEST(SpiPaced);
    INSTANTIATE_TYPED_TEST_SUITE_P(Usic, SpiLeftover, RelaxBench);
}
