// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The process entry. KICKOS_SIM_INSTANCES in the environment asks for several boards: each runs in
// a process of its own, forked here before anything starts, and this one waits for them all.

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <unistd.h>

extern "C" void arch_init(void);
extern "C" void arch_sim_board(int index);

namespace kickos
{
    int kmain(int argc, char** argv);
}

// The windows a hosted image has none of, stated empty: kmain and domain.cc reference these
// bounds strongly, so absent is a link error. Labels, so each pair is start == end at a real
// address.
asm(".pushsection .kickos_link_bounds,\"a\"\n"
    ".globl __kickos_code_start\n"
    ".globl __kickos_code_end\n"
    ".globl __kickos_appdata_start\n"
    ".globl __kickos_appdata_end\n"
    ".globl _kickos_heap_start\n"
    ".globl _kickos_heap_limit\n"
    "__kickos_code_start:\n"
    "__kickos_code_end:\n"
    "__kickos_appdata_start:\n"
    "__kickos_appdata_end:\n"
    "_kickos_heap_start:\n"
    "_kickos_heap_limit:\n"
    ".popsection\n");

namespace
{
    // One entry per board, its process, 0 for one that ended.
    pid_t* g_boards = nullptr;
    int g_count = 0;
    // What this process was started with, given back once its handlers are in place.
    sigset_t g_mask;

    // Async-signal-safe: a signal that ends the run ends every board, each as it ends alone.
    void forward(int signo)
    {
        int const kept = errno;
        for (int i = 0; i < g_count; i++)
        {
            if (g_boards[i] > 0)
            {
                (void)kill(g_boards[i], signo);
            }
        }
        errno = kept;
    }

    // How many boards the environment asks for: 1 where it asks nothing, 0 where it asks no count.
    int board_count()
    {
        char const* const spec = getenv("KICKOS_SIM_INSTANCES");
        if (spec == nullptr)
        {
            return 1;
        }
        char* end = nullptr;
        errno = 0;
        long const n = strtol(spec, &end, 10);
        if (end == spec or *end != '\0' or errno != 0 or n < 1 or n > 0x7FFFFFFFl)
        {
            fprintf(stderr, "[KickOS] KICKOS_SIM_INSTANCES='%s' is no count of boards\n", spec);
            return 0;
        }
        return static_cast<int>(n);
    }

    // The status of the run is the first failing board's, in the order of their numbers.
    int wait_boards()
    {
        int failed = -1;
        int status = 0;
        while (true)
        {
            int how = 0;
            pid_t const pid = waitpid(-1, &how, 0);
            if (pid < 0 and errno == EINTR)
            {
                continue;
            }
            if (pid < 0)
            {
                return status;
            }
            int board = 0;
            while (board < g_count and g_boards[board] != pid)
            {
                board++;
            }
            if (board == g_count)
            {
                continue;
            }
            g_boards[board] = 0;
            int its = 0;
            if (WIFSIGNALED(how))
            {
                fprintf(stderr, "[KickOS] board %d: ended by signal %d\n", board, WTERMSIG(how));
                its = 128 + WTERMSIG(how);
            }
            else
            {
                its = WEXITSTATUS(how);
            }
            if (its != 0 and (failed < 0 or board < failed))
            {
                failed = board;
                status = its;
            }
        }
    }

    // In a board's process: its number, with SIGINT and SIGTERM still held. In the first one, below
    // 0 with the run's status in *status.
    int fork_boards(int count, int* status)
    {
        g_boards = static_cast<pid_t*>(calloc(static_cast<size_t>(count), sizeof(pid_t)));
        if (g_boards == nullptr)
        {
            fprintf(stderr, "[KickOS] no memory for %d boards\n", count);
            *status = 1;
            return -1;
        }
        // A launcher that ignores SIGCHLD hands that on, and Linux then keeps no ended board to
        // wait for.
        signal(SIGCHLD, SIG_DFL);
        // Held while the boards start, so that one arriving then reaches every board.
        sigset_t ending;
        sigemptyset(&ending);
        sigaddset(&ending, SIGINT);
        sigaddset(&ending, SIGTERM);
        sigprocmask(SIG_BLOCK, &ending, &g_mask);
        pid_t const parent = getpid();
        bool refused = false;
        for (int i = 0; i < count; i++)
        {
            pid_t const pid = fork();
            if (pid == 0)
            {
                // No board outlives this process, however it ends.
                (void)prctl(PR_SET_PDEATHSIG, SIGKILL);
                if (getppid() != parent)
                {
                    _exit(1);
                }
                free(g_boards);
                return i;
            }
            if (pid < 0)
            {
                fprintf(stderr, "[KickOS] board %d: no process for it (%s)\n", i, strerror(errno));
                refused = true;
                break;
            }
            g_boards[i] = pid;
            g_count = i + 1;
        }
        struct sigaction sa = {};
        sa.sa_handler = forward;
        sigaction(SIGINT, &sa, nullptr);
        sigaction(SIGTERM, &sa, nullptr);
        sigprocmask(SIG_SETMASK, &g_mask, nullptr);
        if (refused)
        {
            forward(SIGKILL);
            while (wait(nullptr) > 0 or errno == EINTR)
            {
            }
            *status = 1;
            return -1;
        }
        *status = wait_boards();
        return -1;
    }
}

int main(int argc, char** argv)
{
    int const count = board_count();
    if (count == 0)
    {
        return 1;
    }
    if (count > 1)
    {
        int status = 0;
        int const board = fork_boards(count, &status);
        if (board < 0)
        {
            return status;
        }
        arch_sim_board(board);
    }
    arch_init();
    if (count > 1)
    {
        sigprocmask(SIG_SETMASK, &g_mask, nullptr);
    }
    return kickos::kmain(argc, argv);
}
