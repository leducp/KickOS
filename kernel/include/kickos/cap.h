// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// A task's capabilities reference generational objects with type and rights; every thread of the
// task reaches them under the same handles.
// Resolution checks both capability and object generations.
// Callers hold IrqLock continuously through resolution and object use.
// Exceptions: cap_check_authority needs no lock; cap_teardown requires none held.

#ifndef KICKOS_CAP_H
#define KICKOS_CAP_H

#include <stdint.h>

#include <kickos/config/cap_width.h> // KCAP_CHUNK_TARGET (generated)
#include <kickos/config/system.h>       // KICKOS_MAX_SPAWN_GRANTS
#include <kickos/sys/cap_index.h>       // KICKOS_CAP_FIRST_DYNAMIC, KOS_CAP_AUTHORITY
#include <kickos/sys/cap_rights.h>      // the KOS_CAP_* rights and KOS_AUTH_* bits aliased below
#include <kickos/budget.h>
#include <kickos/held.h>

struct kos_cap_grant; // kickos/sys/abi.h

namespace kickos
{
    struct Thread;   // kickos/thread.h
    struct Task;     // kickos/task.h
    struct Endpoint; // kickos/endpoint.h

    // A cap handle is (gen << KCAP_INDEX_BITS) | index. The split is FIXED fleet-wide and
    // never derived from a table's width, so a per-board RAM decision cannot renumber
    // the ABI. All 32 bits are spent: a live handle may have bit 31 set, so `h < 0` is not
    // an error test on one.
    static constexpr int KCAP_INDEX_BITS = 16;
    static constexpr int KCAP_GEN_BITS = 16;

    static_assert(KCAP_INDEX_BITS + KCAP_GEN_BITS == 32,
                  "the handle word is 32 bits: index and generation must exhaust it");

    static constexpr uint32_t KCAP_INDEX_MASK = (1u << KCAP_INDEX_BITS) - 1u;

    // THE CAPACITY RULE. This one index value is RESERVED and is never seated as a slot, so
    // a table holds at most KCAP_RESERVED_INDEX entries. Every word carrying it as its
    // index is then unmintable, which is what the pseudo-handle below stands on.
    static constexpr uint32_t KCAP_RESERVED_INDEX = KCAP_INDEX_MASK;

    // The widest table any system may seat: CapTable::irq_live counts a table's CAP_IRQ
    // entries in one byte. It is below KCAP_RESERVED_INDEX, so no table seats the reserved index.
    static constexpr uint32_t KCAP_WIDTH_CEILING = UINT8_MAX;
    static_assert(KCAP_WIDTH_CEILING < KCAP_RESERVED_INDEX,
                  "a table of 2^KCAP_INDEX_BITS slots would seat the reserved index and "
                  "mint KOS_CAP_AUTHORITY");

    // The slot of a task's own standard output. cap_table_attach seats its generation at 1 and no
    // own-create ever takes it, which keeps the word 0 unmintable.
    static constexpr uint32_t KCAP_STDOUT_INDEX = 0;
    static_assert(KOS_CAP_STDOUT == ((1u << KCAP_INDEX_BITS) | KCAP_STDOUT_INDEX),
                  "KOS_CAP_STDOUT is the standard output's slot at generation 1");
    static constexpr uint32_t KCAP_INVALID = KOS_CAP_NONE;
    static_assert(KCAP_INVALID == 0u and KCAP_STDOUT_INDEX < KICKOS_CAP_FIRST_DYNAMIC,
                  "the word 0 is the reserved slot 0 at a generation it never has");

    // The authority pseudo-handle must name nothing the codec can mint, or a real cap
    // could be narrowed as if it were the authority word.
    static_assert((KOS_CAP_AUTHORITY & KCAP_INDEX_MASK) == KCAP_RESERVED_INDEX,
                  "KOS_CAP_AUTHORITY must carry the reserved index");

    static constexpr int KCAP_TYPE_BITS = 4;
    static constexpr int KCAP_RIGHTS_BITS = 4;
    static_assert(KCAP_TYPE_BITS + KCAP_RIGHTS_BITS == 8,
                  "the type and the rights must fill exactly one byte");

    enum class CapType : uint8_t
    {
        CAP_EMPTY = 0, // an unused slot: must be 0 so a zeroed TCB is an empty table
        CAP_ENDPOINT, // synchronous IPC endpoint object pool
        CAP_IRQ,      // a tier-1 interrupt-line binding; `obj` names a slot in the
                      // binding pool
        CAP_FRAME,    // a RUN of physical frames; `obj` names a frame-run pool slot, and the
                      // run's physical base is a field of that object, never a number here
        CAP_ASPACE,   // an address space; `obj` names a DOMAIN slot by generational handle
                      // and holds no reference on it (no refcount)
        CAP_NOTIFY,   // a notification object; `obj` names a slot in the notification pool.
                      // CapEntry::badge carries this cap's BADGE (cap_badge_seat below)
        CAP_WATCH,    // a TASK watch (kernel/task/task_watch.cc): `obj` names the notification it
                      // raises, by a counted reference; the badge carries its bit and its
                      // events, `watched` its task, and `obj_gen` holds its links on that
                      // task's list
        CAP_KIND_MAX  // never stored: STAYS LAST, and the assert below reads it
    };
    // Keyed on the sentinel and never on the last kind by name: an assert naming CAP_IRQ
    // passes over every kind added after it.
    static_assert(static_cast<uint8_t>(CapType::CAP_KIND_MAX) <= (1u << KCAP_TYPE_BITS),
                  "a CapType no longer fits the entry's type field");

    // Rights bits enforced at cap_resolve_e ((rights & need) == need); CAP_TRANSFER is
    // enforced at the delegate site instead.
    enum CapRights : uint8_t
    {
        CAP_WAIT = KOS_CAP_WAIT,
        CAP_SIGNAL = KOS_CAP_SIGNAL,
        CAP_TRANSFER = KOS_CAP_TRANSFER,
        CAP_HANDOUT = KOS_CAP_HANDOUT
    };
    // The only place the full set is written. A bitmask has no sentinel, so a right left out
    // of this mask is one the assert below cannot see.
    static constexpr uint8_t CAP_RIGHTS_ALL = CAP_WAIT | CAP_SIGNAL | CAP_TRANSFER | CAP_HANDOUT;
    static_assert(CAP_RIGHTS_ALL < (1u << KCAP_RIGHTS_BITS),
                  "a rights bit no longer fits the entry's rights field");

    // The task's authority word, held in Task::authority.
    enum CapAuthority : uint32_t
    {
        AUTH_MEMORY = KOS_AUTH_MEMORY,
        AUTH_PINS = KOS_AUTH_PINS,
        AUTH_PSTATE = KOS_AUTH_PSTATE,
        AUTH_IRQ = KOS_AUTH_IRQ,
        AUTH_SYSTEM = KOS_AUTH_SYSTEM,
        AUTH_CONSOLE = KOS_AUTH_CONSOLE,
        AUTH_TASKS = KOS_AUTH_TASKS,
        AUTH_BUS_MASTER = KOS_AUTH_BUS_MASTER,
        AUTH_BOOTLOADER = KOS_AUTH_BOOTLOADER,
        AUTH_REALTIME = KOS_AUTH_REALTIME
    };

    // arch_periph_enable carries NO authority bit and must not be given one: it is gated on
    // the caller holding a device window at the place it names (caller_device_window,
    // syscall_mem.cc).

    static constexpr uint32_t CAP_AUTH_ALL = KOS_AUTH_ALL;

    // Carries the object pool's handle codec verbatim (no re-encoding). gen is bumped on
    // close: the use-after-close ABA guard.
    // INVARIANT: a cap names its object ONLY by generational handle, never by a physical
    // address or a region base, and no physaddr is ever stored here or delivered as a
    // badge or payload.
    struct alignas(8) CapEntry
    {
        // A full 32-bit generational handle. A DEAD entry holds the run's free-list links here
        // instead (kcap_free_link below).
        int32_t obj;
        // The whole generation of the object `obj` names, at the install; a pool handle
        // carries its low 16 bits. Read through cap_resolve_e, cap_obj_live or cap_obj. A
        // CAP_WATCH, whose reference pins its object, holds its two list links here instead.
        uint32_t obj_gen;
        uint8_t type : KCAP_TYPE_BITS;
        uint8_t rights : KCAP_RIGHTS_BITS;
        uint8_t watched; // a CAP_WATCH's task, by pool slot, stale on any other kind
        uint16_t gen;    // per-slot cap generation
        // CAP_ENDPOINT's badge, or CAP_NOTIFY's as bit + 1, KCAP_BADGE_NONE unbadged, or a
        // CAP_WATCH's bit and events. Seated by cap_install_at and never inherited.
        uint32_t badge;
    };
    static_assert(sizeof(CapEntry) == KCAP_ENTRY_BYTES,
                  "CapEntry is the size cmake/cap_geometry.cmake prices the slab at");
    static_assert(sizeof(CapEntry) == 16, "CapEntry must stay 16 bytes");
    // The field layout alone gives alignof 4: the alignas is added, not implied. A free chunk's
    // pointer-width link overwrites `obj` and `obj_gen` of its first entry on a 64-bit target.
    static_assert(alignof(CapEntry) == 8, "CapEntry must be 8-aligned, not merely 8 bytes");
    // handle_close and cap_teardown bump this counter UNMASKED, which is correct only while
    // the field width IS the storage width. One bit narrower and the slot mints handles
    // that can never resolve.
    static_assert(KCAP_GEN_BITS == 8 * sizeof(CapEntry::gen),
                  "the cap generation field must be exactly its uint16_t storage width");

    // One badge field for both kinds. A CAP_ENDPOINT's is the 32-bit value its minter chose
    // and every message it sends delivers; a CAP_NOTIFY's is stored as `bit + 1`. Either way the
    // zero a fresh install seats means UNBADGED, so an endpoint badge of 0 cannot be minted.
    static constexpr uint32_t KCAP_BADGE_NONE = 0;
    static constexpr uint32_t KCAP_BADGE_BITS = 32; // one per bit of Notification::pending

    inline void cap_badge_seat(CapEntry* e, uint32_t badge)
    {
        e->badge = badge;
    }
    inline uint32_t cap_badge(CapEntry const& e)
    {
        return e.badge;
    }

    // A task's capability chunks are taken whole when it is created and returned at the end of its
    // capability sweep. cap_install never grows a table: only attach and detach change the chunk
    // list.
    //
    // A task's chunk DIRECTORY lives in the pools' storage, one row per task-pool slot, and its
    // CapTable holds a pointer to its row. The row's length is the system's (cap_dir_length), so
    // no table width is fixed when the kernel is compiled.
    static constexpr uint32_t KCAP_CHUNK_SLOTS = KCAP_CHUNK_TARGET;
    static constexpr uint32_t KCAP_CHUNK_SHIFT = 3;
    static_assert((1u << KCAP_CHUNK_SHIFT) == KCAP_CHUNK_SLOTS,
                  "the segmented index split is a shift and a mask, so the chunk width must "
                  "be exactly 2^KCAP_CHUNK_SHIFT");

    // How many chunks a run of `width` addressable slots reserves. A task addresses exactly
    // `width` slots and cap_install refuses above it, so the last chunk's tail is reserved and
    // unreachable.
    constexpr uint32_t kcap_chunks_for(uint32_t width)
    {
        return (width + KCAP_CHUNK_SLOTS - 1u) >> KCAP_CHUNK_SHIFT;
    }

    // The slots a run of `width` takes from the slab, whole chunks: what CAP_SLOTS charges, and
    // what the composer sums the declared widths at.
    constexpr uint32_t kcap_width_for(uint32_t width)
    {
        return kcap_chunks_for(width) << KCAP_CHUNK_SHIFT;
    }

    static_assert(KCAP_WIDTH_MAX <= KCAP_WIDTH_CEILING and KCAP_WIDTH_MAX % KCAP_CHUNK_SLOTS == 0,
                  "the widest table is whole chunks within the width ceiling");

    // The entry an index of the table names. `index` must already be bound-tested.
    [[gnu::hot]]
    inline CapEntry* cap_slot(CapEntry* const* dir, uint32_t index)
    {
        return dir[index >> KCAP_CHUNK_SHIFT] + (index & (KCAP_CHUNK_SLOTS - 1u));
    }

    // Whether `dir` holds a run. A run is seated whole or not at all, so chunk 0 answers for it.
    inline bool cap_run_held(CapEntry* const* dir)
    {
        return dir[0] != nullptr;
    }

    // The slab's free chunk list: the link lives in the dead chunk itself.
    struct CapChunkList
    {
        static_assert(sizeof(CapEntry) >= sizeof(void*),
                      "a free chunk must be able to hold its own free-list link");

        CapEntry* head;

        static CapEntry** link_of(CapEntry* chunk)
        {
            return reinterpret_cast<CapEntry**>(chunk);
        }

        void push(CapEntry* chunk)
        {
            *link_of(chunk) = head;
            head = chunk;
        }

        // Reserve `chunks` of a run into the `length` entries of `dir`: every chunk or none,
        // and a short list is left exactly as it was. Does NOT zero the chunks: the link it
        // just overwrote is still in entry 0, so the caller must clear them before the run is
        // used as a table.
        //
        // Directory entries at and above what was taken are CLEARED, and a REFUSAL clears the
        // whole directory: an entry left standing makes cap_run_held answer true for a run
        // holding nothing, and the give() that follows injects a foreign chunk into the list.
        [[nodiscard]] bool take(CapEntry** dir, uint32_t chunks, uint32_t length)
        {
            uint32_t taken = 0;
            while (taken < chunks and head != nullptr)
            {
                dir[taken] = head;
                head = *link_of(head);
                taken++;
            }
            if (taken < chunks)
            {
                while (taken > 0)
                {
                    taken--;
                    push(dir[taken]);
                }
            }
            // `taken` is `chunks` on success and 0 on a refusal, so one loop clears the tail
            // of a narrow run and the whole directory of a refused one.
            for (uint32_t i = taken; i < length; i++)
            {
                dir[i] = nullptr;
            }
            return taken == chunks;
        }

        // Return every chunk of the `length` entries of `dir` and clear them. A directory that
        // holds nothing is a no-op, so an unwind path may call it unconditionally.
        void give(CapEntry** dir, uint32_t length)
        {
            for (uint32_t i = 0; i < length; i++)
            {
                if (dir[i] == nullptr)
                {
                    continue;
                }
                push(dir[i]);
                dir[i] = nullptr;
            }
        }
    };

    // "No slot": not an index, and distinct from every index a table the 16-bit codec can
    // address forms.
    static constexpr uint32_t KCAP_NO_SLOT = 0xFFFFFFFFu;

    // Circular doubly linked list of free dynamic slots, stored in unused obj words.
    // The low half stores next and the high half previous, with indices biased
    // by one so zero is the sentinel. Reserved slots never join the list.
    // Release to the tail to delay slot reuse and capability-generation wrap.
    static constexpr uint16_t KCAP_FREE_NONE = 0;
    static_assert(KCAP_WIDTH_CEILING < UINT16_MAX,
                  "a slot index biased by one must fit the uint16_t free-list link halves");

    inline uint16_t kcap_free_ref(uint32_t index)
    {
        return static_cast<uint16_t>(index + 1u);
    }
    inline uint32_t kcap_free_index(uint16_t ref)
    {
        return static_cast<uint32_t>(ref) - 1u;
    }
    inline uint16_t kcap_free_next(CapEntry const* e)
    {
        return static_cast<uint16_t>(static_cast<uint32_t>(e->obj) & 0xFFFFu);
    }
    inline uint16_t kcap_free_prev(CapEntry const* e)
    {
        return static_cast<uint16_t>(static_cast<uint32_t>(e->obj) >> 16);
    }
    inline void kcap_free_link(CapEntry* e, uint16_t prev, uint16_t next)
    {
        e->obj = static_cast<int32_t>((static_cast<uint32_t>(prev) << 16)
                                      | static_cast<uint32_t>(next));
    }
    inline void kcap_free_set_next(CapEntry* e, uint16_t next)
    {
        kcap_free_link(e, kcap_free_prev(e), next);
    }
    inline void kcap_free_set_prev(CapEntry* e, uint16_t prev)
    {
        kcap_free_link(e, prev, kcap_free_next(e));
    }

    // Thread every dynamic slot of a freshly zeroed run onto the list in ascending order and
    // return the head. The ONE writer of the initial order.
    inline uint16_t cap_run_free_build(CapEntry* const* run, uint32_t capacity)
    {
        uint32_t const first = KICKOS_CAP_FIRST_DYNAMIC;
        if (capacity <= first)
        {
            return KCAP_FREE_NONE; // no run, or no dynamic slot in it
        }
        uint32_t const last = capacity - 1u;
        for (uint32_t i = first; i <= last; i++)
        {
            uint32_t prev = i - 1u;
            uint32_t next = i + 1u;
            if (i == first)
            {
                prev = last;
            }
            if (i == last)
            {
                next = first;
            }
            kcap_free_link(cap_slot(run, i), kcap_free_ref(prev), kcap_free_ref(next));
        }
        return kcap_free_ref(first);
    }

    // The head free slot WITHOUT taking it, or KCAP_NO_SLOT when the table is full.
    inline uint32_t cap_run_peek_free(uint16_t head)
    {
        if (head == KCAP_FREE_NONE)
        {
            return KCAP_NO_SLOT;
        }
        return kcap_free_index(head);
    }

    // Take `index` out of the list. An index below the first dynamic one is a no-op: the
    // reserved plane is not in the list. Every other index MUST already be linked.
    inline void cap_run_free_unlink(CapEntry* const* run, uint32_t index, uint16_t* head)
    {
        if (index < KICKOS_CAP_FIRST_DYNAMIC)
        {
            return;
        }
        CapEntry* e = cap_slot(run, index);
        uint16_t const self = kcap_free_ref(index);
        uint16_t const p = kcap_free_prev(e);
        uint16_t const n = kcap_free_next(e);
        if (n == self)
        {
            // A node whose successor is itself is the list's ONLY node, so it is necessarily
            // the head: clearing the head here needs no test of it.
            *head = KCAP_FREE_NONE;
            return;
        }
        kcap_free_set_next(cap_slot(run, kcap_free_index(p)), n);
        kcap_free_set_prev(cap_slot(run, kcap_free_index(n)), p);
        if (*head == self)
        {
            *head = n;
        }
    }

    // Return index to the free-list tail. An index below the first dynamic one is a no-op, as in
    // cap_run_free_unlink.
    // `e` must be this slot's entry; its obj field is overwritten by free-list links.
    inline void cap_run_free_release(CapEntry* const* run, uint32_t index, CapEntry* e,
                                     uint16_t* head)
    {
        if (index < KICKOS_CAP_FIRST_DYNAMIC)
        {
            return;
        }
        uint16_t const self = kcap_free_ref(index);
        if (*head == KCAP_FREE_NONE)
        {
            kcap_free_link(e, self, self);
            *head = self;
            return;
        }
        CapEntry* h = cap_slot(run, kcap_free_index(*head));
        uint16_t const tail = kcap_free_prev(h);
        kcap_free_link(e, tail, *head);
        kcap_free_set_next(cap_slot(run, kcap_free_index(tail)), self);
        kcap_free_set_prev(h, self);
    }

    // A task's capability table (Task::caps). Every member stays zero-initialised, as Task's do.
    struct CapTable
    {
        // The directory row of the task's slot, null until a run is attached.
        CapEntry** chunks = nullptr;
        // Head of the run's free-slot list, a slot index biased by one. KCAP_FREE_NONE is 0, so a
        // table whose list was never threaded refuses every mint.
        uint16_t free_head = KCAP_FREE_NONE;
        // The addressable slots, 0 for no run: every scan is bounded by it.
        uint8_t width = 0;
        // CAP_IRQ entries in the table; the sweep's pre-pass is the only reader and releases
        // nothing at zero.
        uint8_t irq_live = 0;
    };
    static_assert(KCAP_WIDTH_CEILING <= UINT8_MAX,
                  "a table could hold more CAP_IRQ entries than CapTable::irq_live can count, and "
                  "the sweep's pre-pass would skip a release it owes");

    // Task-pool slot `slot`'s directory row, cap_dir_length() entries in the pools' storage.
    CapEntry** cap_directory(int slot);

    // The entries of every directory row: the chunks of the widest table the system seats.
    uint32_t cap_dir_length();

    // Reserve a run of `width` addressable slots, kcap_chunks_for(`width`) chunks, into the
    // directory row `dir`, thread its free list and seat it in `*t`: false leaves `dir` and `*t`
    // empty and the slab untouched. O(the seated width).
    [[nodiscard]] bool cap_table_attach(CapTable* t, CapEntry** dir, uint32_t width);

    // Return `t`'s run to the slab and clear `*t`: a head or a width left behind would name slots
    // of a chunk this call gave away. A table holding no run is a no-op. O(the directory's chunks).
    void cap_table_detach(CapTable* t);

    // Carve the slab and thread the free list. Call once, before any thread exists.
    void cap_slab_init();

    // Forget the standard output's endpoint. It drops the NAME and not its reference, so it is
    // sound ONLY as part of resetting the endpoint pool.
    void cap_console_reset();

    // The one resolve chokepoint: validate a handle in the table of c's task and return the named
    // global object, or nullptr (bad index, empty, stale cap-gen, wrong type, or
    // missing rights). Returns void* (dispatch-on-type over the object pools); the
    // caller casts to the type it asked for. On nullptr, *err is KOS_EBADF (bad index /
    // empty / stale gen / wrong type / stale object) or KOS_EACCES (the cap lacks a
    // required right); 0 on success.
    void* cap_resolve_e(Thread* c, uint32_t cap_handle, CapType want, uint8_t need, int* err);

    // Validate a cap handle and return its table entry (type-agnostic; for delegation
    // and close). nullptr on bad index / empty / stale cap-gen. It tests the entry's own
    // generation alone, so a close can still empty an entry whose object is gone: any other
    // use of the entry goes through cap_obj_live or cap_obj first, or follows a cap_resolve_e
    // of the same handle under the same lock.
    CapEntry* cap_lookup(Thread* c, uint32_t cap_handle);

    // Whether the object an entry names is the one it was installed on: the whole 32-bit
    // generation the install recorded, against the object's own now.
    bool cap_obj_live(CapEntry const& e);

    // The object handle an entry names, or -1, which no pool resolves, where the object it
    // named is gone since the install: every read of `obj` that reaches a pool goes
    // through here, so a stale entry acts on no later occupant of the slot.
    int cap_obj(CapEntry const& e);

    // The whole generation of the object `obj_handle` names, which an install seats in
    // CapEntry::obj_gen. Once that object is gone the answer matches no generation recorded while
    // it lived: the slot's own, which its end moved, or 0 where the kind counts from 1. Every
    // CapType has its source in the per-kind table in cap.cc, which fails the build for a kind
    // without one.
    uint32_t cap_obj_generation(CapType type, int obj_handle);

    // Install a cap naming `obj_handle` into the head free slot of the table of c's task. 0 and the cap
    // handle in *out_cap (cap-gen << KCAP_INDEX_BITS | index), or -KOS_EMFILE with *out_cap left
    // KCAP_INVALID when the table is full.
    //
    // Allocates nothing: a full run refuses rather than reach for a chunk. Does not touch the object
    // refcount, which the caller owns. Indices 0 .. KICKOS_CAP_FIRST_DYNAMIC-1 are the reserved
    // range, which the free list never holds.
    [[nodiscard]] int cap_install(Thread* c, int obj_handle, CapType type, uint8_t rights,
                                  uint32_t* out_cap);

    // cap_install of a badged capability that takes a reference of its own: 0, -KOS_EOVERFLOW at
    // the object's reference ceiling, or -KOS_EMFILE with the reference given back.
    [[nodiscard]] int cap_install_copy(Thread* c, int obj_handle, CapType type, uint8_t rights,
                                       uint32_t badge, uint32_t* out_cap);

    // Whether `index` is a dynamic index of `t` holding no capability.
    bool cap_slot_vacant(CapTable const& t, int index);

    // Install at a specified empty index without changing the refcount, and return the entry.
    // Delegated cap i uses index KICKOS_CAP_FIRST_DYNAMIC + i. Panics in every build on an
    // index cap_slot_vacant refuses, so a caller handed the index tests it first. `obj_handle` must
    // name a live object now: no lookup asks its pool again.
    //
    // `badge` is NOT defaulted, and that is the whole of it: a released entry keeps the badge
    // its last occupant left, so every install site has to say what this one carries.
    // KCAP_BADGE_NONE for every kind but a badged CAP_ENDPOINT or CAP_NOTIFY.
    CapEntry* cap_install_at(CapTable* t, int index, int obj_handle, CapType type, uint8_t rights,
                             uint32_t badge);

    // Empty the live entry `e` at `index` of `t`, stale its handle and settle the IRQ count
    // it held. EVERY path that empties a live entry goes through here. The free-list links
    // overwrite `obj`, so a caller reads what it needs of the entry first.
    void cap_slot_vacate(CapTable* t, uint32_t index, CapEntry* e);

    // Type-agnostic close: bump the slot's cap-gen (stale the handle), empty the entry,
    // then drop one reference to the named object (freeing it at refs -> 0). Returns 0,
    // -KOS_EBADF if the handle does not resolve, or -KOS_EPERM for a reserved index, the
    // kernel's seat. Succeeds while other holders remain open. May switch, as its last act.
    int handle_close(Thread* c, uint32_t cap_handle, Held held);
    // The same of the CAP_WATCH at `index` of `t`'s table, and no switch: a watch readies nobody.
    void cap_watch_drop(Task* t, uint32_t index, Held held);

    // Slots released per IrqLock hold in cap_teardown: the cap on the interrupt-masked window.
    // At or above one chunk every sweep takes exactly one hold and the release-and-resume path
    // becomes dead code no board exercises.
    static constexpr int KCAP_TEARDOWN_CHUNK = 4;
    static_assert(KCAP_TEARDOWN_CHUNK < KCAP_CHUNK_SLOTS,
                  "teardown chunk must not span the narrowest table, or no board ever exercises "
                  "the preemption point");

    // What dying `c` serves and owes, before its TCB is reclaimed: no endpoint names it as server
    // any more, and every caller still waiting for its reply is answered -KOS_EPIPE. `emptied` is
    // the task its exit left without a thread, null where siblings remain: its capabilities are
    // closed first and its table goes back.
    // Caller must not hold IrqLock: teardown releases it between chunks. c->dying must be set,
    // which refuses `c` a new call.
    // Releases every CAP_IRQ before the first gap so peers can reclaim those lines.
    void cap_teardown(Thread* c, Task* emptied);

#if KICKOS_KERNEL_CORES > 1
    // The task record a release that leaves an object retiring charges: the swept task in
    // cap_teardown, else the calling thread's. Caller holds IrqLock.
    Task const* cap_drop_payer();
#endif

    // True while any thread is inside cap_teardown. NOT a statement about IRQ ownership: a
    // counted sweep has already released every line it held (cap_teardown above), so the
    // exit_current retry it still gates is conservative rather than load-bearing.
    bool cap_teardown_active();

    // KOS_CAP_STDOUT resolves to the task's own standard output, index 0 of its table, where its create
    // gave it one, which nothing changes after. In every other task it resolves to one entry of the
    // kernel's own: a SEND-ONLY
    // (CAP_SIGNAL) capability on the published console, one whose driver may still be started again
    // included, or on the far standard output. No table holds it, no budget pays for it and no
    // holder may close it. Empty where the kernel console takes standard output: before a publish and
    // once the published endpoint is dead for good. Empty in a member of the console's own task.

    // Every task's standard output on far endpoint `obj`, the composition's `stdout: /amp/N`.
    // Touches no console state. Boot only.
    bool cap_stdout_far_seat(int obj, Held held);

    // Every task's standard output on `obj_handle`, what it named before kept for an undo. The
    // entry's reference carries rights 0. No task serves the endpoint, which takes no send until
    // cap_console_serve. False = nothing changed.
    bool cap_console_publish(int obj_handle, Held held);

    // A hand-over publishes through its caller's endpoint capability `e`, which must hold HANDOUT.
    // One not holding WAIT gains it and counts as receiving, as an endpoint's creator does from the start, so every
    // publish leaves `e` holding WAIT and HANDOUT. Returns 0, -KOS_EBADF (its endpoint is gone),
    // -KOS_EACCES (no HANDOUT), -KOS_EBUSY (a hand-over under way, a panic, or a live thread
    // holding the console's registers) or -KOS_EOVERFLOW (a counter at its ceiling); a refusal
    // changes nothing.
    int cap_console_publish_through(CapEntry* e, Held held);

    // The hand-over ends in a task that takes the console: the senders parked on the endpoint
    // standard output named before move to the published one, ahead of its own, and nothing is kept
    // for an undo any more. One that writes to its task's own standard output stays, and is refused where
    // nobody can serve that endpoint any more. No switch: the highest thread readied, or null, for the
    // caller to reschedule for.
    [[nodiscard]] Thread* cap_console_taken(Held held);

    // The published endpoint takes sends until the task marked to serve it (task_console_serve)
    // ends. After cap_console_taken. No switch: the highest thread readied, or null, for the caller
    // to reschedule for.
    [[nodiscard]] Thread* cap_console_serve(Held held);

    // Whether standard output names endpoint `obj_handle`.
    bool cap_console_is(int obj_handle);

    // A publish undone before any driver served: standard output names what it did before, `served`
    // where the task that served it still lives, and the writers that came since go there. One that
    // cannot, the kernel's console taking no parked writer, wakes to write again. No switch: the
    // highest thread readied, or null, for the caller to reschedule for.
    [[nodiscard]] Thread* cap_stdout_restore(bool served, Held held);

    // The task serving the published console ended: no send is taken there from here on, the
    // death is noted, the reclaim tried, then cap_console_back. No switch: the highest
    // thread readied, or null, for the caller to reschedule for.
    [[nodiscard]] Thread* cap_console_task_ended(Held held);

    // After console_on_driver_death: where the kernel has the device back and nobody can serve the
    // published endpoint any more, standard output goes back to the kernel console. A no-op until both
    // hold. No switch: the highest thread readied, or null, for the caller to reschedule for.
    [[nodiscard]] Thread* cap_console_back(Held held);

    // The published console endpoint, or null where nothing is published.
    Endpoint* cap_console_endpoint();

    // Hand the kernel records held for the published console to the first receiver parked on it
    // that can take one, as much as its buffer takes; with none they wait for its next receive.
    // None goes to a driver a death under way ends (task_console_ending).
    // A receiver whose buffer the map loaded now cannot store into is woken to receive again
    // under its own, and the next one is tried: at most one wake per parked receiver. Never
    // parks. A woken receiver may preempt a thread caller at the lock's release, an interrupt's
    // at its return. No assert: the fault reporter is a caller.
    void cap_console_deliver(Held held);

    // Bump one reference to the object named by a global handle. The handle MUST resolve: the
    // caller validated it. `rights` is the cap's rights bits: the endpoint arm bumps
    // recv_holders when they carry CAP_WAIT; every other arm ignores it.
    //
    // False = REFUSED: a counter this bump would move is at its uint8_t ceiling, so neither moved.
    // True also covers "no counter to move".
    [[nodiscard]] bool obj_ref_inc(CapType type, int obj_handle, uint8_t rights);

    // The exact inverse of a SUCCESSFUL obj_ref_inc with the same arguments. For unwinding a
    // partially-taken batch (the spawn delegation loop), never as a general release: it runs
    // no close protocol and frees nothing.
    void obj_ref_undo(CapType type, int obj_handle, uint8_t rights);

    // Drops one of the references `refs` counts for the slot `obj_handle` names in `pool`. The
    // slot's index when that was the last one, which obliges the caller to free the slot or put
    // the reference back; -1 otherwise, and for a handle that no longer resolves.
    template <class Pool>
    int obj_ref_last(Pool const& pool, uint8_t* refs, int obj_handle)
    {
        int const idx = pool.live_index(obj_handle);
        if (idx < 0)
        {
            return -1;
        }
        if (refs[idx] > 0)
        {
            refs[idx]--;
        }
        if (refs[idx] != 0)
        {
            return -1;
        }
        return idx;
    }

    // Per-task pool usage is derived from the task's capability table and its members' bindings,
    // counting each object slot once regardless of alias count. Delegated objects count against
    // the holding task.
    // Each derivation marks the slots it counts, so all three take IrqLock from their caller.

    // ENDPOINTS, NOTIFICATIONS or IRQ_BINDINGS `t` holds, counted up to its budget;
    // FRAME_RUNS or PAGES of the runs its record pays for (<kickos/frame_pool.h>); 0 for any
    // other kind. task_usage's arm for these kinds.
    uint32_t task_object_usage(Task const* t, BudgetKind kind);

    // Check a create's grants against the new task's budgets. Count each object once,
    // including notifications retained by granted IRQs. `spawner` holds every grant's source.
    [[nodiscard]] bool task_object_admit_grants(Task const* t, Thread* spawner,
                                                kos_cap_grant const* grants, int n);

    // Check whether each task holding this IRQ can also hold the notification.
    // Used before attachment, including when the IRQ has already been delegated.
    [[nodiscard]] bool task_object_admit_binding_notify(int binding_slot, int notify_handle);

    // The single authority chokepoint: may thread `c` ask the kernel to do `need` (one or more
    // AUTH_* bits)? True if its authority word carries every requested bit. nullptr is
    // false. The ONE cap.h entry point that does NOT require IrqLock: once the task has a thread,
    // only cap_narrow writes its word, and only to clear bits, so a read racing a sibling's
    // can show a bit the task has since given up but none it never held.
    bool cap_check_authority(Thread* c, uint32_t need);

    // Seat task t's authority word, before its first thread runs: a later seat could set a bit
    // under cap_check_authority's unlocked read. Non-delegable: it is task state, not a
    // capability, so there is no entry a cap_grant could copy. auth == 0 clears it.
    void cap_seat_authority(Task* t, uint32_t auth);

    // Narrow in place, never widening: the authority word of c's task where `cap_handle` is
    // KOS_CAP_AUTHORITY, the rights of the cap it names otherwise. Dropping CAP_WAIT or
    // CAP_HANDOUT from an endpoint cap moves its holder counts as a close would. Returns 0,
    // -KOS_EBADF (the task holds no authority, or the handle names no cap), or -KOS_EPERM (a
    // reserved index). May switch, as its last act.
    int cap_narrow(Thread* c, uint32_t cap_handle, uint32_t mask, Held held);
}

#endif
