// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The usbcon program against a scripted kernel: each receive takes the script's next arrival, and one past
// the script's end ends the run. The host acts as an arrival comes.

#include "usbcon_engine.h"

#include <gtest/gtest.h>

#include <kickos/driver/line_arm.h>
#include <kickos/sys.h>
#include <kickos/sys/errno.h>
#include <kickos/sys/rights.h>
#include <kickos/sys/table.h>
#include <kickos/sys/uart.h>

#include <algorithm>
#include <cstring>
#include <deque>
#include <functional>
#include <string>
#include <vector>

int usbcon_main(int argc, char** argv);

namespace
{
    namespace usb = kickos::usb;

    constexpr kos_cap_t SERVED = 0x41;
    constexpr kos_cap_t EVENTS = 0x42;
    constexpr uint32_t LINE = 1u << 1; // the controller is the second thing the program watches
    constexpr uint32_t WRITE = KOS_RIGHT_WRITE;
    constexpr uint32_t READ = KOS_RIGHT_READ;
    constexpr uint32_t ALL = WRITE | READ | KOS_RIGHT_CONTROL;
    constexpr size_t QUEUE = 1023u; // what the program's transmit queue holds
    constexpr size_t PACKET = KOS_USB_CDC_BULK_MAX_PACKET;
    constexpr uintptr_t WINDOW = 0x50100000u;

    struct Done
    {
    };
    struct Exited
    {
        int status;
    };

    // One return of the receive: a message, the controller's interrupt, both, or neither for a deadline
    // that passed.
    struct Arrival
    {
        bool interrupt = false;
        bool message = false;
        std::string bytes = {};
        uint32_t badge = 0u;
        kos_reply_t client = KOS_REPLY_NONE;
        int32_t error = 0; // what the receive answers instead
        // Run as it arrives: the host's part.
        std::function<void()> then = {};
    };

    struct Answer
    {
        kos_reply_t client;
        std::string bytes;
    };

    struct Model
    {
        std::deque<Arrival> script;
        std::vector<Answer> answers;
        std::vector<kos_reply_t> gone; // the clients that gave up
        int64_t now = 1000;
        std::vector<int64_t> untils; // of every receive, -1 for none
        std::vector<uint32_t> masks;
        bool armed = false;
        int arming = 0; // what the arming of the line answers
        struct kos_event event = {EVENTS, LINE};
        std::vector<uint32_t> watchers;
        std::vector<uint32_t> told; // the watchers told, by place
        uint16_t flags = 0u;
        int status = -1;
        std::string rows; // the banner's

        // The controller and its host.
        bool held = true;
        int32_t up = 0; // what the bring-up answers
        bool brought_up = false;
        bool attached = false;
        uint32_t events = 0u;
        uint32_t buffers = 0u;
        struct kos_usb_setup setup = {};
        std::deque<std::string> typed;
        std::vector<std::string> armed_in; // every bulk IN packet, in order
        size_t taken = 0u;                 // of them, those the host acknowledged
        std::string wire;                  // and their bytes
    };
    Model g;
    kos_table_task g_self = {};

    // The host's part.
    void configure()
    {
        g.setup = {};
        g.setup.bRequest = KOS_USB_SET_CONFIGURATION;
        g.setup.wValue = 1u;
        g.events |= usb::KOS_USB_EV_SETUP;
    }

    // The packet the controller holds is gone with it.
    void reset()
    {
        g.taken = g.armed_in.size();
        g.events |= usb::KOS_USB_EV_BUS_RESET;
    }

    void take_packet()
    {
        ASSERT_LT(g.taken, g.armed_in.size()) << "no packet for the host to take";
        g.wire += g.armed_in[g.taken];
        g.taken++;
        g.events |= usb::KOS_USB_EV_BUFFER;
        g.buffers |= 1u << (2u * KOS_USB_CDC_EP_DATA);
    }

    void type(std::string const& bytes)
    {
        g.typed.push_back(bytes);
        g.events |= usb::KOS_USB_EV_BUFFER;
        g.buffers |= 1u << (2u * KOS_USB_CDC_EP_DATA + 1u);
    }

    std::string request(uint8_t op, std::string const& payload = "", uint8_t flags = 0u, uint16_t len = 0xFFFFu)
    {
        struct kos_uart_req req = {};
        req.op = op;
        req.flags = flags;
        req.len = len;
        if (len == 0xFFFFu)
        {
            req.len = static_cast<uint16_t>(payload.size());
        }
        return std::string(reinterpret_cast<char const*>(&req), sizeof(req)) + payload;
    }

    Arrival call(kos_reply_t client, std::string bytes, uint32_t badge = ALL)
    {
        Arrival a;
        a.message = true;
        a.bytes = std::move(bytes);
        a.badge = badge;
        a.client = client;
        return a;
    }

    Arrival write(kos_reply_t client, std::string const& payload)
    {
        return call(client, request(KOS_UART_WRITE, payload));
    }

    Arrival raw(std::string bytes, uint32_t badge = WRITE)
    {
        return call(KOS_REPLY_NONE, std::move(bytes), badge);
    }

    Arrival host(std::function<void()> then)
    {
        Arrival a;
        a.interrupt = true;
        a.then = std::move(then);
        return a;
    }

    Arrival failed(int32_t error)
    {
        Arrival a;
        a.error = error;
        return a;
    }

    void run_program(std::vector<char const*> args)
    {
        args.insert(args.begin(), "console");
        std::vector<char*> argv;
        for (char const* a : args)
        {
            argv.push_back(const_cast<char*>(a));
        }
        argv.push_back(nullptr);
        g_self.flags = g.flags;
        try
        {
            (void)usbcon_main(static_cast<int>(args.size()), argv.data());
        }
        catch (Done const&)
        {
        }
        catch (Exited const& e)
        {
            g.status = e.status;
        }
    }

    void run(std::deque<Arrival> script)
    {
        g.script = std::move(script);
        run_program({"/raw/usb1", "/svc/console"});
        EXPECT_TRUE(g.script.empty()) << "the run stopped short of its script's end";
    }

    // The same, from a host that has configured the device.
    void run_configured(std::deque<Arrival> script)
    {
        script.push_front(host(configure));
        run(std::move(script));
    }

    void alone(std::function<void()> const& body)
    {
        g = {};
        body();
    }

    int32_t result_in(Answer const& a)
    {
        int32_t result = 0;
        EXPECT_GE(a.bytes.size(), sizeof(result));
        memcpy(&result, a.bytes.data(), sizeof(result));
        return result;
    }

    // The status of the one answer `client` got, its refusal or 0, or 1 where it got none and 2 where it got several.
    int32_t status_of(kos_reply_t client, uint16_t* len = nullptr)
    {
        int32_t status = 1;
        for (Answer const& a : g.answers)
        {
            if (a.client != client)
            {
                continue;
            }
            if (status != 1)
            {
                return 2;
            }
            int32_t const result = result_in(a);
            status = std::min(result, 0);
            if (len != nullptr)
            {
                *len = static_cast<uint16_t>(std::max(result, 0));
            }
        }
        return status;
    }

    std::string payload_of(kos_reply_t client)
    {
        for (Answer const& a : g.answers)
        {
            if (a.client == client)
            {
                return a.bytes.substr(KOS_ANSWER_DATA);
            }
        }
        return "none";
    }

    struct kos_uart_stats stats_of(kos_reply_t client)
    {
        struct kos_uart_stats s = {};
        std::string const p = payload_of(client);
        EXPECT_EQ(p.size(), sizeof(s));
        memcpy(&s, p.data(), std::min(p.size(), sizeof(s)));
        return s;
    }

    std::string letters(size_t n)
    {
        std::string s(n, '\0');
        for (size_t i = 0u; i < n; i++)
        {
            s[i] = static_cast<char>('a' + i % 26u);
        }
        return s;
    }

    std::string sent()
    {
        std::string s;
        for (std::string const& packet : g.armed_in)
        {
            s += packet;
        }
        return s;
    }
}

// The controller.
namespace kickos::usbcon
{
    int32_t Fake::bring_up(struct kos_window const& window, struct kos_uart_stats* stats)
    {
        EXPECT_EQ(window.address, reinterpret_cast<void*>(WINDOW));
        EXPECT_TRUE(g.armed) << "brought up ahead of the arming that drops an edge";
        uint32_t const every = KOS_UART_STAT_TX_BYTES | KOS_UART_STAT_TX_DROPPED | KOS_UART_STAT_RX_BYTES
                               | KOS_UART_STAT_RX_DROPPED | KOS_UART_STAT_RX_FRAMING | KOS_UART_STAT_IRQ_WAKES
                               | KOS_UART_STAT_IRQ_SPURIOUS;
        EXPECT_EQ(kos_counter_load(&stats->measured), every);
        g.brought_up = true;
        return g.up;
    }

    void Fake::attach()
    {
        g.attached = true;
    }

    uint32_t Fake::take_events()
    {
        uint32_t const e = g.events;
        g.events = 0u;
        return e;
    }

    uint32_t Fake::take_buff_status()
    {
        uint32_t const b = g.buffers;
        g.buffers = 0u;
        return b;
    }

    void Fake::setup_read(struct kos_usb_setup* out)
    {
        *out = g.setup;
    }

    void Fake::ep_in(uint8_t ep, uint8_t const* p, uint32_t n, uint8_t)
    {
        EXPECT_EQ(ep, KOS_USB_CDC_EP_DATA);
        EXPECT_EQ(g.taken, g.armed_in.size()) << "a packet armed over one the controller holds";
        std::string packet;
        if (n != 0u)
        {
            packet.assign(reinterpret_cast<char const*>(p), n);
        }
        g.armed_in.push_back(packet);
    }

    uint32_t Fake::ep_out_read(uint8_t, uint8_t* out, uint32_t max)
    {
        std::string const bytes = g.typed.front();
        g.typed.pop_front();
        EXPECT_LE(bytes.size(), max);
        memcpy(out, bytes.data(), bytes.size());
        return static_cast<uint32_t>(bytes.size());
    }
}

size_t kickos::banner_identity(char* out, size_t cap)
{
    EXPECT_LT(g.rows.size(), cap);
    memcpy(out, g.rows.c_str(), g.rows.size() + 1u);
    return g.rows.size();
}

namespace kickos::driver
{
    int32_t lines_arm(char const* device, struct kos_event const& given, struct kos_event* out)
    {
        EXPECT_STREQ(device, "/raw/usb1");
        EXPECT_EQ(given.bits, 0u);
        *out = g.event;
        g.armed = true;
        return g.arming;
    }
}

extern "C"
{
    int kos_notify_wait(kos_cap_t, uint32_t, kos_monotonic_t, uint32_t*)
    {
        ADD_FAILURE() << "no send waits for a host";
        throw Done();
    }

    [[noreturn]] void kos_thread_exit(int)
    {
        throw Done();
    }

    [[noreturn]] void __wrap_exit(int status)
    {
        throw Exited{status};
    }

    kos_self_t const* kos_self(void)
    {
        return &g_self;
    }

    int kos_find_device(char const* name, struct kos_window* out)
    {
        EXPECT_STREQ(name, "/raw/usb1");
        *out = {};
        if (not g.held)
        {
            return -KOS_ENOENT;
        }
        *out = {reinterpret_cast<void*>(WINDOW), 0x200u, 1u, KOS_WINDOW_DEVICE, 0u};
        return 0;
    }

    int kos_find_served(char const* name, kos_cap_t* out)
    {
        EXPECT_STREQ(name, "/svc/console");
        *out = SERVED;
        return 0;
    }

    int kos_find_watcher(uint32_t i, kos_cap_t* out, uint32_t* badge)
    {
        *out = 0u;
        *badge = KOS_BADGE_NONE;
        if (i >= g.watchers.size())
        {
            return -KOS_ENOENT;
        }
        *out = static_cast<kos_cap_t>(100u + i);
        *badge = g.watchers[i];
        return 0;
    }

    int kos_notify(kos_cap_t cap)
    {
        g.told.push_back(static_cast<uint32_t>(cap) - 100u);
        return 0;
    }

    int kos_reply(kos_reply_t client, void const* buf, size_t len)
    {
        if (std::find(g.gone.begin(), g.gone.end(), client) != g.gone.end())
        {
            return -KOS_ESRCH;
        }
        g.answers.push_back({client, std::string(static_cast<char const*>(buf), len)});
        return 0;
    }

    int kos_reply_recv(kos_reply_t client, void* buf, size_t reply_len, size_t, struct kos_recv* r)
    {
        if (client != KOS_REPLY_NONE)
        {
            g.answers.push_back({client, std::string(static_cast<char const*>(buf), reply_len)});
        }
        EXPECT_EQ(r->ep, SERVED);
        int64_t until = r->until.ns;
        if (until == kos_monotonic_t(KOS_NEVER).ns)
        {
            until = -1;
        }
        g.untils.push_back(until);
        g.masks.push_back(r->event.bits);
        EXPECT_EQ(r->event.notification, EVENTS);
        r->reply_to = KOS_REPLY_NONE;
        r->badge = KOS_BADGE_NONE;
        r->bits = 0u;
        r->len = 0u;
        r->message = 0u;
        if (g.script.empty())
        {
            throw Done{};
        }
        Arrival const a = g.script.front();
        g.script.pop_front();
        if (a.then)
        {
            a.then();
        }
        if (a.interrupt)
        {
            r->bits = LINE;
        }
        if (a.error != 0)
        {
            return a.error;
        }
        if (a.message)
        {
            memcpy(buf, a.bytes.data(), a.bytes.size());
            r->reply_to = a.client;
            r->badge = a.badge;
            r->len = static_cast<uint32_t>(a.bytes.size());
            r->message = 1u;
            return 0;
        }
        if (a.interrupt)
        {
            return 0;
        }
        ADD_FAILURE() << "an arrival that is none";
        return -KOS_ETIMEDOUT;
    }

    int64_t kickos_monotonic_now(void)
    {
        return g.now;
    }
}

namespace
{
    TEST(UsbconProgram, WhatItCannotStartWithEndsItWithTheErrno)
    {
        alone([] {
            run_program({"/raw/usb1"});
            EXPECT_EQ(g.status, KOS_EINVAL);
        });
        alone([] {
            run_program({"/raw/gpio0", "/svc/console"});
            EXPECT_EQ(g.status, KOS_ENOENT) << "a device of the board that is not the controller";
        });
        alone([] {
            g.held = false;
            run({});
            EXPECT_EQ(g.status, KOS_EACCES);
        });
        alone([] {
            g.event = {};
            run({});
            EXPECT_EQ(g.status, KOS_EACCES) << "a controller it does not watch";
            EXPECT_FALSE(g.brought_up);
        });
        alone([] {
            g.up = -KOS_ETIMEDOUT;
            run({});
            EXPECT_EQ(g.status, KOS_ETIMEDOUT);
            EXPECT_FALSE(g.attached);
        });
    }

    TEST(UsbconProgram, ALineItCannotArmEndsItBeforeTheBringUp)
    {
        alone([] {
            g.arming = -KOS_EPERM;
            run({});
            EXPECT_EQ(g.status, KOS_EPERM);
            EXPECT_FALSE(g.brought_up);
        });
    }

    // Its first receive tells the init that it serves, cable or no cable.
    TEST(UsbconProgram, ItServesBeforeAnyHostCame)
    {
        alone([] {
            run({call(1u, request(KOS_UART_STATS))});
            EXPECT_TRUE(g.attached);
            EXPECT_EQ(status_of(1u), 0);
        });
    }

    TEST(UsbconProgram, ARefusedReceiveEndsIt)
    {
        for (int32_t error : {KOS_EBADF, KOS_EFAULT, KOS_EINVAL})
        {
            alone([error] {
                run({failed(-error)});
                EXPECT_EQ(g.status, error);
            });
        }
    }

    TEST(UsbconProgram, AControllerThatCannotGoOnEndsIt)
    {
        alone([] {
            run_configured({host([] { g.events = usb::KOS_USB_EV_FATAL; })});
            EXPECT_EQ(g.status, KOS_EIO);
        });
        alone([] {
            Arrival a = write(1u, "x");
            a.then = [] { g.events = usb::KOS_USB_EV_FATAL; };
            run_configured({a});
            EXPECT_EQ(g.status, KOS_EIO) << "found by the look of a write";
        });
    }

    // The call overwrites the mask, so each one sets it again.
    TEST(UsbconProgram, EveryReceiveAcceptsTheInterrupt)
    {
        alone([] {
            run({host([] { type("a"); }), call(7u, request(KOS_UART_STATS)), host([] { type("b"); })});
            ASSERT_EQ(g.masks.size(), 4u);
            for (uint32_t mask : g.masks)
            {
                EXPECT_EQ(mask, LINE);
            }
        });
    }

    TEST(UsbconProgram, AnInterruptThatComesWithARequestIsServedFirst)
    {
        alone([] {
            Arrival a = call(7u, request(KOS_UART_READ, "", 0u, 16u));
            a.interrupt = true;
            a.then = [] { type("typed"); };
            run_configured({a});
            uint16_t len = 0u;
            EXPECT_EQ(status_of(7u, &len), 0);
            EXPECT_EQ(len, 5u);
            EXPECT_EQ(payload_of(7u), "typed");
        });
    }

    // No interrupt follows from bytes queued on an idle controller.
    TEST(UsbconProgram, AWriteStartsTheTransmissionBeforeItIsAnswered)
    {
        alone([] {
            Arrival after = call(2u, request(KOS_UART_STATS));
            after.then = [] { EXPECT_EQ(sent(), "framed"); };
            run_configured({write(1u, "framed"), after});
            uint16_t len = 0u;
            EXPECT_EQ(status_of(1u, &len), 0);
            EXPECT_EQ(len, 6u);
        });
        alone([] {
            run_configured({raw("raw")});
            EXPECT_EQ(sent(), "raw");
        });
    }

    TEST(UsbconProgram, WhatWasWrittenReachesTheHostInOrder)
    {
        alone([] {
            std::string const s = letters(200u);
            std::deque<Arrival> script = {write(1u, s), write(2u, s)};
            for (int i = 0; i < 13; i++)
            {
                script.push_back(host(take_packet));
            }
            run_configured(script);
            EXPECT_EQ(g.wire, s + s);
        });
    }

    TEST(UsbconProgram, WhatWasWrittenBeforeAHostCameWaitsForIt)
    {
        alone([] {
            run({raw("early"), host([] {
                     EXPECT_EQ(sent(), "");
                     configure();
                 }),
                 host(take_packet)});
            EXPECT_EQ(g.wire, "early");
        });
    }

    // A host that never reads costs a writer its bytes, never its time.
    TEST(UsbconProgram, AWriteNeverWaitsForAHost)
    {
        alone([] {
            std::deque<Arrival> script;
            for (int i = 0; i < 5; i++)
            {
                script.push_back(raw(letters(250u)));
            }
            script.push_back(call(1u, request(KOS_UART_STATS)));
            run(script);
            struct kos_uart_stats const s = stats_of(1u);
            EXPECT_EQ(kos_counter_load(&s.tx_bytes), QUEUE);
            EXPECT_EQ(kos_counter_load(&s.tx_dropped), 5u * 250u - QUEUE);
            for (int64_t until : g.untils)
            {
                EXPECT_EQ(until, -1);
            }
        });
        alone([] {
            uint16_t len = 0u;
            run({write(1u, letters(240u)), write(2u, letters(240u)), write(3u, letters(240u)),
                 write(4u, letters(240u)), write(5u, letters(240u)), write(6u, "x"),
                 call(7u, request(KOS_UART_STATS))});
            EXPECT_EQ(status_of(5u, &len), 0);
            EXPECT_EQ(len, QUEUE - 960u);
            EXPECT_EQ(status_of(6u, &len), 0);
            EXPECT_EQ(len, 0u);
            struct kos_uart_stats const s = stats_of(7u);
            EXPECT_EQ(kos_counter_load(&s.tx_dropped), 0u) << "a framed write tells its client, and loses nothing";
        });
    }

    TEST(UsbconProgram, TheOneModeItHasIsTheOneThatNeverWaits)
    {
        alone([] {
            run({call(1u, request(KOS_UART_SET_MODE, "", 0x80u)), call(2u, request(KOS_UART_SET_MODE)),
                 call(3u, request(KOS_UART_SET_MODE, "", KOS_UART_F_NONBLOCK))});
            EXPECT_EQ(status_of(1u), -KOS_EINVAL);
            EXPECT_EQ(status_of(2u), -KOS_ENOTSUP);
            EXPECT_EQ(status_of(3u), 0);
        });
    }

    TEST(UsbconProgram, ItHasNoRateToSetWhoeverAsks)
    {
        alone([] {
            run({call(1u, request(KOS_UART_CONFIGURE), WRITE), call(2u, request(KOS_UART_CONFIGURE), KOS_RIGHT_CONFIG)});
            EXPECT_EQ(status_of(1u), -KOS_ENOTSUP);
            EXPECT_EQ(status_of(2u), -KOS_ENOTSUP);
        });
    }

    TEST(UsbconProgram, EachRequestNeedsItsRight)
    {
        alone([] {
            run_configured({host([] { type("key"); }), call(1u, request(KOS_UART_READ, "", 0u, 8u), WRITE),
                            call(2u, request(KOS_UART_WRITE, "x"), READ),
                            call(3u, request(KOS_UART_SET_MODE, "", KOS_UART_F_NONBLOCK), WRITE | READ),
                            call(4u, request(KOS_UART_DRAIN), READ), call(5u, request(KOS_UART_STATS), READ),
                            raw("no", READ), call(6u, request(KOS_UART_READ, "", 0u, 8u), READ)});
            for (kos_reply_t client = 1u; client <= 5u; client++)
            {
                EXPECT_EQ(status_of(client), -KOS_EACCES) << client;
            }
            EXPECT_EQ(sent(), "");
            EXPECT_EQ(payload_of(6u), "key") << "a refused read took bytes";
        });
    }

    TEST(UsbconProgram, AMalformedRequestIsRefused)
    {
        alone([] {
            run({call(1u, "short"), call(2u, request(KOS_UART_WRITE, "abc", 0u, 4u)), call(3u, request(200u)),
                 call(4u, request(KOS_UART_READ, "", KOS_UART_F_BLOCK)),
                 call(5u, request(KOS_UART_DRAIN, "", KOS_UART_F_BLOCK))});
            EXPECT_EQ(status_of(1u), -KOS_EINVAL);
            EXPECT_EQ(status_of(2u), -KOS_EINVAL);
            EXPECT_EQ(status_of(3u), -KOS_EINVAL);
            EXPECT_EQ(status_of(4u), -KOS_ENOSYS);
            EXPECT_EQ(status_of(5u), -KOS_EINVAL);
        });
    }

    TEST(UsbconProgram, ALongReadIsCutToWhatAReplyCarries)
    {
        alone([] {
            std::deque<Arrival> script;
            for (int i = 0; i < 10; i++)
            {
                script.push_back(host([] { type(letters(PACKET)); }));
            }
            script.push_back(call(7u, request(KOS_UART_READ, "", 0u, 0xFFF0u)));
            run_configured(script);
            EXPECT_EQ(payload_of(7u).size(), static_cast<size_t>(KOS_EP_MSG_MAX - KOS_ANSWER_DATA));
        });
    }

    // Each watcher is told what its right lets it know, and room only after a write that was cut short.
    TEST(UsbconProgram, WatchersAreToldByRight)
    {
        alone([] {
            g.watchers = {READ, WRITE, KOS_BADGE_NONE, READ | WRITE};
            std::deque<Arrival> script = {host([] { type("a"); }), host([] {
                                              EXPECT_EQ(g.told, (std::vector<uint32_t>{0u, 3u}));
                                              g.told.clear();
                                          }),
                                          write(1u, letters(PACKET)), host(take_packet)};
            // The first packet leaves at once, so 1023 bytes wait behind it, and 16 more packets free half.
            for (kos_reply_t client = 2u; client <= 6u; client++)
            {
                script.push_back(write(client, letters(240u)));
            }
            for (int i = 0; i < 18; i++)
            {
                script.push_back(host([i] {
                    if (i < 16)
                    {
                        EXPECT_TRUE(g.told.empty()) << "told of room nobody could use yet, " << i;
                    }
                    take_packet();
                }));
            }
            run_configured(script);
            uint16_t len = 0u;
            EXPECT_EQ(status_of(6u, &len), 0);
            EXPECT_LT(len, 240u);
            EXPECT_EQ(g.told, (std::vector<uint32_t>{1u, 3u})) << "once";
        });
    }

    // Bytes received as a write is served are told of too: their interrupt finds nothing any more.
    TEST(UsbconProgram, BytesFoundByTheLookOfAWriteAreToldOf)
    {
        alone([] {
            g.watchers = {READ};
            Arrival a = write(1u, "x");
            a.then = [] { type("k"); };
            run_configured({a});
            EXPECT_EQ(g.told, (std::vector<uint32_t>{0u}));
        });
    }

    TEST(UsbconProgram, TheCountersSayWhatHappened)
    {
        alone([] {
            run_configured({host([] { type("abc"); }), host([] {}), call(1u, request(KOS_UART_STATS)),
                            call(2u, request(KOS_UART_STATS), WRITE)});
            struct kos_uart_stats const s = stats_of(1u);
            EXPECT_EQ(kos_counter_load(&s.rx_bytes), 3u);
            EXPECT_EQ(kos_counter_load(&s.irq_wakes), 3u);
            EXPECT_EQ(kos_counter_load(&s.irq_spurious), 1u);
            struct kos_uart_stats const w = stats_of(2u);
            EXPECT_EQ(kos_counter_load(&w.rx_bytes), 0u) << "a writer saw the console's input";
        });
    }

    // A drain keeps its client, serves the others and answers once the host has the last byte.
    TEST(UsbconProgram, ADrainHoldsNoOtherClient)
    {
        alone([] {
            run_configured({write(1u, "abcdef"), call(2u, request(KOS_UART_DRAIN)), call(3u, request(KOS_UART_STATS)),
                            host([] {
                                EXPECT_EQ(status_of(3u), 0) << "a client waited for another's drain";
                                EXPECT_EQ(status_of(2u), 1) << "answered with a packet the host did not take";
                            }),
                            host(take_packet)});
            EXPECT_EQ(status_of(2u), 0);
            ASSERT_EQ(g.untils.size(), 7u);
            EXPECT_EQ(g.untils[2], -1);
            EXPECT_EQ(g.untils[3], -1);
            EXPECT_EQ(g.untils[6], -1);
        });
    }

    // After a full packet the host's read stays open until the zero-length one.
    TEST(UsbconProgram, ADrainWaitsForThePacketThatClosesTheTransfer)
    {
        alone([] {
            run_configured({write(1u, letters(PACKET)), call(2u, request(KOS_UART_DRAIN)), host(take_packet), host([] {
                                EXPECT_EQ(status_of(2u), 1) << "answered with the host's read open";
                                ASSERT_EQ(g.armed_in.size(), 2u);
                                EXPECT_EQ(g.armed_in[1], "");
                                take_packet();
                            })});
            EXPECT_EQ(status_of(2u), 0);
        });
    }

    // The deadline is the client's own: a host that is there and does not read ends no drain, and holds up nobody else.
    TEST(UsbconProgram, ADrainWaitsWithNoDeadlineForAHostThatReads)
    {
        alone([] {
            run_configured({write(1u, "abc"), call(2u, request(KOS_UART_DRAIN)), raw("on"),
                            call(3u, request(KOS_UART_STATS)), host([] {
                                EXPECT_EQ(status_of(2u), 1) << "answered with a packet the host did not take";
                                EXPECT_EQ(status_of(3u), 0);
                                take_packet();
                            })});
            EXPECT_EQ(status_of(2u), 0);
            EXPECT_EQ(g.status, -1);
            for (int64_t const until : g.untils)
            {
                EXPECT_EQ(until, -1);
            }
        });
        // With no host at all too.
        alone([] {
            run({write(1u, "abc"), call(2u, request(KOS_UART_DRAIN)), raw("on")});
            EXPECT_EQ(status_of(2u), 1);
            EXPECT_EQ(g.status, -1);
            for (int64_t const until : g.untils)
            {
                EXPECT_EQ(until, -1);
            }
        });
    }

    // The packet the bus reset took away never arrives.
    TEST(UsbconProgram, ADrainWhoseBytesWereLostSaysSo)
    {
        alone([] {
            run_configured({write(1u, "abc"), call(2u, request(KOS_UART_DRAIN)),
                            call(3u, request(KOS_UART_DRAIN)), host(reset),
                            call(4u, request(KOS_UART_DRAIN))});
            EXPECT_EQ(status_of(2u), -KOS_EIO);
            EXPECT_EQ(status_of(3u), -KOS_EIO);
            EXPECT_EQ(status_of(4u), 0) << "nothing was taken since";
        });
    }

    // Bytes taken after a drain leave after it, so a client that never stops writing cannot hold it.
    TEST(UsbconProgram, BytesWrittenAfterADrainWaitForItsEnd)
    {
        alone([] {
            run_configured({write(1u, "abc"), call(2u, request(KOS_UART_DRAIN)), write(3u, "later"), host([] {
                                EXPECT_EQ(sent(), "abc");
                                take_packet();
                            }),
                            host(take_packet)});
            EXPECT_EQ(status_of(2u), 0);
            EXPECT_EQ(g.wire, "abclater");
        });
        alone([] {
            run_configured({write(1u, "abc"), call(2u, request(KOS_UART_DRAIN)), write(3u, "de"),
                            call(4u, request(KOS_UART_DRAIN)), write(5u, "f"), host(take_packet), host([] {
                                EXPECT_EQ(status_of(2u), 0);
                                EXPECT_EQ(status_of(4u), 1);
                                EXPECT_EQ(sent(), "abcde");
                                take_packet();
                            }),
                            host(take_packet)});
            EXPECT_EQ(status_of(4u), 0);
            EXPECT_EQ(g.wire, "abcdef");
        });
    }

    TEST(UsbconProgram, ADrainOfNothingIsAnsweredAtOnce)
    {
        alone([] {
            run({call(2u, request(KOS_UART_DRAIN)), call(3u, request(KOS_UART_DRAIN, "", KOS_UART_F_NONBLOCK))});
            EXPECT_EQ(status_of(2u), 0);
            EXPECT_EQ(status_of(3u), 0);
        });
        alone([] {
            run_configured({write(1u, "abc"), call(3u, request(KOS_UART_DRAIN, "", KOS_UART_F_NONBLOCK))});
            EXPECT_EQ(status_of(3u), -KOS_EAGAIN) << "the packet is with the controller";
        });
        alone([] {
            run({write(1u, "abc"), call(3u, request(KOS_UART_DRAIN, "", KOS_UART_F_NONBLOCK))});
            EXPECT_EQ(status_of(3u), -KOS_EAGAIN) << "the bytes are in the queue";
        });
    }

    TEST(UsbconProgram, AFifthClientIsNotKept)
    {
        alone([] {
            std::deque<Arrival> script = {write(1u, "abc")};
            for (kos_reply_t client = 10u; client < 15u; client++)
            {
                script.push_back(call(client, request(KOS_UART_DRAIN)));
            }
            script.push_back(host([] {
                EXPECT_EQ(status_of(13u), 1);
                EXPECT_EQ(status_of(14u), -KOS_EAGAIN);
                take_packet();
            }));
            run_configured(script);
            for (kos_reply_t client = 10u; client < 14u; client++)
            {
                EXPECT_EQ(status_of(client), 0) << client;
            }
        });
    }

    TEST(UsbconProgram, ADrainWhoseClientGaveUpHoldsNothing)
    {
        alone([] {
            g.gone = {2u};
            run_configured({write(1u, "abc"), call(2u, request(KOS_UART_DRAIN)), write(3u, "d"), host(take_packet),
                            host(take_packet)});
            EXPECT_EQ(status_of(2u), 1);
            EXPECT_EQ(g.wire, "abcd");
        });
    }

    // Another path's stream may be a protocol of its own.
    TEST(UsbconProgram, OnlyTheConsoleOpensItsStreamWithTheBannersRows)
    {
        alone([] {
            g.flags = KOS_TABLE_TASK_CONSOLE;
            g.rows = "rows";
            run_configured({write(1u, "a"), host(take_packet)});
            EXPECT_EQ(sent(), "rowsa");
        });
        alone([] {
            g.rows = "rows";
            run_configured({write(1u, "a")});
            EXPECT_EQ(sent(), "a");
        });
    }

    // A newline is expanded in a raw send of the console, never in a framed write, nor elsewhere.
    TEST(UsbconProgram, OnlyTheConsoleExpandsANewline)
    {
        std::string expanded = "a\nb";
        if (KICKOS_CONSOLE_CRLF != 0)
        {
            expanded = "a\r\nb";
        }
        alone([&] {
            g.flags = KOS_TABLE_TASK_CONSOLE;
            run_configured({raw("a\nb"), call(1u, request(KOS_UART_STATS))});
            EXPECT_EQ(sent(), expanded);
            struct kos_uart_stats const s = stats_of(1u);
            EXPECT_EQ(kos_counter_load(&s.tx_bytes), expanded.size());
            EXPECT_EQ(kos_counter_load(&s.tx_dropped), 0u);
        });
        alone([] {
            g.flags = KOS_TABLE_TASK_CONSOLE;
            run_configured({write(1u, "a\nb")});
            EXPECT_EQ(sent(), "a\nb");
        });
        alone([] {
            run_configured({raw("a\nb")});
            EXPECT_EQ(sent(), "a\nb");
        });
    }

    // What is counted dropped is what the writer gave, not what the expansion made of it: to the last
    // whole segment of 64 bytes.
    TEST(UsbconProgram, AFullConsoleCountsTheBytesItWasGiven)
    {
        alone([] {
            g.flags = KOS_TABLE_TASK_CONSOLE;
            std::deque<Arrival> script;
            for (int i = 0; i < 10; i++)
            {
                script.push_back(raw(std::string(120u, '\n')));
            }
            script.push_back(call(1u, request(KOS_UART_STATS)));
            run(script);
            size_t taken = QUEUE;
            if (KICKOS_CONSOLE_CRLF != 0)
            {
                taken = 4u * 120u;
            }
            struct kos_uart_stats const s = stats_of(1u);
            EXPECT_EQ(kos_counter_load(&s.tx_dropped), 1200u - taken);
        });
    }
}
