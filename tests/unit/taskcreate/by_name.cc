// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The library's half of a create: the number the kernel is given for a program's name, the bytes
// its argv becomes, and the next instance tried where a refusal is one instance's own.

#include <gtest/gtest.h>

#include <map>
#include <set>
#include <string>
#include <vector>

#include <kickos/arch/arch.h>
#include <kickos/board_config.h>
#include <kickos/sys.h>
#include <kickos/sys/errno.h>
#include <kickos/sys/table.h>

namespace
{
    constexpr char STRINGS[] = "main\0peer\0left\0right\0uart\0con\0inner";
    constexpr uint32_t AT_MAIN = 0;
    constexpr uint32_t AT_PEER = 5;
    constexpr uint32_t AT_LEFT = 10;
    constexpr uint32_t AT_RIGHT = 15;
    constexpr uint32_t AT_UART = 21;
    constexpr uint32_t AT_CON = 26;
    constexpr uint32_t AT_INNER = 30;

    // The last is a driver hosted in main, which no declaration names.
    constexpr uint16_t TASKS = 5;

    // struct kos_table_args, of the task named `left`.
    constexpr char LEFT_ARGS[] = "left\0/dev/uart1\0";
    constexpr uint32_t LEFT_ARGC = 3;
    struct Args
    {
        uintptr_t lens;
        uintptr_t argv[LEFT_ARGC + 1];
        char text[sizeof(LEFT_ARGS)];
    };

    struct Image
    {
        kos_table_header header;
        kos_table_task task[TASKS];
        char strings[sizeof(STRINGS)];
        Args args;
    };

    Image make_image()
    {
        Image m = {};
        m.header.task_count = TASKS;
        uint32_t const names[TASKS] = {AT_MAIN, AT_LEFT, AT_RIGHT, AT_CON, AT_INNER};
        uint32_t const programs[TASKS] = {AT_MAIN, AT_PEER, AT_PEER, AT_UART, AT_UART};
        for (uint16_t i = 0; i < TASKS; i++)
        {
            m.task[i].name = names[i];
            m.task[i].program = programs[i];
        }
        m.task[3].flags = KOS_TABLE_TASK_CONSOLE;
        m.task[4].flags = KOS_TABLE_TASK_HOSTED;
        memcpy(m.strings, STRINGS, sizeof(STRINGS));
        m.task[1].args = offsetof(Image, args);
        size_t const vector = sizeof(m.args.argv);
        m.args.lens = kos_task_args_pack(LEFT_ARGC, static_cast<uint32_t>(vector + sizeof(LEFT_ARGS)));
        m.args.argv[0] = vector;
        m.args.argv[1] = vector + 5u;
        m.args.argv[2] = vector + 16u;
        memcpy(m.args.text, LEFT_ARGS, sizeof(LEFT_ARGS));
        return m;
    }

    Image const g_image = make_image();

    // One create as the kernel is given it.
    struct Create
    {
        uint32_t decl;
        std::vector<std::string> argv;
    };
    std::vector<Create> g_creates;
    std::map<uint32_t, int> g_answers; // by number, 0 where absent
    std::set<uint32_t> g_free;         // refused with nothing of the instance in the way
    int g_undone = 0;                  // the hand-overs taken back
    char* g_grows = nullptr;           // a string another thread writes to once it was measured

    void take(uint32_t decl, uintptr_t args, uint32_t lens)
    {
        uint32_t const argc = lens >> KOS_TASK_ARGC_SHIFT;
        uint32_t const size = lens & 0xFFFFu;
        uintptr_t const* const words = reinterpret_cast<uintptr_t const*>(args);
        Create c{decl, {}};
        size_t end = (argc + 1u) * sizeof(uintptr_t);
        for (uint32_t i = 0; i < argc; i++)
        {
            EXPECT_EQ(words[i], end) << "string " << i << " does not follow the one before it";
            c.argv.push_back(reinterpret_cast<char const*>(args) + words[i]);
            end = end + c.argv.back().size() + 1u;
        }
        EXPECT_EQ(words[argc], 0u);
        EXPECT_EQ(size, end);
        g_creates.push_back(c);
    }
}

extern "C"
{
    kos_table_header const* const kickos_table = &g_image.header;

    int kos_console_publish(kos_cap_t ep)
    {
        EXPECT_EQ(ep, KOS_CAP_NONE);
        g_undone++;
        return 0;
    }

    int kos_watch(enum kos_watch_kind kind, uint32_t events, uintptr_t source, kos_cap_t notify,
                  kos_cap_t* out)
    {
        EXPECT_EQ(kind, KOS_WATCH_INSTANCE);
        EXPECT_EQ(events, static_cast<uint32_t>(KOS_INSTANCE_STARTABLE));
        EXPECT_EQ(notify, KOS_CAP_NONE) << "a watch left armed";
        EXPECT_NE(out, nullptr);
        if (g_free.count(static_cast<uint32_t>(source)) != 0u)
        {
            return -KOS_EALREADY;
        }
        return -KOS_EBADF;
    }

    size_t __real_strlen(char const* s);

    size_t __wrap_strlen(char const* s)
    {
        size_t const n = __real_strlen(s);
        if (s == g_grows)
        {
            g_grows = nullptr;
            const_cast<char*>(s)[n] = 'x';
        }
        return n;
    }

    uintptr_t arch_syscall(uintptr_t nr, uintptr_t a0, uintptr_t a1, uintptr_t a2, uintptr_t a3, uintptr_t a4)
    {
        EXPECT_EQ(nr, static_cast<uintptr_t>(KOS_SYS_TASK_CREATE));
        EXPECT_NE(a1, 0u);
        uint32_t const decl = static_cast<uint32_t>(a0);
        take(decl, a3, static_cast<uint32_t>(a4));
        auto const answer = g_answers.find(decl);
        if (answer != g_answers.end() and answer->second != 0)
        {
            return answer->second;
        }
        *reinterpret_cast<kos_task_t*>(a2) = 100u + decl;
        return 0;
    }
}

namespace
{
    class ByName : public ::testing::Test
    {
      protected:
        void SetUp() override
        {
            g_creates.clear();
            g_answers.clear();
            g_free.clear();
            g_undone = 0;
            g_grows = nullptr;
            params_ = {};
        }

        int create(char const* program, char const* instance)
        {
            params_.instance = instance;
            task_ = 7u;
            return kos_task_create(program, &params_, &task_);
        }

        std::vector<uint32_t> tried() const
        {
            std::vector<uint32_t> out;
            for (Create const& c : g_creates)
            {
                out.push_back(c.decl);
            }
            return out;
        }

        using Numbers = std::vector<uint32_t>;

        kos_task_params params_ = {};
        kos_task_t task_ = KOS_TASK_NONE;
    };

    TEST_F(ByName, a_named_instance_is_its_number_and_its_name_is_its_argv)
    {
        EXPECT_EQ(create("peer", "right"), 0);
        EXPECT_EQ(task_, 102u);
        ASSERT_EQ(g_creates.size(), 1u);
        EXPECT_EQ(g_creates[0].decl, 2u);
        EXPECT_EQ(g_creates[0].argv, std::vector<std::string>{"right"});
        EXPECT_EQ(create("uart", "con"), 0) << "a packaged driver by its driver's name";
        EXPECT_EQ(g_creates[1].decl, 3u);
    }

    TEST_F(ByName, a_name_the_table_does_not_hold_makes_no_call)
    {
        EXPECT_EQ(create("pee", nullptr), -KOS_ENOENT);
        EXPECT_EQ(create("peers", nullptr), -KOS_ENOENT);
        EXPECT_EQ(create("peer", "main"), -KOS_ENOENT) << "another program's task";
        EXPECT_EQ(create("peer", "lef"), -KOS_ENOENT);
        EXPECT_EQ(task_, KOS_TASK_NONE);
        EXPECT_EQ(kos_task_create(nullptr, &params_, &task_), -KOS_EINVAL);
        EXPECT_EQ(kos_task_create("peer", nullptr, &task_), -KOS_EINVAL);
        EXPECT_TRUE(g_creates.empty());
        EXPECT_EQ(kos_instance_find("peer", "right"), 2);
        EXPECT_EQ(kos_instance_find("peer", nullptr), 1);
        EXPECT_EQ(kos_instance_find("peer", "main"), -KOS_ENOENT);
    }

    TEST_F(ByName, argv_goes_as_bytes_up_to_each_bound)
    {
        char const* const three[] = {"a", "", "ccc", nullptr};
        params_.argv = three;
        EXPECT_EQ(create("main", "main"), 0);
        EXPECT_EQ(g_creates.back().argv, (std::vector<std::string>{"a", "", "ccc"}));
        char const* const none[] = {nullptr};
        params_.argv = none;
        EXPECT_EQ(create("main", "main"), 0);
        EXPECT_TRUE(g_creates.back().argv.empty());

        std::string const longest(KICKOS_ARGV_MAX - 1u, 'x');
        char const* one[] = {longest.c_str(), nullptr};
        params_.argv = one;
        EXPECT_EQ(create("main", "main"), 0);
        EXPECT_EQ(g_creates.back().argv[0], longest);
        std::string const past(KICKOS_ARGV_MAX, 'x');
        one[0] = past.c_str();
        size_t const made = g_creates.size();
        EXPECT_EQ(create("main", "main"), -KOS_EINVAL);

        std::vector<char const*> many(KICKOS_MAX_ARGC, "");
        many.push_back(nullptr);
        params_.argv = many.data();
        EXPECT_EQ(create("main", "main"), 0);
        many.insert(many.begin(), "");
        params_.argv = many.data();
        EXPECT_EQ(create("main", "main"), -KOS_EINVAL);
        EXPECT_EQ(g_creates.size(), made + 1u) << "a refused argv reached the kernel";
    }

    TEST_F(ByName, with_no_argv_a_task_takes_the_args_of_its_composition)
    {
        std::vector<std::string> const declared = {"left", "/dev/uart1", ""};
        EXPECT_EQ(create("peer", "left"), 0);
        EXPECT_EQ(g_creates.back().argv, declared);
        EXPECT_EQ(create("peer", "left"), 0);
        EXPECT_EQ(g_creates.back().argv, declared) << "a second start";
        char const* const own[] = {"mine", nullptr};
        params_.argv = own;
        EXPECT_EQ(create("peer", "left"), 0);
        EXPECT_EQ(g_creates.back().argv, std::vector<std::string>{"mine"});
    }

    // Another thread of the caller lengthens a string between its measure and its copy: the bytes
    // the buffer was chosen for are all that is written.
    TEST_F(ByName, a_string_lengthened_since_its_measure_is_refused_within_its_buffer)
    {
        std::vector<char> racing(4096, 'x');
        racing[3] = '\0';
        racing.back() = '\0';
        char const* const argv[] = {racing.data(), nullptr};
        params_.argv = argv;
        g_grows = racing.data();
        EXPECT_EQ(create("main", "main"), -KOS_EINVAL);
        EXPECT_EQ(g_grows, nullptr) << "fixture: the string was never measured";
        EXPECT_TRUE(g_creates.empty());
    }

    TEST_F(ByName, params_the_library_cannot_read_are_refused)
    {
        alignas(kos_task_params) unsigned char raw[sizeof(kos_task_params) + 1] = {};
        kos_task_params const* const odd = reinterpret_cast<kos_task_params const*>(raw + 1);
        EXPECT_EQ(kos_task_create("peer", odd, &task_), -KOS_EINVAL);
        EXPECT_TRUE(g_creates.empty());
        // The kernel refuses this one, so the library must not write through it.
        g_answers[1] = -KOS_EINVAL;
        raw[1] = 0xEE;
        EXPECT_EQ(kos_task_create("peer", &params_, reinterpret_cast<kos_task_t*>(raw + 1)), -KOS_EINVAL);
        EXPECT_EQ(raw[1], 0xEE);
    }

    // A driver hosted in another task has a record under its driver's name, and no declaration.
    TEST_F(ByName, a_hosted_driver_is_no_instance)
    {
        for (int const refusal : {-KOS_EBUSY, -KOS_EAGAIN, -KOS_EPERM})
        {
            SetUp();
            g_answers[3] = refusal;
            g_answers[4] = -KOS_ENOENT;
            EXPECT_EQ(create("uart", nullptr), refusal);
            EXPECT_EQ(tried(), Numbers{3u});
        }
        EXPECT_EQ(create("uart", "inner"), -KOS_ENOENT);
        EXPECT_EQ(kos_instance_find("uart", "inner"), -KOS_ENOENT);
    }

    TEST_F(ByName, with_no_instance_named_the_next_is_tried_past_one_that_is_in_use)
    {
        for (int const refusal : {-KOS_EBUSY, -KOS_EAGAIN, -KOS_EPERM})
        {
            SetUp();
            g_answers[1] = refusal;
            EXPECT_EQ(create("peer", nullptr), 0) << refusal;
            EXPECT_EQ(task_, 102u);
            EXPECT_EQ(tried(), (Numbers{1u, 2u}));
            EXPECT_EQ(g_creates[1].argv, std::vector<std::string>{"right"}) << "its own name, not the first's";
        }
    }

    // A budget, a held window or an authority answers with the codes of an instance in use, which
    // another instance is no answer to.
    TEST_F(ByName, a_refusal_that_is_not_the_instances_own_starts_no_other)
    {
        for (int const refusal : {-KOS_EBUSY, -KOS_EAGAIN, -KOS_EPERM})
        {
            SetUp();
            g_answers[1] = refusal;
            g_free.insert(1u);
            EXPECT_EQ(create("peer", nullptr), refusal);
            EXPECT_EQ(tried(), Numbers{1u});
        }
    }

    // A creator that handed the console over has it back whatever refuses, the library or the
    // kernel, and whatever program it named: its next line would else wait on itself.
    TEST_F(ByName, a_refused_create_gives_the_console_back)
    {
        for (int const refusal : {-KOS_EBUSY, -KOS_EAGAIN, -KOS_ENOMEM, -KOS_EINVAL})
        {
            SetUp();
            g_answers[3] = refusal;
            EXPECT_EQ(create("uart", nullptr), refusal);
            EXPECT_EQ(g_undone, 1) << refusal;
        }
        SetUp();
        EXPECT_EQ(create("uart", nullptr), 0);
        EXPECT_EQ(g_undone, 0) << "a console taken from its driver";
        EXPECT_EQ(create("uart", "snik"), -KOS_ENOENT);
        EXPECT_EQ(g_undone, 1);
        EXPECT_EQ(create("urat", nullptr), -KOS_ENOENT);
        EXPECT_EQ(g_undone, 2);
        EXPECT_EQ(kos_task_create("uart", nullptr, &task_), -KOS_EINVAL);
        EXPECT_EQ(g_undone, 3);
        std::string const past(KICKOS_ARGV_MAX, 'x');
        char const* const argv[] = {past.c_str(), nullptr};
        params_.argv = argv;
        EXPECT_EQ(create("uart", nullptr), -KOS_EINVAL);
        EXPECT_EQ(g_undone, 4);
        params_.argv = nullptr;
        g_answers[1] = -KOS_ENOMEM;
        EXPECT_EQ(create("peer", "left"), -KOS_ENOMEM);
        EXPECT_EQ(g_undone, 5);
    }

    TEST_F(ByName, a_named_instance_is_never_passed)
    {
        g_answers[1] = -KOS_EBUSY;
        EXPECT_EQ(create("peer", "left"), -KOS_EBUSY);
        EXPECT_EQ(tried(), Numbers{1u});
        EXPECT_EQ(task_, KOS_TASK_NONE);
    }

    TEST_F(ByName, a_refusal_of_the_parameters_or_of_a_pool_is_the_answer)
    {
        for (int const refusal : {-KOS_EINVAL, -KOS_ENOMEM, -KOS_EFAULT, -KOS_EACCES})
        {
            SetUp();
            g_answers[1] = refusal;
            EXPECT_EQ(create("peer", nullptr), refusal);
            EXPECT_EQ(tried(), Numbers{1u});
        }
    }

    TEST_F(ByName, with_none_startable_a_retry_answers_then_why_one_not_live_was_refused)
    {
        struct Row
        {
            int first;
            int second;
            int answer;
        };
        Row const rows[] = {
            {-KOS_EBUSY, -KOS_EAGAIN, -KOS_EAGAIN}, {-KOS_EAGAIN, -KOS_EBUSY, -KOS_EAGAIN},
            {-KOS_EPERM, -KOS_EBUSY, -KOS_EPERM},   {-KOS_EBUSY, -KOS_EPERM, -KOS_EPERM},
            {-KOS_EBUSY, -KOS_EBUSY, -KOS_EBUSY},   {-KOS_EPERM, -KOS_EAGAIN, -KOS_EAGAIN},
        };
        for (Row const& row : rows)
        {
            SetUp();
            g_answers[1] = row.first;
            g_answers[2] = row.second;
            EXPECT_EQ(create("peer", nullptr), row.answer) << row.first << " then " << row.second;
            EXPECT_EQ(task_, KOS_TASK_NONE);
        }
    }
}
