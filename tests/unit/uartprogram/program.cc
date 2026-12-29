// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The uart program against a scripted kernel: each wait takes the script's next arrival, and one past the
// script's end ends the run. The program keeps its state in its globals, so each run is a process of its
// own.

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

#include <sys/wait.h>
#include <unistd.h>

int uart_main(int argc, char** argv);

namespace
{
    constexpr kos_cap_t SERVED = 0x41;
    constexpr kos_cap_t EVENTS = 0x42;
    constexpr uint32_t LINE = 1u;
    constexpr uint32_t WRITE = KOS_RIGHT_WRITE;
    constexpr uint32_t READ = KOS_RIGHT_READ;
    constexpr uint32_t CONFIG = KOS_RIGHT_CONFIG;
    constexpr uint32_t ALL = WRITE | READ | CONFIG | KOS_RIGHT_CONTROL;
    constexpr size_t QUEUE = 511u; // what the program's transmit queue holds
    constexpr int64_t BOUND_NS = 200000000;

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
        std::string wire;
        std::string rx;
        size_t room = 0u;
        bool shifting = false;
        int64_t now = 1000;
        std::vector<int64_t> untils; // of every wait, -1 for none
        std::vector<uint32_t> masks; // of every receive
        size_t line_waits = 0u;      // waits for the interrupt alone, the poll that arms it apart
        bool armed = false;
        std::vector<uint32_t> asked; // the baud of every open
        std::vector<int32_t> rates;  // what the opens answer, 115200 past the last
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

    void interrupted(Arrival const& a)
    {
        g.rx += a.rx;
        g.room = a.room;
    }

    std::string request(uint8_t op, std::string const& payload = "", uint8_t flags = 0u, uint16_t len = 0xFFFFu,
                        uint32_t baud = 0u)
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
        req.data_bits = 8u;
        req.stop_bits = 1u;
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

    Arrival both(Arrival message, size_t room, std::string rx)
    {
        message.interrupt = true;
        message.room = room;
        message.rx = std::move(rx);
        return message;
    }

    // A wait nothing ends but its deadline.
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
    }

    // Runs `body` in a process of its own.
    void alone(std::function<void()> const& body)
    {
        (void)fflush(nullptr);
        pid_t const child = fork();
        ASSERT_GE(child, 0);
        if (child == 0)
        {
            body();
            (void)fflush(nullptr);
            int failed = 0;
            if (testing::Test::HasFailure())
            {
                failed = 1;
            }
            _exit(failed);
        }
        int status = -1;
        ASSERT_EQ(waitpid(child, &status, 0), child);
        ASSERT_TRUE(WIFEXITED(status)) << "the run died: " << status;
        ASSERT_EQ(WEXITSTATUS(status), 0);
    }

    // The status of the one answer `client` got, or 1 where it got none and 2 where it got several.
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
            struct kos_uart_rsp rsp = {};
            EXPECT_GE(a.bytes.size(), sizeof(rsp));
            memcpy(&rsp, a.bytes.data(), sizeof(rsp));
            status = rsp.status;
            if (len != nullptr)
            {
                *len = rsp.len;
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
                return a.bytes.substr(sizeof(struct kos_uart_rsp));
            }
        }
        return "none";
    }

    int32_t rate_of(kos_reply_t client)
    {
        int32_t rate = 0;
        std::string const p = payload_of(client);
        if (p.size() == sizeof(rate))
        {
            memcpy(&rate, p.data(), sizeof(rate));
        }
        return rate;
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
    [[noreturn]] void __wrap_exit(int status)
    {
        throw Exited{status};
    }

    kos_self_t const* kos_self(void)
    {
        return &g_self;
    }

    kos_cap_t kos_grant_endpoint(char const* name)
    {
        EXPECT_STREQ(name, "/svc/gps");
        return SERVED;
    }

    kos_cap_t kos_grant_notify(char const* name)
    {
        EXPECT_STREQ(name, "/init/events");
        return EVENTS;
    }

    kos_cap_t kos_grant_watcher(uint32_t i, uint32_t* badge)
    {
        if (i >= g.watchers.size())
        {
            *badge = KOS_BADGE_NONE;
            return KOS_CAP_NONE;
        }
        *badge = g.watchers[i];
        return static_cast<kos_cap_t>(100u + i);
    }

    int kos_notify_bind(kos_cap_t cap)
    {
        EXPECT_EQ(cap, EVENTS);
        return 0;
    }

    int kos_notify(kos_cap_t cap)
    {
        g.told.push_back(static_cast<uint32_t>(cap) - 100u);
        return 0;
    }

    int kos_notify_wait(uint32_t mask, kos_monotonic_t until, uint32_t*)
    {
        EXPECT_EQ(mask, LINE);
        if (until.ns == kos_monotonic_t(KOS_POLL).ns)
        {
            g.armed = true;
            return -KOS_EAGAIN;
        }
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
            g.now = until.ns;
            return -KOS_ETIMEDOUT;
        }
        throw Done{};
    }

    int kos_reply(kos_reply_t client, void const* buf, size_t len)
    {
        g.answers.push_back({client, std::string(static_cast<char const*>(buf), len), true});
        return 0;
    }

    int kos_reply_recv(kos_reply_t client, void* buf, uintptr_t lens, struct kos_reply_recv_opts* opts)
    {
        if (client != KOS_REPLY_NONE)
        {
            g.answers.push_back({client, std::string(static_cast<char const*>(buf), kos_call_lens_send(lens)), false});
        }
        EXPECT_EQ(opts->ep, SERVED);
        log_until(opts->until);
        g.masks.push_back(opts->notify);
        opts->notify = 0u;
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
            opts->notify = LINE;
        }
        if (a.message)
        {
            memcpy(buf, a.bytes.data(), a.bytes.size());
            opts->info.reply_to = a.client;
            opts->info.badge = a.badge;
            return static_cast<int>(a.bytes.size());
        }
        if (a.interrupt)
        {
            return -KOS_ENOTIFY;
        }
        g.now = opts->until.ns;
        return -KOS_ETIMEDOUT;
    }

    // console_ring.cc's two-thread flush and push name it.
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
        EXPECT_TRUE(g.armed) << "opened ahead of the wait that forgets an edge";
        g.asked.push_back(cfg->baud);
        int32_t rate = 115200;
        if (not g.rates.empty())
        {
            rate = g.rates.front();
            g.rates.erase(g.rates.begin());
        }
        u->stats = cfg->stats;
        return rate;
    }

    int32_t kos_uart_close(struct kos_uart*)
    {
        return 0;
    }

    int32_t kos_uart_read(struct kos_uart* u, unsigned char* dst, uint32_t n)
    {
        size_t const got = std::min<size_t>(n, g.rx.size());
        memcpy(dst, g.rx.data(), got);
        g.rx.erase(0, got);
        kos_counter_increment(&u->stats->rx_bytes, static_cast<uint32_t>(got));
        return static_cast<int32_t>(got);
    }

    int32_t kos_uart_write(struct kos_uart*, unsigned char const* src, uint32_t n)
    {
        size_t const took = std::min<size_t>(n, g.room);
        g.wire.append(reinterpret_cast<char const*>(src), took);
        g.room -= took;
        return static_cast<int32_t>(took);
    }

    int32_t kos_uart_drained(struct kos_uart*)
    {
        if (g.shifting)
        {
            return -KOS_EBUSY;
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
            g.rates = {-KOS_ENOTSUP, 115384};
            run({});
            EXPECT_EQ(g.asked, (std::vector<uint32_t>{0u, 115200u}));
            EXPECT_EQ(g.status, -1);
        });
    }

    // The call overwrites the mask, so each one sets it again.
    TEST(UartProgram, EveryReceiveAcceptsTheInterrupt)
    {
        alone([] {
            run({interrupt(8u, "a"), call(7u, request(KOS_UART_STATS)), interrupt(8u, "b")});
            EXPECT_EQ(g.masks, (std::vector<uint32_t>(4u, LINE)));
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
            EXPECT_EQ(payload_of(7u).size(), KOS_EP_MSG_MAX - sizeof(struct kos_uart_rsp));
        });
    }

    TEST(UartProgram, EachRequestNeedsItsRight)
    {
        alone([] {
            g.room = 100u;
            run({call(1u, request(KOS_UART_READ), WRITE), call(2u, request(KOS_UART_WRITE, "x"), READ),
                 call(3u, request(KOS_UART_SET_MODE), WRITE | READ), call(4u, request(KOS_UART_DRAIN), READ),
                 call(5u, request(KOS_UART_CONFIGURE, "", 0u, 0u, 9600u), WRITE | READ), raw("no", READ)});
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
            EXPECT_EQ(g.untils[2], 1000 + BOUND_NS);
            EXPECT_EQ(g.untils[3], 1000 + 100000);
        });
    }

    TEST(UartProgram, ADrainAnswersAtItsBound)
    {
        alone([] {
            g.shifting = true;
            run({call(1u, request(KOS_UART_WRITE, "abc")), call(2u, request(KOS_UART_DRAIN)), quiet()});
            EXPECT_EQ(status_of(2u), -KOS_EBUSY);
            EXPECT_EQ(g.now, 1000 + BOUND_NS);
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
            EXPECT_EQ(status_of(3u), -KOS_EBUSY);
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
                 call(2u, request(KOS_UART_CONFIGURE, "", 0u, 0u, 9600u)), call(3u, request(KOS_UART_WRITE, "new")),
                 quiet([] { EXPECT_EQ(g.asked.size(), 1u) << "opened again with bytes to send at the old rate"; }),
                 call(9u, request(KOS_UART_STATS))});
            EXPECT_EQ(status_of(2u), -KOS_EBUSY);
            EXPECT_EQ(g.asked.size(), 1u);
        });
        alone([] {
            g.rates = {115200, 9615};
            run({interrupt(0u, "old"), call(1u, request(KOS_UART_WRITE, "abc")),
                 call(2u, request(KOS_UART_CONFIGURE, "", 0u, 0u, 9600u)), interrupt(100u),
                 call(3u, request(KOS_UART_READ, "", 0u, 8u)),
                 call(4u, request(KOS_UART_CONFIGURE, "", 0u, 0u, 9615u), WRITE)});
            EXPECT_EQ(g.asked, (std::vector<uint32_t>{115200u, 9600u}));
            EXPECT_EQ(rate_of(2u), 9615);
            EXPECT_EQ(payload_of(3u), "") << "bytes from before the new setting";
            EXPECT_EQ(rate_of(4u), 9615) << "the rate in place needs no right";
        });
    }

    TEST(UartProgram, ARefusedSettingLeavesTheOldOneRunning)
    {
        alone([] {
            g.rates = {115200, -KOS_ENOTSUP, 115200};
            run({interrupt(0u, "old"), call(2u, request(KOS_UART_CONFIGURE, "", 0u, 0u, 1u)),
                 call(3u, request(KOS_UART_READ, "", 0u, 8u))});
            EXPECT_EQ(status_of(2u), -KOS_ENOTSUP);
            EXPECT_EQ(g.asked, (std::vector<uint32_t>{115200u, 1u, 115200u}));
            EXPECT_EQ(payload_of(3u), "old");
        });
        alone([] {
            g.rates = {115200, -KOS_ENOTSUP, -KOS_EIO};
            run({call(2u, request(KOS_UART_CONFIGURE, "", 0u, 0u, 1u))});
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
}
