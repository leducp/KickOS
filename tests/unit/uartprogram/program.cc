// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The uart program against a scripted kernel: each wait takes the script's next arrival, and one past the
// script's end ends the run.

#include <gtest/gtest.h>

#include <kickos/driver/uart.h>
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

int uart_main(int argc, char** argv);

namespace
{
    constexpr kos_cap_t SERVED = 0x41;
    constexpr kos_cap_t EVENTS = 0x42;
    constexpr uint32_t LINE = 1u << 1; // the UART is the second thing the program watches
    constexpr uint32_t WRITE = KOS_RIGHT_WRITE;
    constexpr uint32_t READ = KOS_RIGHT_READ;
    constexpr uint32_t CONFIG = KOS_RIGHT_CONFIG;
    constexpr uint32_t ALL = WRITE | READ | CONFIG | KOS_RIGHT_CONTROL;
    constexpr uint32_t OTHER = ALL | (2u << KOS_BADGE_SELECT_BITS); // another client with the same rights
    constexpr size_t QUEUE = 511u; // what the program's transmit queue holds
    constexpr int64_t HOUR_NS = 3600000000000;

    struct Done
    {
    };
    struct Exited
    {
        int status;
    };

    // One return of a wait: a message, the UART's interrupt, both, or neither for a deadline that passed.
    // With the interrupt come the bytes received and the room the transmitter then has.
    struct Arrival
    {
        bool interrupt = false;
        std::string rx = {};
        size_t room = 0u;
        bool message = false;
        std::string bytes = {};
        uint32_t badge = 0u;
        kos_reply_t client = KOS_REPLY_NONE;
        int32_t error = 0; // what the receive answers instead
        // Run as it arrives, to see or change the model.
        std::function<void()> then = {};
    };

    struct Answer
    {
        kos_reply_t client;
        std::string bytes;
        bool alone; // by kos_reply, not with the next receive
    };

    struct Model
    {
        std::deque<Arrival> script;
        std::vector<Answer> answers;
        std::vector<kos_reply_t> gone; // the clients that gave up
        std::string wire;
        std::string rx;
        size_t room = 0u;
        bool tx_armed = false;    // the last write left something
        size_t empty_writes = 0u; // of nothing, which disarm
        uint32_t framing = 0u; // errors the next read clears
        bool shifting = false;
        uint32_t flushes = 0u; // the looks at the shifter
        bool shifts_what_it_takes = false;
        int64_t now = 1000;
        std::vector<int64_t> untils; // of every wait, -1 for none
        std::vector<uint32_t> masks; // of every receive
        size_t line_waits = 0u;      // waits for the interrupt alone, the poll that arms it apart
        std::vector<uint32_t> asked;     // the baud of every open
        std::vector<std::string> frames; // and its frame, as 8N1
        std::vector<int32_t> rates;  // what the opens answer, 115200 past the last
        bool open = false;
        uint32_t engine_counts = 0u; // enum kos_uart_stat, what the engine measures
        struct kos_event event = {EVENTS, LINE}; // what the open finds
        std::vector<uint32_t> watchers;
        std::vector<uint32_t> told; // the watchers told, by place
        uint16_t flags = 0u;
        int status = -1;
    };
    Model g;
    kos_table_task g_self = {};

    void log_until(kos_monotonic_t until)
    {
        int64_t at = until.ns;
        if (at == kos_monotonic_t(KOS_NEVER).ns)
        {
            at = -1;
        }
        g.untils.push_back(at);
    }

    void pass(kos_monotonic_t until)
    {
        if (until.ns == kos_monotonic_t(KOS_NEVER).ns)
        {
            g.now += HOUR_NS;
            return;
        }
        g.now = until.ns;
    }

    void interrupted(Arrival const& a)
    {
        g.rx += a.rx;
        g.room = a.room;
    }

    std::string request(uint8_t op, std::string const& payload = "", uint8_t flags = 0u, uint16_t len = 0xFFFFu,
                        uint32_t baud = 0u, std::string const& frame = "8N1")
    {
        struct kos_uart_req req = {};
        req.op = op;
        req.flags = flags;
        req.len = len;
        if (len == 0xFFFFu)
        {
            req.len = static_cast<uint16_t>(payload.size());
        }
        req.baud = baud;
        req.data_bits = static_cast<uint8_t>(frame[0] - '0');
        req.parity = KOS_UART_PARITY_NONE;
        if (frame[1] == 'E')
        {
            req.parity = KOS_UART_PARITY_EVEN;
        }
        req.stop_bits = static_cast<uint8_t>(frame[2] - '0');
        return std::string(reinterpret_cast<char const*>(&req), sizeof(req)) + payload;
    }

    std::string setting(uint32_t baud, std::string const& frame = "8N1")
    {
        return request(KOS_UART_CONFIGURE, "", 0u, 0u, baud, frame);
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

    Arrival raw(std::string bytes, uint32_t badge = WRITE)
    {
        return call(KOS_REPLY_NONE, std::move(bytes), badge);
    }

    Arrival interrupt(size_t room, std::string rx = "")
    {
        Arrival a;
        a.interrupt = true;
        a.room = room;
        a.rx = std::move(rx);
        return a;
    }

    Arrival failed(int32_t error)
    {
        Arrival a;
        a.error = error;
        return a;
    }

    Arrival both(Arrival message, size_t room, std::string rx)
    {
        message.interrupt = true;
        message.room = room;
        message.rx = std::move(rx);
        return message;
    }

    // A wait nothing ends but its deadline, or an hour where it has none.
    Arrival quiet(std::function<void()> then = {})
    {
        Arrival a;
        a.then = std::move(then);
        return a;
    }

    void run_program(std::vector<char const*> args)
    {
        args.insert(args.begin(), "gps");
        std::vector<char*> argv;
        for (char const* a : args)
        {
            argv.push_back(const_cast<char*>(a));
        }
        argv.push_back(nullptr);
        g_self.flags = g.flags;
        try
        {
            (void)uart_main(static_cast<int>(args.size()), argv.data());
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
        run_program({"/dev/uart1", "/svc/gps"});
        EXPECT_TRUE(g.script.empty()) << "the run stopped short of its script's end";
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

    int32_t rate_of(kos_reply_t client)
    {
        for (Answer const& a : g.answers)
        {
            if (a.client == client)
            {
                EXPECT_EQ(a.bytes.size(), static_cast<size_t>(KOS_ANSWER_DATA));
                return std::max(result_in(a), 0);
            }
        }
        return 0;
    }

    struct kos_uart_stats stats_of(kos_reply_t client)
    {
        struct kos_uart_stats s = {};
        std::string const p = payload_of(client);
        EXPECT_EQ(p.size(), sizeof(s));
        memcpy(&s, p.data(), std::min(p.size(), sizeof(s)));
        return s;
    }
}

extern "C"
{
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

    int kos_find_served(char const* name, kos_cap_t* out)
    {
        EXPECT_STREQ(name, "/svc/gps");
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

    int kos_notify_wait(kos_cap_t notify, uint32_t mask, kos_monotonic_t until, uint32_t*)
    {
        EXPECT_EQ(notify, EVENTS);
        EXPECT_EQ(mask, LINE);
        log_until(until);
        g.line_waits++;
        // What came as a message waits in the endpoint's queue.
        for (size_t i = 0; i < g.script.size(); i++)
        {
            if (g.script[i].message)
            {
                continue;
            }
            Arrival const a = g.script[i];
            g.script.erase(g.script.begin() + static_cast<std::ptrdiff_t>(i));
            if (a.then)
            {
                a.then();
            }
            if (a.interrupt)
            {
                interrupted(a);
                return 0;
            }
            pass(until);
            return -KOS_ETIMEDOUT;
        }
        throw Done{};
    }

    int kos_reply(kos_reply_t client, void const* buf, size_t len)
    {
        if (std::find(g.gone.begin(), g.gone.end(), client) != g.gone.end())
        {
            return -KOS_ESRCH;
        }
        g.answers.push_back({client, std::string(static_cast<char const*>(buf), len), true});
        return 0;
    }

    int kos_reply_recv(kos_reply_t client, void* buf, size_t reply_len, size_t, struct kos_recv* r)
    {
        if (client != KOS_REPLY_NONE)
        {
            g.answers.push_back({client, std::string(static_cast<char const*>(buf), reply_len), false});
        }
        EXPECT_EQ(r->ep, SERVED);
        log_until(r->until);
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
            interrupted(a);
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
        pass(r->until);
        return -KOS_ETIMEDOUT;
    }

    // console_ring.cc's flush names it.
    void kos_sleep_for(kos_duration_t)
    {
        ADD_FAILURE() << "the program slept";
    }

    int64_t kickos_monotonic_now(void)
    {
        return g.now;
    }

    int32_t kos_uart_open(struct kos_uart* u, char const* name, struct kos_uart_config const* cfg)
    {
        EXPECT_STREQ(name, "/dev/uart1");
        g.asked.push_back(cfg->baud);
        char parity = 'N';
        if (cfg->parity == KOS_UART_PARITY_EVEN)
        {
            parity = 'E';
        }
        else if (cfg->parity != KOS_UART_PARITY_NONE)
        {
            parity = 'O';
        }
        g.frames.push_back({static_cast<char>('0' + cfg->data_bits), parity, static_cast<char>('0' + cfg->stop_bits)});
        if (g.open)
        {
            return -KOS_EBUSY;
        }
        int32_t rate = 115200;
        if (not g.rates.empty())
        {
            rate = g.rates.front();
            g.rates.erase(g.rates.begin());
        }
        *u = {};
        if (rate < 0)
        {
            return rate;
        }
        u->stats = cfg->stats;
        u->baud = static_cast<uint32_t>(rate);
        u->event = g.event;
        g.open = true;
        kos_uart_stats_measure(cfg->stats, g.engine_counts);
        return 0;
    }

    int32_t kos_uart_close(struct kos_uart*)
    {
        g.open = false;
        return 0;
    }

    int32_t kos_uart_read(struct kos_uart* u, unsigned char* dst, uint32_t n, kos_monotonic_t until)
    {
        EXPECT_EQ(until.ns, 0) << "the program waits in its receive alone";
        kos_counter_increment(&u->stats->rx_framing, g.framing);
        g.framing = 0u;
        size_t const got = std::min<size_t>(n, g.rx.size());
        memcpy(dst, g.rx.data(), got);
        g.rx.erase(0, got);
        kos_counter_increment(&u->stats->rx_bytes, static_cast<uint32_t>(got));
        if (got == 0u and n != 0u)
        {
            return -KOS_EAGAIN;
        }
        return static_cast<int32_t>(got);
    }

    int32_t kos_uart_write(struct kos_uart*, unsigned char const* src, uint32_t n, kos_monotonic_t until)
    {
        EXPECT_EQ(until.ns, 0) << "the program waits in its receive alone";
        size_t const took = std::min<size_t>(n, g.room);
        g.wire.append(reinterpret_cast<char const*>(src), took);
        g.room -= took;
        g.tx_armed = took < n;
        g.shifting = g.shifting or (g.shifts_what_it_takes and took != 0u);
        if (n == 0u)
        {
            g.empty_writes++;
        }
        return static_cast<int32_t>(took);
    }

    int32_t kos_uart_flush(struct kos_uart*, kos_monotonic_t until)
    {
        EXPECT_EQ(until.ns, kos_monotonic_t(KOS_POLL).ns) << "a wait here holds every client";
        g.flushes++;
        if (g.shifting)
        {
            return -KOS_EAGAIN;
        }
        return 0;
    }
}

namespace
{
    TEST(UartProgram, ASettingItCannotOpenEndsItWithTheErrno)
    {
        alone([] {
            g.rates = {-KOS_ENOENT};
            run({});
            EXPECT_EQ(g.status, KOS_ENOENT);
        });
        alone([] {
            run_program({"/dev/uart1"});
            EXPECT_EQ(g.status, KOS_EINVAL);
            EXPECT_TRUE(g.asked.empty());
        });
    }

    TEST(UartProgram, WhereItDoesNotWatchItsUartItEndsAndServesNothing)
    {
        alone([] {
            g.event = {};
            run({});
            EXPECT_EQ(g.status, KOS_EACCES);
            EXPECT_TRUE(g.masks.empty()) << "it never received";
        });
    }

    TEST(UartProgram, ARefusedReceiveEndsIt)
    {
        for (int32_t error : {KOS_EBADF, KOS_EFAULT, KOS_EINVAL})
        {
            alone([error] {
                run({failed(-error)});
                EXPECT_EQ(g.status, error);
            });
        }
    }

    // The console keeps the rate the kernel left, where it left one; any other UART starts at 115200.
    TEST(UartProgram, OnlyTheConsoleKeepsTheRateInPlace)
    {
        alone([] {
            run({});
            EXPECT_EQ(g.asked, (std::vector<uint32_t>{115200u}));
        });
        alone([] {
            g.flags = KOS_TABLE_TASK_CONSOLE;
            g.rates = {9600};
            run({call(7u, request(KOS_UART_CONFIGURE), WRITE)});
            EXPECT_EQ(g.asked, (std::vector<uint32_t>{0u}));
            EXPECT_EQ(rate_of(7u), 9600);
        });
        alone([] {
            g.flags = KOS_TABLE_TASK_CONSOLE;
            g.rates = {115199};
            run({call(7u, request(KOS_UART_CONFIGURE, "", 0u, 0xFFFFu, 115200u), WRITE)});
            EXPECT_EQ(g.asked, (std::vector<uint32_t>{0u}));
            EXPECT_EQ(rate_of(7u), 115199);
        });
        alone([] {
            g.flags = KOS_TABLE_TASK_CONSOLE;
            g.rates = {-KOS_ENOTSUP, 115384};
            run({});
            EXPECT_EQ(g.asked, (std::vector<uint32_t>{0u, 115200u}));
            EXPECT_EQ(g.status, -1);
        });
    }

    // 115200 names the rate a console adopted only within 3 % of it.
    TEST(UartProgram, AConsoleLeftAtAnotherRateChangesToTheOneAsked)
    {
        for (int32_t left : {9600, 111743, 118657})
        {
            alone([left] {
                g.flags = KOS_TABLE_TASK_CONSOLE;
                g.rates = {left, 115200};
                run({call(1u, setting(115200u), WRITE), call(2u, setting(115200u)), call(3u, setting(115200u), WRITE)});
                EXPECT_EQ(status_of(1u), -KOS_EACCES) << left;
                EXPECT_EQ(rate_of(2u), 115200) << left;
                EXPECT_EQ(rate_of(3u), 115200) << left;
                EXPECT_EQ(g.asked, (std::vector<uint32_t>{0u, 115200u})) << left;
            });
        }
        for (int32_t left : {111744, 118656})
        {
            alone([left] {
                g.flags = KOS_TABLE_TASK_CONSOLE;
                g.rates = {left};
                run({call(1u, setting(115200u), WRITE)});
                EXPECT_EQ(rate_of(1u), left);
                EXPECT_EQ(g.asked, (std::vector<uint32_t>{0u}));
            });
        }
    }

    // The call overwrites the mask, so each one sets it again.
    TEST(UartProgram, EveryReceiveAcceptsTheInterrupt)
    {
        alone([] {
            run({interrupt(8u, "a"), call(7u, request(KOS_UART_STATS)), interrupt(8u, "b")});
            ASSERT_EQ(g.masks.size(), 4u);
            for (uint32_t mask : g.masks)
            {
                EXPECT_EQ(mask, LINE) << "a wide mask takes the wake of another driver of the task";
            }
        });
    }

    TEST(UartProgram, AnInterruptThatComesWithARequestIsServed)
    {
        alone([] {
            run({both(call(7u, request(KOS_UART_READ, "", 0u, 16u)), 0u, "gps")});
            uint16_t len = 0u;
            EXPECT_EQ(status_of(7u, &len), 0);
            EXPECT_EQ(len, 3u);
            EXPECT_EQ(payload_of(7u), "gps");
        });
    }

    TEST(UartProgram, AReaderThatGaveUpLeavesTheBytesToTheNextOne)
    {
        alone([] {
            g.gone = {7u};
            run({interrupt(0u, "gps"), call(7u, request(KOS_UART_READ, "", 0u, 2u)),
                 call(8u, request(KOS_UART_READ, "", 0u, 2u)), call(9u, request(KOS_UART_READ, "", 0u, 2u)),
                 call(10u, request(KOS_UART_READ, "", 0u, 2u))});
            EXPECT_EQ(payload_of(8u), "gp");
            EXPECT_EQ(payload_of(9u), "s");
            EXPECT_EQ(payload_of(10u), "");
        });
    }

    TEST(UartProgram, ALongReadIsCutToWhatAReplyCarries)
    {
        alone([] {
            std::deque<Arrival> script;
            for (int i = 0; i < 4; i++)
            {
                script.push_back(interrupt(0u, std::string(63u, static_cast<char>('a' + i))));
            }
            script.push_back(call(7u, request(KOS_UART_READ, "", 0u, 0xFFF0u)));
            run(script);
            EXPECT_EQ(payload_of(7u).size(), static_cast<size_t>(KOS_EP_MSG_MAX - KOS_ANSWER_DATA));
        });
    }

    TEST(UartProgram, EachRequestNeedsItsRight)
    {
        alone([] {
            g.room = 100u;
            run({call(1u, request(KOS_UART_READ), WRITE), call(2u, request(KOS_UART_WRITE, "x"), READ),
                 call(3u, request(KOS_UART_SET_MODE), WRITE | READ), call(4u, request(KOS_UART_DRAIN), READ),
                 call(5u, setting(9600u), WRITE | READ), raw("no", READ)});
            for (kos_reply_t client = 1u; client <= 5u; client++)
            {
                EXPECT_EQ(status_of(client), -KOS_EACCES) << client;
            }
            EXPECT_EQ(g.wire, "");
            EXPECT_EQ(g.asked.size(), 1u);
        });
    }

    TEST(UartProgram, AMalformedRequestIsRefused)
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

    // Each watcher is told what its right lets it know, and room only after a write that was cut short.
    TEST(UartProgram, WatchersAreToldByRight)
    {
        alone([] {
            g.watchers = {READ, WRITE, KOS_BADGE_NONE, READ | WRITE};
            run({interrupt(0u, "a"), quiet([] {
                     EXPECT_EQ(g.told, (std::vector<uint32_t>{0u, 3u}));
                     g.told.clear();
                 }),
                 call(1u, request(KOS_UART_WRITE, std::string(200u, 'x'))), interrupt(200u), quiet([] {
                     EXPECT_TRUE(g.told.empty()) << "told of room nobody waited for";
                 }),
                 call(2u, request(KOS_UART_WRITE, std::string(240u, 'x'))),
                 call(3u, request(KOS_UART_WRITE, std::string(240u, 'x'))),
                 call(4u, request(KOS_UART_WRITE, std::string(240u, 'x'))), interrupt(200u), quiet([] {
                     EXPECT_TRUE(g.told.empty()) << "told of room before half the queue was free";
                 }),
                 interrupt(200u)});
            uint16_t len = 0u;
            EXPECT_EQ(status_of(4u, &len), 0);
            EXPECT_EQ(len, QUEUE - 480u);
            EXPECT_EQ(g.told, (std::vector<uint32_t>{1u, 3u}));
        });
    }

    // A UART that empties a full queue at once raises no interrupt after it.
    TEST(UartProgram, RoomMadeAtOnceIsToldToo)
    {
        alone([] {
            g.watchers = {WRITE};
            Arrival cut = call(3u, request(KOS_UART_WRITE, std::string(240u, 'x')));
            cut.then = [] { g.room = 600u; };
            run({call(1u, request(KOS_UART_WRITE, std::string(240u, 'x'))),
                 call(2u, request(KOS_UART_WRITE, std::string(240u, 'x'))), cut});
            uint16_t len = 0u;
            EXPECT_EQ(status_of(3u, &len), 0);
            EXPECT_EQ(len, QUEUE - 480u);
            EXPECT_EQ(g.told, (std::vector<uint32_t>{0u}));
        });
    }

    // A drain keeps its client, serves the others and answers once the last byte left the shifter.
    TEST(UartProgram, ADrainHoldsNoOtherClient)
    {
        alone([] {
            g.shifting = true;
            run({call(1u, request(KOS_UART_WRITE, "abcdef")), call(2u, request(KOS_UART_DRAIN)),
                 call(3u, request(KOS_UART_STATS)), interrupt(4u), interrupt(4u), quiet([] {
                     EXPECT_EQ(status_of(3u), 0) << "a client waited for another's drain";
                     EXPECT_EQ(status_of(2u), 1) << "answered with bytes in the queue";
                 }),
                 quiet([] {
                     EXPECT_EQ(status_of(2u), 1) << "answered with a byte in the shifter";
                     g.shifting = false;
                 })});
            EXPECT_EQ(g.wire, "abcdef");
            EXPECT_EQ(status_of(2u), 0);
        });
    }

    // Only the shifter's last byte is polled for: with bytes in the queue the next interrupt ends the wait.
    TEST(UartProgram, ADrainPollsForTheShifterAlone)
    {
        alone([] {
            g.shifting = true;
            run({call(1u, request(KOS_UART_WRITE, "abcdef")), call(2u, request(KOS_UART_DRAIN)), interrupt(8u),
                 quiet()});
            ASSERT_EQ(g.untils.size(), 5u);
            EXPECT_EQ(g.untils[0], -1);
            EXPECT_EQ(g.untils[1], -1);
            EXPECT_EQ(g.untils[2], -1);
            EXPECT_EQ(g.untils[3], 1000 + 100000);
        });
    }

    // However slow the line is: the deadline is the client's own.
    TEST(UartProgram, ADrainIsKeptUntilTheBytesHaveLeft)
    {
        alone([] {
            g.shifting = true;
            run({call(1u, request(KOS_UART_WRITE, "abc")), call(2u, request(KOS_UART_DRAIN)), quiet(),
                 interrupt(2u), quiet(), interrupt(1u), quiet([] {
                     EXPECT_EQ(status_of(2u), 1) << "answered with a byte in the shifter";
                     g.shifting = false;
                 })});
            EXPECT_EQ(status_of(2u), 0);
        });
    }

    // Bytes taken after a drain leave after it, so a client that never stops writing cannot hold it.
    TEST(UartProgram, BytesWrittenAfterADrainWaitForItsEnd)
    {
        alone([] {
            g.shifting = true;
            run({call(1u, request(KOS_UART_WRITE, "abc")), call(2u, request(KOS_UART_DRAIN)),
                 call(3u, request(KOS_UART_WRITE, "later")), interrupt(100u), quiet([] {
                     EXPECT_EQ(g.wire, "abc");
                     g.shifting = false;
                 })});
            EXPECT_EQ(status_of(2u), 0);
            EXPECT_EQ(g.wire, "abclater");
        });
    }

    TEST(UartProgram, ADrainOfNothingIsAnsweredAtOnce)
    {
        alone([] {
            run({call(2u, request(KOS_UART_DRAIN)), call(3u, request(KOS_UART_DRAIN, "", KOS_UART_F_NONBLOCK))});
            EXPECT_EQ(status_of(2u), 0);
            EXPECT_EQ(status_of(3u), 0);
        });
        alone([] {
            run({call(1u, request(KOS_UART_WRITE, "abc")), call(3u, request(KOS_UART_DRAIN, "", KOS_UART_F_NONBLOCK))});
            EXPECT_EQ(status_of(3u), -KOS_EAGAIN) << "bytes in the queue";
        });
        alone([] {
            g.shifting = true;
            run({call(3u, request(KOS_UART_DRAIN, "", KOS_UART_F_NONBLOCK))});
            EXPECT_EQ(status_of(3u), -KOS_EAGAIN) << "a byte in the shifter";
        });
    }

    // A client that gave up leaves its drain behind, and nothing says so before the answer.
    TEST(UartProgram, AShifterThatNeverEmptiesIsLookedAtEverMoreRarely)
    {
        alone([] {
            constexpr int64_t SECOND = 1000000000;
            g.shifting = true;
            g.room = 100u;
            std::deque<Arrival> script = {call(1u, request(KOS_UART_WRITE, "a")), call(2u, request(KOS_UART_DRAIN))};
            for (int i = 0; i < 105; i++)
            {
                script.push_back(quiet());
            }
            script.push_back(quiet([] { g.shifting = false; }));
            script.push_back(call(3u, request(KOS_UART_WRITE, "b")));
            script.push_back(call(4u, request(KOS_UART_DRAIN)));
            script.push_back(call(5u, request(KOS_UART_STATS)));
            script.back().then = [] { g.shifting = false; };
            run(script);
            EXPECT_GT(g.now, SECOND) << "a hundred looks last a second";
            EXPECT_EQ(g.untils[2], 1000 + 100000) << "the first comes soon";
            EXPECT_EQ(g.untils[3] - g.untils[2], 200000);
            EXPECT_EQ(g.untils[100] - g.untils[99], 10000000) << "the pace of the later ones";
            EXPECT_EQ(status_of(2u), 0);
        });
        // The next drain starts at the short pace again.
        alone([] {
            g.shifting = true;
            g.room = 100u;
            std::deque<Arrival> script = {call(1u, request(KOS_UART_WRITE, "a")), call(2u, request(KOS_UART_DRAIN))};
            for (int i = 0; i < 20; i++)
            {
                script.push_back(quiet());
            }
            script.push_back(quiet([] { g.shifting = false; }));
            Arrival next = call(4u, request(KOS_UART_DRAIN));
            next.then = [] { g.shifting = true; };
            script.push_back(next);
            script.push_back(quiet());
            run(script);
            EXPECT_EQ(status_of(2u), 0);
            EXPECT_EQ(status_of(4u), 1);
            size_t const last = g.untils.size() - 2u;
            EXPECT_EQ(g.untils[last] - g.untils[last - 2u], 100000) << "from the look that answered the first";
        });
        // So does one that waited behind it, its bytes with it.
        alone([] {
            g.shifts_what_it_takes = true;
            g.room = 100u;
            std::deque<Arrival> script = {call(1u, request(KOS_UART_WRITE, "a")), call(2u, request(KOS_UART_DRAIN)),
                                          call(3u, request(KOS_UART_WRITE, "b")), call(4u, request(KOS_UART_DRAIN))};
            for (int i = 0; i < 20; i++)
            {
                script.push_back(quiet());
            }
            script.push_back(quiet([] { g.shifting = false; }));
            script.push_back(quiet());
            run(script);
            EXPECT_EQ(g.wire, "ab");
            EXPECT_EQ(status_of(2u), 0);
            EXPECT_EQ(status_of(4u), 1);
            size_t const last = g.untils.size() - 1u;
            EXPECT_EQ(g.untils[last] - g.untils[last - 1u], 200000);
            EXPECT_EQ(g.untils[last - 1u] - g.untils[last - 2u], 100000) << "from the look that answered the first";
        });
    }

    TEST(UartProgram, AFifthClientIsNotKept)
    {
        alone([] {
            std::deque<Arrival> script = {call(1u, request(KOS_UART_WRITE, "abc"))};
            for (kos_reply_t client = 10u; client < 15u; client++)
            {
                script.push_back(call(client, request(KOS_UART_DRAIN)));
            }
            script.push_back(call(2u, request(KOS_UART_STATS)));
            script.push_back(quiet([] {
                EXPECT_EQ(status_of(13u), 1);
                EXPECT_EQ(status_of(14u), -KOS_EAGAIN);
                EXPECT_EQ(status_of(2u), 0);
            }));
            script.push_back(interrupt(100u));
            run(script);
        });
    }

    TEST(UartProgram, AnotherSettingWaitsForWhatWasQueued)
    {
        alone([] {
            g.rates = {115200, 9615};
            run({interrupt(0u, "old"), call(1u, request(KOS_UART_WRITE, "abc")),
                 call(2u, setting(9600u)), call(3u, request(KOS_UART_WRITE, "new")),
                 quiet(), quiet([] {
                     EXPECT_EQ(g.asked.size(), 1u) << "opened again with bytes to send at the old rate";
                     EXPECT_EQ(status_of(2u), 1);
                 }),
                 interrupt(3u)});
            EXPECT_EQ(rate_of(2u), 9615);
            EXPECT_EQ(g.asked.size(), 2u);
        });
        alone([] {
            g.rates = {115200, 9615};
            run({interrupt(0u, "old"), call(1u, request(KOS_UART_WRITE, "abc")),
                 call(2u, setting(9600u)), interrupt(100u),
                 call(3u, request(KOS_UART_READ, "", 0u, 8u)),
                 call(4u, setting(9615u), WRITE)});
            EXPECT_EQ(g.asked, (std::vector<uint32_t>{115200u, 9600u}));
            EXPECT_EQ(rate_of(2u), 9615);
            EXPECT_EQ(payload_of(3u), "") << "bytes from before the new setting";
            EXPECT_EQ(rate_of(4u), 9615) << "the rate in place needs no right";
        });
    }

    TEST(UartProgram, AChangeOfSettingClosesBeforeItOpens)
    {
        alone([] {
            g.rates = {115200, 9615};
            run({call(1u, setting(9600u))});
            EXPECT_EQ(g.status, -1);
            EXPECT_EQ(rate_of(1u), 9615);
        });
    }

    TEST(UartProgram, AChangeWhoseClientGaveUpIsStillMade)
    {
        alone([] {
            g.gone = {2u};
            g.rates = {115200, 9615};
            run({call(1u, request(KOS_UART_WRITE, "abc")), call(2u, setting(9600u)), interrupt(100u),
                 call(3u, setting(0u), WRITE)});
            EXPECT_EQ(status_of(2u), 1);
            EXPECT_EQ(g.asked, (std::vector<uint32_t>{115200u, 9600u}));
            EXPECT_EQ(rate_of(3u), 9615);
        });
    }

    TEST(UartProgram, TheSettingInPlaceIsAnsweredWhateverWaits)
    {
        alone([] {
            g.rates = {115200, 9615};
            run({call(1u, request(KOS_UART_WRITE, "abc")), call(2u, setting(9600u)), call(3u, setting(0u), WRITE),
                 call(4u, setting(115200u), OTHER), call(5u, setting(9600u), WRITE), quiet([] {
                     EXPECT_EQ(rate_of(3u), 115200);
                     EXPECT_EQ(rate_of(4u), 115200);
                     EXPECT_EQ(status_of(5u), -KOS_EACCES) << "the change of another is not its own";
                     EXPECT_EQ(status_of(2u), 1);
                 }),
                 interrupt(100u), call(6u, setting(0u), WRITE)});
            EXPECT_EQ(g.asked, (std::vector<uint32_t>{115200u, 9600u}));
            EXPECT_EQ(rate_of(2u), 9615);
            EXPECT_EQ(rate_of(6u), 9615);
        });
    }

    TEST(UartProgram, TheChangesOfTwoClientsKeepTheirOrder)
    {
        alone([] {
            g.rates = {115200, 9615, 19230};
            run({call(1u, request(KOS_UART_WRITE, "abc")), call(2u, setting(9600u)),
                 call(3u, request(KOS_UART_WRITE, "slow")), call(4u, setting(19200u), OTHER), interrupt(3u),
                 interrupt(100u)});
            EXPECT_EQ(g.asked, (std::vector<uint32_t>{115200u, 9600u, 19200u}));
            EXPECT_EQ(rate_of(2u), 9615);
            EXPECT_EQ(rate_of(4u), 19230);
            EXPECT_EQ(g.wire, "abcslow");
        });
    }

    TEST(UartProgram, AClientsNewerSettingWithdrawsTheChangeItHasWaiting)
    {
        alone([] {
            g.rates = {115200, 4808};
            run({call(1u, request(KOS_UART_WRITE, "abc")), call(2u, setting(9600u)), call(3u, setting(4800u)),
                 quiet([] {
                     EXPECT_EQ(status_of(2u), -KOS_ECANCELED);
                     EXPECT_EQ(status_of(3u), 1);
                 }),
                 interrupt(100u)});
            EXPECT_EQ(g.asked, (std::vector<uint32_t>{115200u, 4800u}));
            EXPECT_EQ(rate_of(3u), 4808);
        });
        for (uint32_t baud : {0u, 115200u})
        {
            // It gave up on the change and wants the old setting: what it wrote since leaves at once.
            alone([baud] {
                g.gone = {2u};
                g.shifting = true;
                run({call(1u, request(KOS_UART_WRITE, "abc")), call(2u, setting(9600u)),
                     call(3u, request(KOS_UART_WRITE, "new")), interrupt(100u), quiet([] { EXPECT_EQ(g.wire, "abc"); }),
                     call(4u, setting(baud)), quiet([] { EXPECT_EQ(g.wire, "abcnew"); }),
                     quiet([] { g.shifting = false; })});
                EXPECT_EQ(rate_of(4u), 115200);
                EXPECT_EQ(g.asked, (std::vector<uint32_t>{115200u})) << "the abandoned change came later";
            });
        }
        // From between others that wait, which keep their places.
        alone([] {
            g.rates = {115200, 19230, 4808};
            run({call(1u, request(KOS_UART_WRITE, "abc")), call(2u, request(KOS_UART_DRAIN)), call(3u, setting(9600u)),
                 call(4u, setting(19200u), OTHER), call(5u, request(KOS_UART_DRAIN)), call(6u, setting(4800u)),
                 quiet([] {
                     EXPECT_EQ(status_of(3u), -KOS_ECANCELED);
                     EXPECT_EQ(status_of(6u), 1) << "the place it left is free";
                 }),
                 interrupt(100u)});
            EXPECT_EQ(g.asked, (std::vector<uint32_t>{115200u, 19200u, 4800u}));
            EXPECT_EQ(status_of(2u), 0);
            EXPECT_EQ(rate_of(4u), 19230);
            EXPECT_EQ(status_of(5u), 0);
            EXPECT_EQ(rate_of(6u), 4808);
        });
    }

    TEST(UartProgram, ARefusedSettingWithdrawsNothing)
    {
        alone([] {
            g.rates = {115200, 9615};
            std::string bad = setting(4800u);
            struct kos_uart_req req;
            memcpy(&req, bad.data(), sizeof(req));
            req.rsv = 1u;
            memcpy(bad.data(), &req, sizeof(req));
            run({call(1u, request(KOS_UART_WRITE, "abc")), call(2u, setting(9600u)), call(3u, bad), interrupt(100u)});
            EXPECT_EQ(status_of(3u), -KOS_EINVAL);
            EXPECT_EQ(rate_of(2u), 9615);
        });
    }

    TEST(UartProgram, ASettingBehindADrain)
    {
        alone([] {
            g.rates = {115200, 9615, 115200};
            run({call(1u, request(KOS_UART_WRITE, "abc")), call(2u, request(KOS_UART_DRAIN)),
                 call(3u, setting(115200u)), quiet([] {
                     EXPECT_EQ(rate_of(3u), 115200) << "the setting in place waited for a drain";
                 })});
            EXPECT_EQ(status_of(2u), 1);
        });
        alone([] {
            g.rates = {115200, 9615, 4808};
            run({call(1u, request(KOS_UART_WRITE, "abc")), call(2u, request(KOS_UART_DRAIN)), call(3u, setting(9600u)),
                 call(4u, request(KOS_UART_WRITE, "slow")), call(5u, setting(4800u), OTHER), interrupt(3u),
                 interrupt(100u)});
            EXPECT_EQ(status_of(2u), 0);
            EXPECT_EQ(g.asked, (std::vector<uint32_t>{115200u, 9600u, 4800u}));
            EXPECT_EQ(rate_of(3u), 9615);
            EXPECT_EQ(rate_of(5u), 4808);
            EXPECT_EQ(g.wire, "abcslow");
        });
    }

    // Baud 0 keeps the rate alone, and a refusal brings the frame back with the rate.
    TEST(UartProgram, TheFrameGoesWithTheSetting)
    {
        alone([] {
            g.rates = {115200, 9615, 9615, -KOS_ENOTSUP, 9615};
            run({call(1u, setting(9600u, "7E2")), call(2u, setting(0u)), call(3u, setting(1u, "7E1"))});
            EXPECT_EQ(g.asked, (std::vector<uint32_t>{115200u, 9600u, 9600u, 1u, 9600u}));
            EXPECT_EQ(g.frames, (std::vector<std::string>{"8N1", "7E2", "8N1", "7E1", "8N1"}));
            EXPECT_EQ(rate_of(2u), 9615);
            EXPECT_EQ(status_of(3u), -KOS_ENOTSUP);
        });
        for (char const* frame : {"7N1", "8E1", "8N2"})
        {
            alone([frame] {
                run({call(1u, setting(0u, frame))});
                EXPECT_EQ(g.frames, (std::vector<std::string>{"8N1", frame})) << "taken for the frame in place";
            });
        }
    }

    TEST(UartProgram, AClientThatGaveUpHoldsNoOther)
    {
        alone([] {
            g.gone = {2u};
            run({call(1u, request(KOS_UART_WRITE, "abc")), call(2u, request(KOS_UART_DRAIN)),
                 call(3u, request(KOS_UART_DRAIN)), interrupt(100u), call(4u, request(KOS_UART_STATS))});
            EXPECT_EQ(status_of(2u), 1);
            EXPECT_EQ(status_of(3u), 0);
            EXPECT_EQ(status_of(4u), 0);
        });
    }

    // A write is what disarms the transmit interrupt, so a pass with nothing to send makes one too.
    TEST(UartProgram, AnIdleTransmitterIsDisarmed)
    {
        alone([] {
            run({call(1u, request(KOS_UART_WRITE, "abc")), interrupt(2u), quiet([] { EXPECT_TRUE(g.tx_armed); }),
                 interrupt(1u), quiet([] {
                     EXPECT_FALSE(g.tx_armed);
                     g.empty_writes = 0u;
                 }),
                 interrupt(0u, "a")});
            EXPECT_FALSE(g.tx_armed);
            EXPECT_EQ(g.empty_writes, 1u);
        });
    }

    TEST(UartProgram, ARefusedSettingLeavesTheOldOneRunning)
    {
        alone([] {
            g.rates = {115200, -KOS_ENOTSUP, 115200};
            run({interrupt(0u, "old"), call(2u, setting(1u)),
                 call(3u, request(KOS_UART_READ, "", 0u, 8u))});
            EXPECT_EQ(status_of(2u), -KOS_ENOTSUP);
            EXPECT_EQ(g.asked, (std::vector<uint32_t>{115200u, 1u, 115200u}));
            EXPECT_EQ(payload_of(3u), "old");
        });
        alone([] {
            g.rates = {115200, -KOS_ENOTSUP, -KOS_EIO};
            run({call(2u, setting(1u))});
            EXPECT_EQ(g.status, KOS_EIO);
        });
    }

    // A raw send past the queue waits for the interrupt with no deadline, and takes no message meanwhile.
    TEST(UartProgram, ARawSendWaitsForRoomWithoutPolling)
    {
        alone([] {
            std::string const line(200u, 'x');
            run({raw(line), raw(line), raw(line), raw("last"), interrupt(0u, "in"), interrupt(64u), interrupt(64u),
                 interrupt(600u)});
            EXPECT_EQ(g.line_waits, 3u);
            for (int64_t until : g.untils)
            {
                EXPECT_EQ(until, -1);
            }
            EXPECT_EQ(g.wire, line + line + line + "last");
        });
    }

    // The bytes before a drain leave, those after it fill the queue, and only its end lets them go.
    TEST(UartProgram, ARawSendThatWaitsHoldsNoDrain)
    {
        alone([] {
            std::string const line(200u, 'x');
            g.shifting = true;
            run({call(1u, request(KOS_UART_WRITE, "abc")), call(2u, request(KOS_UART_DRAIN)), raw(line), raw(line),
                 raw(line), interrupt(700u), quiet([] {
                     EXPECT_EQ(g.wire, "abc");
                     g.shifting = false;
                 })});
            EXPECT_EQ(status_of(2u), 0);
            EXPECT_EQ(g.wire, "abc" + line + line + line);
        });
    }

    TEST(UartProgram, ANonblockingRawSendDropsWhatDoesNotFit)
    {
        alone([] {
            std::string const line(200u, 'x');
            run({call(1u, request(KOS_UART_SET_MODE, "", KOS_UART_F_NONBLOCK)), raw(line), raw(line), raw(line),
                 call(2u, request(KOS_UART_STATS)), call(3u, request(KOS_UART_SET_MODE, "", 0x80u))});
            EXPECT_EQ(g.line_waits, 0u);
            struct kos_uart_stats const s = stats_of(2u);
            EXPECT_EQ(kos_counter_load(&s.tx_bytes), QUEUE);
            EXPECT_EQ(kos_counter_load(&s.tx_dropped), 600u - QUEUE);
            EXPECT_EQ(status_of(3u), -KOS_EINVAL);
        });
    }

    TEST(UartProgram, ANewlineIsExpandedOnTheConsoleAlone)
    {
        for (uint16_t flags : {uint16_t{0u}, static_cast<uint16_t>(KOS_TABLE_TASK_CONSOLE)})
        {
            alone([flags] {
                g.flags = flags;
                g.room = 100u;
                run({raw("a\nb\n"), call(1u, request(KOS_UART_WRITE, "c\n"))});
                std::string want = "a\nb\n";
                if (KICKOS_CONSOLE_CRLF and flags != 0u)
                {
                    want = "a\r\nb\r\n";
                }
                EXPECT_EQ(g.wire, want + "c\n");
            });
        }
    }

    TEST(UartProgram, TheCountersSayWhatWasServed)
    {
        alone([] {
            run({interrupt(0u, std::string(64u, 'a')), interrupt(0u), interrupt(0u, std::string(64u, 'a')),
                 interrupt(0u, std::string(64u, 'a')), interrupt(0u, std::string(64u, 'a')),
                 call(1u, request(KOS_UART_STATS)), call(2u, request(KOS_UART_STATS), WRITE)});
            struct kos_uart_stats const s = stats_of(1u);
            EXPECT_EQ(kos_counter_load(&s.irq_wakes), 5u);
            EXPECT_EQ(kos_counter_load(&s.irq_spurious), 1u);
            EXPECT_EQ(kos_counter_load(&s.rx_bytes), 256u);
            EXPECT_EQ(kos_counter_load(&s.rx_dropped), 1u);
            struct kos_uart_stats const w = stats_of(2u);
            EXPECT_EQ(kos_counter_load(&w.rx_bytes), 0u) << "receive counts told to a writer";
        });
    }

    TEST(UartProgram, WhatIsMeasuredIsTheEnginesCountersAndItsOwn)
    {
        alone([] {
            constexpr uint32_t SENT = KOS_UART_STAT_TX_BYTES | KOS_UART_STAT_TX_DROPPED;
            constexpr uint32_t OWN =
                SENT | KOS_UART_STAT_RX_DROPPED | KOS_UART_STAT_IRQ_WAKES | KOS_UART_STAT_IRQ_SPURIOUS;
            g.engine_counts = KOS_UART_STAT_RX_BYTES | KOS_UART_STAT_RX_FRAMING;
            run({call(1u, request(KOS_UART_STATS)), call(2u, request(KOS_UART_STATS), WRITE)});
            struct kos_uart_stats const s = stats_of(1u);
            EXPECT_EQ(kos_counter_load(&s.measured), OWN | g.engine_counts);
            struct kos_uart_stats const w = stats_of(2u);
            EXPECT_EQ(kos_counter_load(&w.measured), SENT);
        });
    }

    TEST(UartProgram, ASendWithoutTheRightIsDroppedAndNotCounted)
    {
        alone([] {
            g.room = 100u;
            run({raw("no", READ), call(1u, request(KOS_UART_STATS))});
            struct kos_uart_stats const s = stats_of(1u);
            EXPECT_EQ(g.wire, "");
            EXPECT_EQ(kos_counter_load(&s.tx_bytes), 0u);
            EXPECT_EQ(kos_counter_load(&s.tx_dropped), 0u);
        });
    }

    TEST(UartProgram, ASendOfNothingPutsNothingOnTheWire)
    {
        for (uint16_t flags : {uint16_t{0u}, static_cast<uint16_t>(KOS_TABLE_TASK_CONSOLE)})
        {
            alone([flags] {
                g.flags = flags;
                g.room = 100u;
                run({raw(""), call(1u, request(KOS_UART_STATS))});
                EXPECT_EQ(g.wire, "");
                EXPECT_EQ(g.status, -1);
                struct kos_uart_stats const s = stats_of(1u);
                EXPECT_EQ(kos_counter_load(&s.tx_bytes), 0u);
            });
        }
    }

    // On a UART whose errors have a line of their own.
    TEST(UartProgram, AWakeThatOnlyClearsAReceiveErrorIsNotSpurious)
    {
        alone([] {
            run({quiet([] { g.framing = 1u; }), interrupt(0u), call(1u, request(KOS_UART_STATS))});
            struct kos_uart_stats const s = stats_of(1u);
            EXPECT_EQ(kos_counter_load(&s.irq_wakes), 1u);
            EXPECT_EQ(kos_counter_load(&s.irq_spurious), 0u);
            EXPECT_EQ(kos_counter_load(&s.rx_framing), 1u);
        });
    }
}
