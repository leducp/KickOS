// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// A task muxes the pins it holds and no other: those its composition gave it, which its restart
// has again, and those it lends a task it creates, which come back at that task's end. Each other
// task calls main once its pin is muxed and lives until main answers, so main's refusals are asked
// while the pin's holder lives.

#include <kickos/chip_limits.h>
#include <kickos/kos.h>
#include <kickos/sys.h>
#include <kickos/sys/errno.h>

#include <kickos/apps/arm_count.h>
#include <kickos/apps/peer_run.h>

namespace
{
    constexpr std::chrono::seconds BOUND{5};

    kickos::apps::ArmCount harness("pinown");

    // The next holder's answer to the mux of its own pin, KOS_EIO where none called, and the
    // reply that lets it end.
    int next_holder(kos_cap_t turn, kos_cap_t* reply)
    {
        int rc = KOS_EIO;
        struct kos_reply_recv_opts opts;
        kos_reply_recv_opts_init(&opts, turn, 0u, kos::after(BOUND));
        int32_t const got = kos_reply_recv(KOS_CAP_NONE, &rc, kos_call_lens_pack(0, sizeof(rc)), &opts);
        *reply = opts.info.reply_cap;
        if (got != static_cast<int32_t>(sizeof(rc)))
        {
            return KOS_EIO;
        }
        return rc;
    }

    void let_end(kos_cap_t reply)
    {
        if (reply != KOS_CAP_NONE)
        {
            (void)kos_reply(reply, nullptr, 0);
        }
    }
}

int main(int, char**)
{
    kos_cap_t const turn = kos_grant_endpoint("/svc/turn");
    kos_cap_t reply = KOS_CAP_NONE;
    harness.check(next_holder(turn, &reply) == 0, "a task the init started muxes its pin");
    harness.check(kos_pinmux_set(KICKOS_PIN_GPIO0, 0u) == -KOS_EACCES, "another live task's pin is refused");
    harness.check(kos_pinmux_set(KICKOS_PIN_GPIO1, 0u) == 0, "a task muxes the pin it holds");
    harness.check(kos_pinmux_set(KICKOS_PIN_GPIO2, 0u) == -KOS_EACCES, "a pin no task holds is refused");
    harness.check(kos_pinmux_set(KICKOS_CHIP_PIN_COUNT, 0u) == -KOS_EINVAL,
                  "a number past the chip's pins names none");
    harness.check(kos_pinmux_set(KICKOS_PIN_GPIO1, 1u) == -KOS_EINVAL,
                  "a word the chip does not define is refused on a held pin");
    let_end(reply);

    harness.check(next_holder(turn, &reply) == 0, "the task started again muxes its pin again");
    let_end(reply);

    kos_program_t prog = KOS_CAP_NONE;
    kos_cap_t loan = KOS_CAP_NONE;
    harness.check(kos_program_find("pinown_holder", &prog) == 0 and kos_endpoint_create(&loan) == 0,
                  "the borrower's program and its endpoint");
    char const* argv[] = {"borrower", nullptr};
    uint16_t pins[] = {KICKOS_PIN_GPIO2};
    kos_cap_grant caps[] = {{loan, KOS_CAP_SIGNAL}};
    kos_task_params p = {};
    p.argv = argv;
    p.instance = "borrower";
    p.caps = caps;
    p.cap_count = 1;
    p.pins = pins;
    p.pin_count = 1;
    kos_task_t borrower = KOS_TASK_NONE;
    harness.check(kos_task_create(prog, &p, &borrower) == -KOS_EACCES, "a pin the creator does not hold is not lent");
    pins[0] = KICKOS_PIN_GPIO1;
    harness.check(kos_task_create(prog, &p, &borrower) == 0, "a held pin is lent");
    harness.check(next_holder(loan, &reply) == 0, "the borrower muxes it");
    harness.check(kos_pinmux_set(KICKOS_PIN_GPIO1, 0u) == -KOS_EACCES, "its lender is refused it meanwhile");
    let_end(reply);
    int status = -1;
    harness.check(kickos::apps::wait_dead(borrower, &status, BOUND) == 0
                      and kos_pinmux_set(KICKOS_PIN_GPIO1, 0u) == 0,
                  "the pin is its lender's again once the borrower is dead");
    return harness.verdict();
}
