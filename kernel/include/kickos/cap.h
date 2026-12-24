// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// Per-thread capabilities reference generational objects with type and rights.
// Resolution checks both capability and object generations.
// Callers hold IrqLock continuously through resolution and object use.
// Exceptions: cap_check_authority needs no lock; cap_teardown requires none held.

#ifndef KICKOS_CAP_H
#define KICKOS_CAP_H

#include <stdint.h>

#include <kickos/config/cap_width.h> // KCAP_CHUNK_TARGET, KICKOS_CAP_REPLY_MAX (generated)
#include <kickos/config/system.h>       // KICKOS_MAX_SPAWN_GRANTS
#include <kickos/sys/cap_index.h>       // KICKOS_CAP_FIRST_DYNAMIC, KOS_CAP_AUTHORITY
#include <kickos/sys/cap_rights.h>      // the KOS_CAP_* rights and KOS_AUTH_* bits aliased below
#include <kickos/budget.h>
#include <kickos/held.h>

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
    // index is then unmintable, which is what the pseudo-handles below stand on.
    static constexpr uint32_t KCAP_RESERVED_INDEX = KCAP_INDEX_MASK;

    // The widest table any system may seat: Thread::cap_irq_live counts a table's CAP_IRQ
    // entries in one byte. It is below KCAP_RESERVED_INDEX, so no table seats the reserved index.
    static constexpr uint32_t KCAP_WIDTH_CEILING = UINT8_MAX;
    static_assert(KCAP_WIDTH_CEILING < KCAP_RESERVED_INDEX,
                  "a table of 2^KCAP_INDEX_BITS slots would seat the reserved index and "
                  "mint KOS_CAP_AUTHORITY");

    // A live handle can occupy every bit, so only the capacity rule above keeps this value
    // unmintable.
    static constexpr uint32_t KCAP_INVALID = KOS_CAP_NONE;
    static_assert((KCAP_INVALID & KCAP_INDEX_MASK) == KCAP_RESERVED_INDEX,
                  "KCAP_INVALID must carry the reserved index");

    // The authority pseudo-handle must name nothing the codec can mint, or a real cap
    // could be narrowed as if it were the authority word.
    static_assert((KOS_CAP_AUTHORITY & KCAP_INDEX_MASK) == KCAP_RESERVED_INDEX,
                  "KOS_CAP_AUTHORITY must carry the reserved index");

    // CAP_REPLY names the parked caller by generational THREAD handle, and that handle gets
    // the WHOLE of CapEntry::obj. The caller's call_seq low byte rides the spare bits beside
    // the type and the rights instead (CapEntry below), so no width of the thread index can
    // truncate the thread generation.
    static constexpr int KCAP_REPLY_SEQ_BITS = 8;
    static constexpr int KCAP_REPLY_SEQ_LO_BITS = 4; // spare beside CapType's 4
    static constexpr int KCAP_REPLY_SEQ_HI_BITS = 4; // spare beside CapRights' 4
    static_assert(KCAP_REPLY_SEQ_LO_BITS + KCAP_REPLY_SEQ_HI_BITS == KCAP_REPLY_SEQ_BITS,
                  "the two halves of the packed call sequence must exhaust it");
    // What a LOCAL arm may ask cap_reply_thread to compare, which is narrower than the whole
    // of Thread::call_seq: the entry carries no more than this. A far node's tag carries the
    // field whole and asks for amp::REPLY_SEQ_MASK instead.
    static constexpr uint32_t KCAP_REPLY_SEQ_MASK = (1u << KCAP_REPLY_SEQ_BITS) - 1u;

    static constexpr int KCAP_TYPE_BITS = 4;
    static constexpr int KCAP_RIGHTS_BITS = 4;
    static_assert(KCAP_RIGHTS_BITS + KCAP_REPLY_SEQ_HI_BITS == 8,
                  "the rights and the high half of the call sequence must fill exactly one byte");
    static_assert(KCAP_TYPE_BITS + KCAP_REPLY_SEQ_LO_BITS == 8,
                  "type plus its share of the call sequence must fill exactly one byte");

    enum class CapType : uint8_t
    {
        CAP_EMPTY = 0, // an unused slot: must be 0 so a zeroed TCB is an empty table
        CAP_ENDPOINT, // synchronous IPC endpoint object pool
        CAP_REPLY,    // one-shot L4-style reply cap; obj NAMES the parked caller by
                      // generational thread handle (no object pool, no refcount)
        CAP_IRQ,      // a tier-1 interrupt-line binding; `obj` names a slot in the
                      // binding pool
        CAP_FRAME,    // a RUN of physical frames; `obj` names a frame-run pool slot, and the
                      // run's physical base is a field of that object, never a number here
        CAP_ASPACE,   // an address space; `obj` names a DOMAIN slot by generational handle
                      // and holds no reference on it (no refcount)
        CAP_NOTIFY,   // a notification object; `obj` names a slot in the notification pool.
                      // CapEntry::badge carries this cap's BADGE (cap_badge_seat below)
        CAP_PROGRAM,  // a program; `obj` is its image's index, a static record with no refcount
        CAP_WATCH,    // an INSTANCE watch (kernel/task/start_watch.cc): `obj` names the
                      // notification it raises, by a counted reference; the badge and the spare
                      // sequence bits carry its bit and declaration, and `obj_gen` holds its
                      // links on that declaration's list, armed or raised
        CAP_KIND_MAX  // never stored: STAYS LAST, and the assert below reads it
    };
    // Keyed on the sentinel and never on the last kind by name: an assert naming CAP_IRQ
    // passes over every kind added after it.
    static_assert(static_cast<uint8_t>(CapType::CAP_KIND_MAX) <= (1u << KCAP_TYPE_BITS),
                  "a CapType no longer fits the entry's type field: the call sequence packed "
                  "beside it would be overwritten");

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
                  "a rights bit no longer fits the entry's rights field: the call sequence "
                  "packed beside it would be overwritten");

    // A SPAWN'S GRANT LIST IS STAGED ON THE SPAWNER'S OWN STACK, which is the syscall descent
    // the trap red zones measure, so its kind and rights are PACKED into one byte per grant
    // beside the badge, which is staged at its stored width.
    static_assert(KCAP_TYPE_BITS + KCAP_RIGHTS_BITS <= 8,
                  "a staged grant packs its kind and its rights into ONE byte; widen the staging "
                  "arrays and the frame together or not at all");

    constexpr uint8_t kcap_grant_pack(uint8_t type, uint8_t rights)
    {
        return static_cast<uint8_t>((type << KCAP_RIGHTS_BITS) | rights);
    }
    constexpr uint8_t kcap_grant_type(uint8_t packed)
    {
        return static_cast<uint8_t>(packed >> KCAP_RIGHTS_BITS);
    }
    constexpr uint8_t kcap_grant_rights(uint8_t packed)
    {
        return static_cast<uint8_t>(packed & ((1u << KCAP_RIGHTS_BITS) - 1u));
    }

    // The thread's authority word, held in Thread::authority.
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
    // close: the per-thread use-after-close ABA guard.
    // INVARIANT: a cap names its object ONLY by generational handle, never by a physical
    // address or a region base, and no physaddr is ever stored here or delivered as a
    // badge or payload.
    struct alignas(8) CapEntry
    {
        // A full 32-bit generational handle: an object-pool one, or a THREAD one for a
        // CAP_REPLY. A DEAD entry holds the run's free-list links here instead
        // (kcap_free_link below).
        int32_t obj;
        // The whole generation of the object `obj` names, at the install; a pool handle
        // carries its low 16 bits. Read through cap_resolve_e, cap_obj_live or cap_obj. A
        // CAP_WATCH, whose reference pins its object, holds its two list links here instead,
        // armed or raised.
        uint32_t obj_gen;
        uint8_t type : KCAP_TYPE_BITS;
        // CAP_REPLY's call sequence, low half. cap_install_at zeroes both halves, so no entry
        // inherits the slot's last occupant.
        uint8_t seq_lo : KCAP_REPLY_SEQ_LO_BITS;
        uint8_t rights : KCAP_RIGHTS_BITS;
        uint8_t seq_hi : KCAP_REPLY_SEQ_HI_BITS; // the same field's high half
        uint16_t gen;                            // per-slot cap generation
        // CAP_ENDPOINT's badge, or CAP_NOTIFY's and CAP_WATCH's as bit + 1; KCAP_BADGE_NONE
        // unbadged. Seated by cap_install_at and never inherited.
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

    // CAP_REPLY's packing, in one place: `obj` holds the caller's thread handle whole and
    // unshifted, and only the call sequence is split.
    inline void cap_reply_seq_seat(CapEntry* e, uint8_t seq8)
    {
        e->seq_lo = static_cast<uint8_t>(seq8 & ((1u << KCAP_REPLY_SEQ_LO_BITS) - 1u));
        e->seq_hi = static_cast<uint8_t>(seq8 >> KCAP_REPLY_SEQ_LO_BITS);
    }
    inline uint8_t cap_reply_seq(CapEntry const& e)
    {
        uint32_t const hi = static_cast<uint32_t>(e.seq_hi) << KCAP_REPLY_SEQ_LO_BITS;
        return static_cast<uint8_t>(static_cast<uint32_t>(e.seq_lo) | hi);
    }
    inline uint32_t cap_reply_handle(CapEntry const& e)
    {
        return static_cast<uint32_t>(e.obj);
    }

    // A CAP_WATCH carries its declaration index in the spare bits a CAP_REPLY packs its call
    // sequence into.
    inline void cap_watch_decl_seat(CapEntry* e, uint8_t decl)
    {
        cap_reply_seq_seat(e, decl);
    }
    inline uint8_t cap_watch_decl(CapEntry const& e)
    {
        return cap_reply_seq(e);
    }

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

    // Allocate each thread's capability chunks at spawn and return them at the end of its
    // capability sweep. cap_install never grows a table: clients must not allocate server memory
    // by causing reply-cap installs. Only attach and detach change the chunk list.
    //
    // A thread's chunk DIRECTORY lives in the pools' storage, one row per thread-pool slot, and
    // the TCB holds a pointer to its row. The row's length is the system's (cap_dir_length), so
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

    // The entry a thread-relative index names. `index` must already be bound-tested.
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

    // Return index to the free-list tail. Reserved indices remain unavailable.
    // `e` must be this slot's entry; its obj field is overwritten by free-list links.
    inline void cap_run_free_release(CapEntry* const* run, uint32_t index, CapEntry* e,
                                     uint16_t* head)
    {
        if (index < KICKOS_CAP_FIRST_DYNAMIC)
        {
            // Out of the list, but still a DEAD entry, so it must not keep the object handle
            // it named: leave the null link pair a zeroed run carries. That keeps "a dead
            // entry's obj holds the free-list links" true of every dead entry.
            kcap_free_link(e, KCAP_FREE_NONE, KCAP_FREE_NONE);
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

    // Thread-pool slot `slot`'s directory row, cap_dir_length() entries in the pools' storage.
    CapEntry** cap_directory(int slot);

    // The entries of every directory row: the chunks of the widest table the system seats.
    uint32_t cap_dir_length();

    // The init's table width: root's, and the W of every record that is no declaration's.
    uint32_t cap_root_width();

    // Reserve a run of `width` addressable slots, kcap_chunks_for(`width`) chunks, into the
    // directory `dir` and thread its free list: false leaves `dir` empty, `*free_head`
    // KCAP_FREE_NONE, `*out_width` 0 and the slab untouched. On success `*out_width` is `width`.
    // The width travels with the head: a capacity left naming a run this call did not build has
    // cap_lookup index a null chunk pointer. O(the seated width).
    [[nodiscard]] bool cap_slab_attach(CapEntry** dir, uint32_t width, uint16_t* free_head,
                                       uint16_t* out_width);

    // Return the run `dir` holds to the slab and clear `*free_head` AND `*out_width`.
    // A run holding nothing is a no-op, so an unwind path may call it unconditionally. A head
    // left naming a slot in a chunk this call gave away answers cap_run_peek_free for a table
    // that no longer exists. O(the directory's chunks).
    void cap_slab_detach(CapEntry** dir, uint16_t* free_head, uint16_t* out_width);

    // Carve the slab and thread the free list. Call once, before any thread exists.
    void cap_slab_init();

    // Seat "no stdout target" and "no far one": at boot, in each instance, and with a reset of
    // the endpoint pool, so no cap_install_defaults seat and no note-site comparison can match a
    // handle from a previous life. It drops the NAME and not the kernel's reference on that
    // endpoint, so it is sound ONLY with that pool empty.
    void cap_console_reset();

    // The one resolve chokepoint: validate a per-thread cap handle and return the named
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

    // Install a cap naming `obj_handle` into the head free slot of c's table. 0 and the cap
    // handle in *out_cap (cap-gen << KCAP_INDEX_BITS | index), or -KOS_EMFILE with *out_cap left
    // KCAP_INVALID when the table is full.
    //
    // Allocates nothing, and must not start: a client drives this on a SERVER's table, so a full
    // run has to refuse rather than reach for a chunk. Does not touch the object refcount, which
    // the caller owns. Indices 0 .. KICKOS_CAP_FIRST_DYNAMIC-1 are the reserved range, which the
    // free list never holds.
    [[nodiscard]] int cap_install(Thread* c, int obj_handle, CapType type, uint8_t rights,
                                  uint32_t* out_cap);

    // Whether `index` is a dynamic index of `c`'s table holding no capability.
    bool cap_slot_vacant(Thread const* c, int index);

    // Install at a specified empty index without changing the refcount, and return the entry.
    // Delegated cap i uses child index KICKOS_CAP_FIRST_DYNAMIC + i. Panics in every build on an
    // index cap_slot_vacant refuses, so a caller handed the index tests it first. `obj_handle` must
    // name a live object now: no lookup asks its pool again.
    //
    // `badge` is NOT defaulted, and that is the whole of it: a released entry keeps the badge
    // its last occupant left, so every install site has to say what this one carries.
    // KCAP_BADGE_NONE for every kind but a badged CAP_ENDPOINT or CAP_NOTIFY; a CAP_REPLY's
    // sequence is seated by cap_install_reply straight after.
    CapEntry* cap_install_at(Thread* c, int index, int obj_handle, CapType type, uint8_t rights,
                             uint32_t badge);

    // Mint a one-shot CAP_REPLY into c's table naming parked caller `caller`: its whole
    // 32-bit generational thread handle in the entry's obj, its call_seq low byte in the
    // entry's spare bits (cap_reply_seq_seat). Refuses -KOS_EMFILE with *out_cap left
    // KCAP_INVALID when the table is full OR c already holds KICKOS_CAP_REPLY_MAX live reply
    // caps. `caller` MUST be a thread-pool slot, which every thread that can reach a syscall
    // is: idle is the one TCB outside the pool and it issues none.
    [[nodiscard]] int cap_install_reply(Thread* c, Thread* caller, uint32_t* out_cap);

    // Undo that mint where the handle was never disclosed to `c`, so nothing can ever spend
    // it. NOT handle_close, whose CAP_REPLY arm answers the parked caller: here the minter
    // answers `caller` itself, with the fault that stopped the disclosure. False where `cap`
    // no longer names the reply for `caller`, which nothing between the mint and the undo can
    // cause.
    bool cap_uninstall_reply(Thread* c, uint32_t cap, Thread* caller);

    // Live inbound CAP_REPLY entries in c's table. Caller holds IrqLock: a peer increments the
    // counter.
    uint32_t cap_reply_live(Thread const* c);

    // Empty the live entry `e` at `index` of c's table, stale its handle and settle the reply
    // and IRQ counts it held. EVERY path that empties a live entry goes through here, or c's
    // next caller is refused against a reply capability that is already gone. The free-list
    // links overwrite `obj`, so a caller reads what it needs of the entry first.
    void cap_slot_vacate(Thread* c, uint32_t index, CapEntry* e);

    // The probe-before-mint predicate for the reply cap: never pop a receiver a reply cap cannot
    // be minted into. True iff c has a free dynamic slot AND is below KICKOS_CAP_REPLY_MAX live
    // reply caps. Must not grow a cap_run_held test: a runless thread's head is already
    // KCAP_FREE_NONE.
    bool cap_can_take_reply(Thread* c);

    // Type-agnostic close: bump the slot's cap-gen (stale the handle), empty the entry,
    // then drop one reference to the named object (freeing it at refs -> 0). Returns 0,
    // -KOS_EBADF if the handle does not resolve, or -KOS_EPERM for a reserved index, the
    // kernel's seat. Succeeds while other holders remain open.
    int handle_close(Thread* c, uint32_t cap_handle, Held held);

    // Slots released per IrqLock hold in cap_teardown: the cap on the interrupt-masked window.
    // At or above one chunk every sweep takes exactly one hold and the release-and-resume path
    // becomes dead code no board exercises.
    static constexpr int KCAP_TEARDOWN_CHUNK = 4;
    static_assert(KCAP_TEARDOWN_CHUNK < KCAP_CHUNK_SLOTS,
                  "teardown chunk must not span the narrowest table, or no board ever exercises "
                  "the preemption point");

    // Close all capabilities before reclaiming the TCB. If zero refs would
    // strand a waiter, retain one reference.
    // Caller must not hold IrqLock: teardown releases it between chunks.
    // c->dying must be set to prevent new installs and reclaim during the sweep.
    // Release every CAP_IRQ before the first gap so peers can reclaim those
    // lines. cap_irq_live skips this scan when empty; every IRQ-cap writer
    // must maintain the count. `payer`, c's task record, pays for what a release here leaves
    // retiring, where c->task may already be null; nullptr names c->task.
    void cap_teardown(Thread* c, Task const* payer = nullptr);

#if KICKOS_KERNEL_CORES > 1
    // The task record a release that leaves an object retiring charges: the swept thread's in
    // cap_teardown, else the calling thread's task. Caller holds IrqLock.
    Task const* cap_drop_payer();
#endif

    // True while any thread is inside cap_teardown. NOT a statement about IRQ ownership: a
    // counted sweep has already released every line it held (cap_teardown above), so the
    // exit_current retry it still gates is conservative rather than load-bearing.
    bool cap_teardown_active();

    // Seat (or re-seat) thread t's reserved stdout slot (index 0) as a SEND-ONLY (CAP_SIGNAL)
    // copy of console endpoint `target`. This and cap_install_defaults are the only paths that
    // seat the reserved slot, and nothing bumps its cap-gen: no holder may close it, and it names
    // the published endpoint, a dead one included, until the next publish moves it. Takes the
    // new ref BEFORE dropping any prior one, so re-seating the same endpoint never transiently
    // frees it.
    // False = nothing seated and any prior seat left exactly as it was.
    bool cap_seat_stdout(Thread* t, int target, Held held);

    // Seat `root`'s slot 0, and every later child's, on far endpoint `obj`, the composition's
    // `stdout: /amp/N`, with a ref of the kernel's own. Touches no console state. Boot only.
    bool cap_stdout_far_seat(Thread* root, int obj, Held held);

    // The reference a child of `t` seats its standard output with, taken: false where it is at
    // its ceiling, and the spawn is then refused. True having taken nothing where no seat is owed.
    bool cap_stdout_reserve(Task const* t);
    // Gives back what cap_stdout_reserve took, for a spawn refused after it.
    void cap_stdout_unreserve(Task const* t);

    // The privileged default cap set for a freshly spawned child. Pre-publish it installs
    // NOTHING (index 0 empty; write() takes the kernel console). Post-publish it seats
    // a send-only (CAP_SIGNAL) copy of the console endpoint at index 0, or of the far standard
    // output, on the reference cap_stdout_reserve took for the child.
    void cap_install_defaults(Thread* child, Held held);

    // Move the kernel's stdout-target ref to `obj_handle` AND seat `publisher`'s own slot 0 on
    // it. Both refs are taken before either seat moves, and the new ones
    // before the old are dropped, so a re-publish of the same endpoint never transiently frees it
    // and a ceiling refusal leaves the prior arrangement intact. The kernel's own ref carries
    // rights 0, the publisher's CAP_SIGNAL. The endpoint takes no send until cap_console_serve
    // names its task. False = nothing changed.
    bool cap_console_publish(Thread* publisher, int obj_handle, Held held);

    // A console driver's create publishes through the creator's endpoint capability `e`, which must hold
    // HANDOUT, for `served_by`, the task whose end is the console's death. One not holding WAIT
    // gains it and counts as receiving, as an endpoint's creator does from the start, so every
    // publish leaves `e` holding WAIT and HANDOUT. Returns 0, -KOS_EBADF (its endpoint is gone),
    // -KOS_EACCES (no HANDOUT), -KOS_EBUSY (the console's registers held by a thread outside
    // `served_by`) or -KOS_EOVERFLOW (a counter at its ceiling); a refusal changes nothing.
    int cap_console_publish_through(Thread* publisher, CapEntry* e, Task* served_by, Held held);

    // `t` serves the published console from here on (task_console_serve), and its endpoint takes
    // sends until `t` ends; a null `t` leaves it taking none. A member of `t` whose stdout names
    // the console loses that seat.
    void cap_console_serve(Task* t, Held held);

    // The task serving the published console ended: no send is taken there from here on, the
    // death is noted, the reclaim tried, and every parked sender answered.
    void cap_console_task_ended(Held held);

    // The published console endpoint, or null where nothing is published.
    Endpoint* cap_console_endpoint();

    // Hand the kernel records held for the published console to the first receiver parked on it
    // that can take one, as much as its buffer takes; with none they wait for its next receive.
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

    // Per-task pool usage is derived from the capability tables of the task's own members
    // (task_members), counting each object slot once regardless of alias count. Delegated
    // objects count against the holding task.
    // A dying member with surviving siblings must stay a member until teardown finishes, or
    // its still-allocated objects disappear from the budget. It leaves early only when the task
    // becomes empty and may be reused.
    // Each derivation marks the slots it counts, so all three take IrqLock from their caller.

    // ENDPOINTS, NOTIFICATIONS or IRQ_BINDINGS `t`'s members hold, counted up to its budget;
    // FRAME_RUNS or PAGES of the runs its record pays for (<kickos/frame_pool.h>); 0 for any
    // other kind. task_usage's arm for these kinds.
    uint32_t task_object_usage(Task const* t, BudgetKind kind);

    // Check a spawn's grants, and the console endpoint it seats as the child's standard output,
    // against the destination task's budgets. Count each object once, including notifications
    // retained by granted IRQs. `packed` contains kcap_grant_pack bytes; only the kind is used.
    [[nodiscard]] bool task_object_admit_grants(Task const* t, uint8_t const* packed,
                                                int const* objs, int n);

    // Check whether each task holding this IRQ can also hold the notification.
    // Used before attachment, including when the IRQ has already been delegated.
    [[nodiscard]] bool task_object_admit_binding_notify(int binding_slot, int notify_handle);

    // The single authority chokepoint: may thread `c` ask the kernel to do `need` (one or more
    // AUTH_* bits)? True if its authority word carries every requested bit. nullptr is
    // false. The ONE cap.h entry point that does NOT require IrqLock: once `c` has first run,
    // only cap_narrow writes its word, and only to clear bits, so a read racing it from
    // another core, stale or torn, can show a bit `c` has since given up but none it never held.
    bool cap_check_authority(Thread* c, uint32_t need);

    // Seat thread t's authority word, before t first runs: a later seat could set a bit under
    // cap_check_authority's unlocked read. Non-delegable: it is TCB state, not a capability, so
    // there is no entry a cap_grant could copy. auth == 0 clears it.
    void cap_seat_authority(Thread* t, uint32_t auth);

    // Narrow in place, never widening (the rule a cap_grant mask and
    // kos_thread_params::authority obey): thread c's authority word where `cap_handle` is
    // KOS_CAP_AUTHORITY, the rights of the cap it names otherwise. Dropping CAP_WAIT or
    // CAP_HANDOUT from an endpoint cap moves its holder counts as a close would. Returns 0,
    // -KOS_EBADF (c holds no authority, or the handle names no cap), or -KOS_EPERM (a reserved
    // index).
    int cap_narrow(Thread* c, uint32_t cap_handle, uint32_t mask, Held held);

#if KICKOS_AMP_NODE
    // Mint the one-shot reply capability for a caller in ANOTHER kernel. `record` names an AMP
    // inbound record, and the handle it is stored under lies in the thread pool's reserved
    // band, so cap_reply_thread's first clause refuses it.
    int cap_install_far_reply(Thread* c, uint32_t record, uint32_t* out_cap);

    // Undo that mint where the capability was never disclosed to `c`. NOT handle_close: the
    // CAP_REPLY close protocol answers the record and releases its call slot, and the one
    // caller here is about to release that slot itself. False where `cap` no longer names the
    // far reply for `record`, which nothing between the mint and the undo can cause.
    bool cap_uninstall_far_reply(Thread* c, uint32_t cap, uint32_t record);
#endif

    // Resolve a thread handle and call sequence to a blocked REPLY_WAIT caller.
    // Check index, thread generation, state, and sequence under seq_mask.
    // Use unsigned shifts to preserve high generation bits.
    // seq_mask matches the storage width: KCAP_REPLY_SEQ_MASK for capabilities
    // and amp::REPLY_SEQ_MASK for far tags. Zero skips sequence checking in tests.
    // A zeroed ThreadPool rejects all handles.
    Thread* cap_reply_thread(uint32_t handle, uint32_t seq, uint32_t seq_mask);

    // The guard above over what a CAP_REPLY entry carries. Used by kos_reply and the
    // reply-cap death arm.
    Thread* cap_reply_caller(CapEntry const& e);
}

#endif
