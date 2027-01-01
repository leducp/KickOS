// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc

#include <kickos/ampwindow.h>

#if KICKOS_AMP_NODE

#include <kickos/arch/amp_shared.h>

#include <kickos/endpoint.h>
#include <kickos/irqlock.h>
#include <kickos/kruntime.h>
#include <kickos/reply.h>
#include <kickos/sync.h>
#include <kickos/time.h>
#include <kickos/sys/errno.h>

// The doorbell root brackets with IrqLock, which above one kernel core would draw a second
// ticket from inside arch_kernel_lock's poll.
static_assert(KICKOS_KERNEL_CORES == 1, "the AMP doorbell root assumes one kernel core");

namespace kickos
{
    namespace amp
    {
        namespace
        {
            // THE ONE OBJECT BOTH SIDES WRITE.
            KICKOS_AMP_SHARED("window") constinit Window g_window{};

            // What each node serves, from the partition list: the ports it has minted, its call
            // lanes' count and slots per lane, and per port its lane index PLUS ONE, 0 for none.
            // NOT in the window: a far port is validated against it.
            struct Lanes
            {
                uint32_t minted;
                uint8_t count;
                uint8_t slots;
                uint8_t lane1[PORT_MAX];
            };
            static_assert(RING_SLOTS <= 0xFFu, "a lane count and width must fit a byte");
            struct LaneTable
            {
                Lanes of[NODE_MAX];
            };
            constexpr LaneTable lane_table()
            {
                LaneTable t = {};
                for (uint32_t node = 0; node < NODE_MAX; node++)
                {
                    Lanes& row = t.of[node];
                    row.minted = call_ports(node) | (1u << PORT_REPLY);
                    row.count = static_cast<uint8_t>(lane_count(node));
                    row.slots = static_cast<uint8_t>(lane_slots(node));
                    for (uint32_t port = 0; port < PORT_MAX; port++)
                    {
                        Lane const ln = lane_of(Class::CALL, node, port);
                        if (ln.slots != 0u)
                        {
                            row.lane1[port] = static_cast<uint8_t>(ln.index + 1u);
                        }
                    }
                }
                return t;
            }
            constexpr LaneTable LANES = lane_table();

            // Set until calls_open. An own image starts with it set, its doorbell being live
            // before window_init. False in a shared image is also a node that runs no kernel, which
            // binds no port and must refuse every call. A node writes its own cell alone.
            struct CallsHeld
            {
                bool of[NODE_MAX];
            };
            constexpr CallsHeld calls_held_at_boot()
            {
                CallsHeld h = {};
                for (bool& held : h.of)
                {
                    held = not KICKOS_AMP_SHARED_IMAGE;
                }
                return h;
            }
            constinit CallsHeld g_calls_held = calls_held_at_boot();

            // Shared, unlike the two records above: a count is a report and no validation
            // reads one, so a peer's row may be that peer's own writing.
            KICKOS_AMP_SHARED("counts") Counts g_counts[NODE_MAX];

            // Consecutive DEPTH verdicts per [class][receiver][sender]. NOT in the window
            // either: it is what bounds how long a far side may keep a ring dead.
            //
            // Per class: node_service runs the depth clause whatever the call ring holds, so a
            // row shared with the reply ring would be cleared on every service pass and that
            // ring's bound never reached.
            uint32_t g_depth_strikes[static_cast<unsigned>(Class::CLASS_MAX)][NODE_MAX][NODE_MAX]
                                    [LANE_MAX];

            uint32_t& strikes_of(Class cls, uint32_t me, uint32_t from, uint32_t lane)
            {
                return g_depth_strikes[static_cast<unsigned>(cls)][me][from][lane];
            }

            // Consecutive incredible far TAILs on the reply ring this node produces into, keyed
            // [receiver][sender]. NOT a cell of g_depth_strikes: under the shared image the cell
            // keyed [REPLY][to][me] is the one node `to` spends as that ring's consumer, so the
            // two sides would clear each other's count.
            uint32_t g_tail_strikes[NODE_MAX][NODE_MAX];

            uint32_t& tail_strikes_of(uint32_t to, uint32_t from)
            {
                return g_tail_strikes[to][from];
            }

            // This node's own view of each ring it consumes, and not in the window: a far side
            // able to write it would decide when its own slots are reclaimed.
            //
            // One per lane. tail <= taken <= head. `taken` is the next slot to take; `released`
            // holds one bit per slot from the tail, set when a call's reply was sent or a reply
            // was landed.
            struct Inbox
            {
                uint32_t taken;
                uint32_t released;
            };
            static_assert(RING_SLOTS <= 32u, "one released bit per slot must fit the mask");
            // Per [class][receiver][sender]: under the shared image every core runs this file,
            // so a row keyed on the sender alone would be two nodes' view of two different rings.
            Inbox g_inbox[static_cast<unsigned>(Class::CLASS_MAX)][NODE_MAX][NODE_MAX][LANE_MAX];

            Inbox& inbox_of(Class cls, uint32_t me, uint32_t from, uint32_t lane)
            {
                return g_inbox[static_cast<unsigned>(cls)][me][from][lane];
            }

            // Resynchronisations of each reply ring this node consumes: a caller's hold names
            // its slot by a MASKED index, which after one names a later wrap's reply.
            uint16_t g_reply_gen[NODE_MAX][NODE_MAX];

            constexpr uint32_t RING_MASK = RING_SLOTS - 1u;

            // One record per slot of every ordered pair this node receives on, keyed as the
            // inbox is.
            Inbound g_inbound[NODE_MAX][NODE_MAX][RING_SLOTS];

            // Which of THIS node's endpoints each of its ports reaches, BIASED BY ONE so that
            // "bound to nothing" is the zero this table already starts at, and keyed by the
            // receiving node as the records are. The bias is what makes the table need no
            // seating: unbiased, a row nobody wrote would read as endpoint 0, which is a real
            // endpoint, and under the shared image a peer core is already draining these rings
            // before kmain could write its row.
            uint16_t g_port_ep1[NODE_MAX][PORT_MAX];

            bool is_peer(uint32_t node)
            {
                return node < NODE_MAX and node != self();
            }

            // The lane of the `cls` ring toward `to` whose run holds `slot`.
            Lane lane_at(Class cls, uint32_t to, uint32_t slot)
            {
                if (cls == Class::REPLY or to >= NODE_MAX)
                {
                    return Lane{0u, 0u, RING_SLOTS};
                }
                uint32_t const slots = LANES.of[to].slots;
                // A node serving no port has no call lane.
                if (slots == 0u)
                {
                    return Lane{0u, 0u, 0u};
                }
                uint32_t const index = (slot & RING_MASK) / slots;
                return Lane{index, index * slots, slots};
            }

            // A lane's slot for a position of its head or tail.
            uint32_t lane_slot(Lane const& ln, uint32_t at)
            {
                return ln.base + (at & (ln.slots - 1u));
            }

            uint32_t record_index(uint32_t me, uint32_t from, uint32_t slot)
            {
                return ((me * NODE_MAX) + from) * RING_SLOTS + (slot & RING_MASK);
            }

            // A RECORD'S TOKEN: the table index in the low half, the record's generation in
            // the high one.
            constexpr uint32_t RECORD_BITS = 16u;
            constexpr uint32_t RECORD_MASK = (1u << RECORD_BITS) - 1u;
            constexpr uint32_t RECORD_MAX = NODE_MAX * NODE_MAX * RING_SLOTS;
            static_assert(RECORD_MAX < RECORD_MASK,
                          "the index half must exclude the all-ones value, or a token could "
                          "collide with FAR_RECORD_NONE at some generation");
            static_assert(FAR_RECORD_NONE == 0xFFFFFFFFu,
                          "the refusal above is stated against this value");

            uint32_t record_token(uint32_t index, uint16_t gen)
            {
                return (static_cast<uint32_t>(gen) << RECORD_BITS) | index;
            }

            uint32_t token_index(uint32_t token)
            {
                return token & RECORD_MASK;
            }

            uint16_t token_gen(uint32_t token)
            {
                return static_cast<uint16_t>(token >> RECORD_BITS);
            }

            // The record `token` names, or nullptr. Total over the index AND the generation: a
            // token the record has moved past names a slot that died under its holder, and
            // answering with the slot's next tenant would complete a stranger's call.
            Inbound* record_of(uint32_t token)
            {
                uint32_t const index = token_index(token);
                if (index >= RECORD_MAX)
                {
                    return nullptr;
                }
                Inbound& r = (&g_inbound[0][0][0])[index];
                if (r.live == 0u or static_cast<uint16_t>(r.gen) != token_gen(token))
                {
                    return nullptr;
                }
                return &r;
            }

            // A far call's reply address: REPLY_FAR, the record's index among this node's in the
            // next byte, and the record's generation above. The index leaves the node out, so no
            // address names another node's record.
            constexpr uint32_t ADDRESS_INDEX_SHIFT = 8u;
            constexpr uint32_t ADDRESS_GEN_SHIFT = 16u;
            constexpr uint32_t NODE_RECORDS = NODE_MAX * RING_SLOTS;
            static_assert(NODE_RECORDS <= 1u << (ADDRESS_GEN_SHIFT - ADDRESS_INDEX_SHIFT),
                          "a node's records must be told apart by one byte of a reply address");

            kos_reply_t record_address(uint32_t at, Inbound const& r)
            {
                return (static_cast<kos_reply_t>(r.gen) << ADDRESS_GEN_SHIFT)
                       | (at << ADDRESS_INDEX_SHIFT) | REPLY_FAR;
            }

            // The generation moves on EVERY death, so a token still naming this record is
            // refused rather than resolving to whatever seats here next.
            void record_drop(Inbound& r)
            {
                r.live = 0u;
                r.taker = 0u;
                r.pending = Inbound::PENDING_NONE;
                r.gen++;
            }

            // A record whose answer the reply ring refused. The TOKEN dies as it does in any
            // other death; the record stays live so the call slot it names is not handed back
            // under an answer still owed on it, and so no later call seats on its masked slot.
            void record_defer(Inbound& r, uint8_t state, uint32_t answer)
            {
                r.pending = state;
                r.taker = 0u;
                r.defers = 0u;
                r.word = static_cast<uint8_t>(answer);
                r.gen++;
            }

            // One writer per row, so a load and a store rather than an increment.
            void count_up(uint32_t me, uint32_t which)
            {
                Atomic<uint32_t, Order::RELAXED>& c = g_counts[me].of[which];
                c.store(c.load() + 1u);
            }

            uint32_t g_ring_depth[NODE_MAX];
            uint32_t g_ring_owed[NODE_MAX];

            void ring_peer(uint32_t me, uint32_t to)
            {
                if (g_ring_depth[me] != 0u)
                {
                    g_ring_owed[me] = g_ring_owed[me] | (1u << to);
                    return;
                }
                ring(to);
            }

            // A batch opened here collects every ring_peer until its matching ring_flush, which
            // rings each peer once, after every index write the batch made. Batches nest.
            void ring_hold(uint32_t me)
            {
                g_ring_depth[me] = g_ring_depth[me] + 1u;
            }

            void ring_flush(uint32_t me)
            {
                g_ring_depth[me] = g_ring_depth[me] - 1u;
                if (g_ring_depth[me] != 0u)
                {
                    return;
                }
                uint32_t const owed = g_ring_owed[me];
                g_ring_owed[me] = 0u;
                for (uint32_t to = 0; to < NODE_MAX; to++)
                {
                    if ((owed & (1u << to)) != 0u)
                    {
                        ring(to);
                    }
                }
            }

            // The CALLER decides whether the answer is credible: one of the two indices is always
            // the far side's.
            uint32_t outstanding(uint32_t head, uint32_t tail)
            {
                return head - tail;
            }

            // TRUE where the far tail may be believed, on the reply ring toward `to`. Its two
            // readers are the publication of an answer and the admission test that reserves the
            // slot for one, and they must stop believing it on the same evidence.
            //
            // No well-formed peer can present an outstanding count above the ring's depth: its
            // tail only advances and this node never publishes more than RING_SLOTS past the
            // tail it last read. Adopting a far tail destroys this ring's unread answers, which
            // is what the strike bound is for.
            //
            // Only the index THIS NODE OWNS is written here; the far one it adopts is spent
            // modulo RING_SLOTS alone.
            bool tail_believed(uint32_t me, uint32_t to, Ring& r, uint32_t& head, uint32_t tail)
            {
                uint32_t& strikes = tail_strikes_of(to, me);
                if (outstanding(head, tail) <= RING_SLOTS)
                {
                    strikes = 0;
                    return true;
                }
                strikes = strikes + 1u;
                if (strikes < DEPTH_STRIKES)
                {
                    return false;
                }
                strikes = 0;
                head = tail;
                r.head.v[0].store(head);
                count_up(me, KOS_AMP_COUNT_TAIL_RESET);
                return true;
            }

            // Publish an answer. A stopped node gives no slot of its reply ring back, so an answer
            // to it that finds none is settled all the same, or the call slot it holds is lost.
            Sent answer(uint32_t to, ReplyTag const& tag, uint32_t word, void const* payload,
                        uint32_t len)
            {
                Sent const sent = send(to, PORT_REPLY, tag, word, payload, len);
                if (sent != Sent::OK and endpoint_far_node_stopped(to))
                {
                    return Sent::OK;
                }
                return sent;
            }

            // WHAT A NODE OWES A CALLER WHOSE ROUTE IT HAS STOPPED BELIEVING. Every live record
            // names a far caller parked on an answer this node is about to destroy, and under
            // no limit that caller has no deadline; the answer owed is an empty PORT_REPLY
            // carrying its tag, "no answer".
            //
            // The ring's indices are not read here: the tag comes out of the node-local record.
            //
            // A RECORD ALREADY PENDING IS PASSED OVER, answer_deferred owning it from there:
            // answering it here would count one lost answer twice and bump its generation a
            // second time, halving the distance a stale token travels to collide.
            //
            // EVERY RECORD LEFT STANDING IS PENDING_GONE: the caller has ALREADY cleared the
            // run, so no run accounts for what it owes. Only the records of lane `ln`, whose run
            // the caller cleared.
            void record_answer_pair(uint32_t me, uint32_t from, Lane const& ln)
            {
                for (uint32_t i = ln.base; i < ln.base + ln.slots; i++)
                {
                    Inbound& r = g_inbound[me][from][i];
                    if (r.live == 0u)
                    {
                        continue;
                    }
                    if (r.pending != Inbound::PENDING_NONE)
                    {
                        // The route is reset: whatever answer was deferred is now "no answer".
                        r.pending = Inbound::PENDING_GONE;
                        r.word = KOS_BADGE_NONE;
                        continue;
                    }
                    ReplyTag const tag = r.tag;
                    count_up(me, KOS_AMP_COUNT_REPLY_UNSENT);
                    if (answer(from, tag, KOS_BADGE_NONE, nullptr, 0u) == Sent::OK)
                    {
                        record_drop(r);
                        continue;
                    }
                    // The reply ring toward this caller is unbelievable too. The obligation
                    // outlives the record's token exactly as a refused answer's does, and the
                    // producer's own strike bound is what will make it sendable.
                    record_defer(r, Inbound::PENDING_GONE, KOS_BADGE_NONE);
                }
            }

            // The class is a property of the PORT and never of a flag beside it.
            Class class_of(uint32_t port)
            {
                if (port == PORT_REPLY)
                {
                    return Class::REPLY;
                }
                return Class::CALL;
            }

            // noinline: inlined, its load widens node_service's frame, which the IRQ red zone
            // cannot hold.
            __attribute__((noinline)) bool call_slot_withdrawn(uint32_t me, uint32_t from,
                                                               uint32_t slot)
            {
                Slot const& s = ring_for(Class::CALL, me, from).slot[slot & RING_MASK];
                return s.withdrawn.load() != 0u;
            }

            // One taken CALL. Its slot is held until this returns, and the caller releases it.
            // TRUE where the slot is now a record and the reply releases it; false where the
            // taker still owns the slot and releases it itself.
            //
            // EVERY PATH THAT DID NOT BECOME A RECORD PUBLISHES AN ANSWER, AT THIS ONE SITE.
            // The far caller parks until its deadline, and under no limit there is no
            // deadline, so an arm that returned false without publishing leaks that thread for
            // the life of the image. Past the receiver's pop the call IS a record, whose answer
            // is owed through inbound_reply wherever it is refused.
            bool dispatch_call(uint32_t me, uint32_t from, uint32_t port, ReplyTag const& tag,
                               uint32_t badge, uint32_t len, uint32_t slot, Held held)
            {
                if (call_slot_withdrawn(me, from, slot))
                {
                    return false;
                }
                // Nobody is left to take the answer. A send's bytes are still worth a receiver.
                if ((tag.seq & REPLY_SEND) == 0u and endpoint_far_node_stopped(from))
                {
                    return false;
                }
                if (port_endpoint(port) != EP_BOUND_NONE
                    and (endpoint_far_call_deliver(from, port, tag, badge, len, slot, held)
                         or endpoint_far_hold(from, port, tag, badge, len, slot, held)))
                {
                    return true;
                }
                (void)send(from, PORT_REPLY, tag, REPLY_REFUSED, nullptr, 0u);
                return false;
            }
        }

        Ring& ring_for(Class cls, uint32_t to, uint32_t from)
        {
            uint32_t sender = from;
            if (from > to)
            {
                sender = from - 1u;
            }
            return g_window.inbox[static_cast<unsigned>(cls)][to][sender];
        }

        void port_bind(uint32_t port, uint16_t endpoint)
        {
            uint32_t const me = self();
            if (port >= PORT_MAX)
            {
                return;
            }
            g_port_ep1[me][port] = static_cast<uint16_t>(endpoint + 1u);
        }

        uint16_t port_endpoint(uint32_t port)
        {
            uint32_t const me = self();
            if (port >= PORT_MAX)
            {
                return EP_BOUND_NONE;
            }
            uint16_t const biased = g_port_ep1[me][port];
            if (biased == 0u)
            {
                return EP_BOUND_NONE;
            }
            return static_cast<uint16_t>(biased - 1u);
        }

        bool port_minted(uint32_t node, uint32_t port)
        {
            if (node >= NODE_MAX or port >= PORT_MAX)
            {
                return false;
            }
            return (LANES.of[node].minted & (1u << port)) != 0u;
        }

        Lane lane_for(Class cls, uint32_t to, uint32_t port)
        {
            if (cls == Class::REPLY)
            {
                return Lane{0u, 0u, RING_SLOTS};
            }
            if (to >= NODE_MAX or port >= PORT_MAX or LANES.of[to].lane1[port] == 0u)
            {
                return Lane{0u, 0u, 0u};
            }
            uint32_t const index = LANES.of[to].lane1[port] - 1u;
            uint32_t const slots = LANES.of[to].slots;
            return Lane{index, index * slots, slots};
        }

        Counts const& counts(uint32_t node)
        {
            if (node >= NODE_MAX)
            {
                // A zero row and not node 0's: the index comes straight from userspace, so a
                // real peer's row returned here would read as that peer's answer.
                static Counts const none = {};
                return none;
            }
            return g_counts[node];
        }

        int count_read(uint32_t node, uint32_t which, uint32_t* out)
        {
            if (node >= NODE_MAX or which >= COUNT_IDS)
            {
                return -KOS_EINVAL;
            }
            *out = g_counts[node].of[which].load();
            return 0;
        }

        void count_deliver_fault(void)
        {
            count_up(self(), KOS_AMP_COUNT_DELIVER_FAULT);
        }

        namespace
        {
            Sent send_on(Ring& r, uint32_t me, uint32_t to, uint32_t port, ReplyTag const& tag,
                         uint32_t badge, void const* payload, uint32_t len)
            {
                Lane const ln = lane_for(class_of(port), to, port);
                if (ln.slots == 0u)
                {
                    count_up(me, KOS_AMP_COUNT_SEND_REFUSED);
                    return Sent::PORT;
                }
                uint32_t head = r.head.v[ln.index].load();
                // FAR: the consumer owns this index. A producer that believed it would compute
                // a free-slot count out of it and overwrite slots the consumer is still
                // reading.
                uint32_t const tail = r.tail.v[ln.index].load();
                // THE BOUND IS THE REPLY RING'S ALONE (ampwindow.h, DEPTH_STRIKES): a refused
                // call is answered to an application that can act on it, where discarding an
                // outstanding one would strand a caller already parked on its publication.
                if (class_of(port) == Class::REPLY
                    and not tail_believed(me, to, r, head, tail))
                {
                    count_up(me, KOS_AMP_COUNT_SEND_REFUSED);
                    return Sent::DEPTH;
                }
                uint32_t const used = outstanding(head, tail);
                if (used > ln.slots)
                {
                    count_up(me, KOS_AMP_COUNT_SEND_REFUSED);
                    return Sent::DEPTH;
                }
                if (used == ln.slots)
                {
                    count_up(me, KOS_AMP_COUNT_SEND_REFUSED);
                    return Sent::FULL;
                }

                // The slot index comes from the producer's OWN head, never from the far tail.
                Slot& s = r.slot[lane_slot(ln, head)];
                s.port.store(port);
                s.tag = tag;
                s.badge.store(badge);
                s.withdrawn.store(0u);
                s.len.store(len);
                if (payload != nullptr and len != 0u)
                {
                    kmemcpy(s.payload, payload, len);
                }
                // Every slot write above must stay above this store: nothing enforces that
                // order, and a peer acquiring this index reads whatever the slot holds when it
                // does.
                r.head.v[ln.index].store(head + 1u);
                count_up(me, KOS_AMP_COUNT_SENT);

                ring_peer(me, to);
                return Sent::OK;
            }
        }

        Sent send(uint32_t to, uint32_t port, ReplyTag const& tag, uint32_t badge,
                  void const* payload, uint32_t len)
        {
            uint32_t const me = self();
            if (not is_peer(to))
            {
                count_up(me, KOS_AMP_COUNT_SEND_REFUSED);
                return Sent::NODE;
            }
            if (port >= PORT_MAX)
            {
                count_up(me, KOS_AMP_COUNT_SEND_REFUSED);
                return Sent::PORT;
            }
            if (len > SLOT_BYTES)
            {
                count_up(me, KOS_AMP_COUNT_SEND_REFUSED);
                return Sent::LENGTH;
            }

            return send_on(ring_for(class_of(port), to, me), me, to, port, tag, badge, payload,
                           len);
        }

        namespace
        {
            // The shared half of both takes: the far head believed or refused, with the strike
            // bound that keeps a refusal from owning the ring for the life of the image.
            //
            // A resynchronisation loses every held slot of that lane and owns their death: each
            // held call record is answered or left PENDING_GONE (record_answer_pair); every
            // reply hold dies with the ring's generation. Left standing, either holder's release
            // would land one wrap later on a DIFFERENT slot still owed to someone else. The tail is
            // returned before the generations move, which is safe only because the caller holds
            // this core's interrupts masked: no snapshot check runs between the two.
            bool depth_ok(Class cls, uint32_t me, uint32_t from, Ring& r, Lane const& ln,
                          uint32_t head, uint32_t tail)
            {
                Inbox& ib = inbox_of(cls, me, from, ln.index);
                // BOTH CURSORS. A head that regressed BEHIND `taken` wraps to a huge count there
                // while head - tail is still small, and the slots it would hand out were never
                // written: a zeroed one reads as a well-formed zero-length message.
                uint32_t deepest = outstanding(head, tail);
                uint32_t const unread = outstanding(head, ib.taken);
                if (unread > deepest)
                {
                    deepest = unread;
                }
                uint32_t& strikes = strikes_of(cls, me, from, ln.index);
                if (deepest <= ln.slots)
                {
                    strikes = 0;
                    return true;
                }
                count_up(me, KOS_AMP_COUNT_DEPTH);
                // The tail does not move: no slot has been identified to drop, and advancing on
                // an index this node just refused to believe would trust it after all.
                strikes = strikes + 1u;
                if (strikes >= DEPTH_STRIKES)
                {
                    strikes = 0;
                    r.tail.v[ln.index].store(head);
                    ib.taken = head;
                    ib.released = 0;
                    if (cls == Class::CALL)
                    {
                        record_answer_pair(me, from, ln);
                        ring_peer(me, from);
                    }
                    else
                    {
                        g_reply_gen[me][from] = static_cast<uint16_t>(g_reply_gen[me][from] + 1u);
                    }
                    count_up(me, KOS_AMP_COUNT_DEPTH_RESET);
                }
                return false;
            }

            // Bounds the SNAPSHOT of a slot header, never the slot: what is validated here and
            // what the caller spends must be the same words. The tag is bounded by nothing: no
            // arm of this file spends it.
            Verdict slot_ok(Class cls, uint32_t me, Lane const& ln, uint32_t len, uint32_t port)
            {
                if (len > SLOT_BYTES)
                {
                    count_up(me, KOS_AMP_COUNT_LENGTH);
                    return Verdict::LENGTH;
                }
                if (not port_minted(me, port))
                {
                    count_up(me, KOS_AMP_COUNT_PORT);
                    return Verdict::PORT;
                }
                // A ring carries ONE class. Without this a peer publishing replies into the
                // call ring takes a record for each, and nothing ever replies to a reply, so
                // those slots are held for the life of the image.
                if (class_of(port) != cls)
                {
                    count_up(me, KOS_AMP_COUNT_WRONG_CLASS);
                    return Verdict::CLASS;
                }
                // A port publishes on its own lane alone, or a peer could spend one port's share
                // as another's.
                if (lane_for(cls, me, port).index != ln.index)
                {
                    count_up(me, KOS_AMP_COUNT_PORT);
                    return Verdict::PORT;
                }
                return Verdict::TOOK;
            }
        }

        namespace
        {
            // TOOK WHERE ONE MORE CALL MAY BE TAKEN, else RESERVE. Every taken call owes exactly
            // one reply and the reply ring toward that sender is the only place it can go, so a
            // take that leaves no slot for its own reply publishes one the send must refuse, and
            // the answer's own bytes are then lost, the reply address being spent by
            // then. What survives such a refusal is the obligation alone (inbound_reply).
            //
            // Each lane's held run is tail..taken, of which the slots already flagged in
            // `released` have had their reply sent and are counted in the ring's own occupancy
            // instead. Every lane of the pair answers into the one reply ring.
            //
            // AND THE HELD RUNS ARE NOT THE WHOLE OF WHAT IS OWED. A PENDING_GONE record is
            // counted beside them, no length of run accounting for it; a pending record still
            // INSIDE a run is left to the arithmetic below, its slot not released while it stands.
            //
            // AND NO CALL IS TAKEN ONTO `slot` WHILE A RECORD STILL STANDS THERE (STANDING): none
            // could be seated for it, and its port would read as served by nobody.
            //
            // noinline: inlined, it widens take_call's frame, which the IRQ red zone cannot
            // hold beside depth_ok's send.
            __attribute__((noinline)) Verdict reply_reserved(uint32_t me, uint32_t from,
                                                             uint32_t slot)
            {
                if (g_inbound[me][from][slot].live != 0u)
                {
                    return Verdict::STANDING;
                }
                uint32_t owed = 0;
                for (uint32_t i = 0; i < RING_SLOTS; i++)
                {
                    if (g_inbound[me][from][i].pending == Inbound::PENDING_GONE)
                    {
                        owed = owed + 1u;
                    }
                }
                Ring const& calls = ring_for(Class::CALL, me, from);
                for (uint32_t lane = 0; lane < LANES.of[me].count; lane++)
                {
                    Inbox const& ib = inbox_of(Class::CALL, me, from, lane);
                    uint32_t const held = outstanding(ib.taken, calls.tail.v[lane].load());
                    uint32_t replied = 0;
                    for (uint32_t bits = ib.released; bits != 0u; bits = bits & (bits - 1u))
                    {
                        replied = replied + 1u;
                    }
                    if (held > replied)
                    {
                        owed = owed + (held - replied);
                    }
                }
                Ring& rr = ring_for(Class::REPLY, from, me);
                uint32_t head = rr.head.v[0].load();
                // FAR: the peer owns this tail. THE SECOND READER OF IT, and the one that makes
                // the producer's recovery reachable with no answer pending: a node whose every
                // take is refused here has nothing of its own to publish, so a bound taken only
                // at the publication would never be reached.
                uint32_t const tail = rr.tail.v[0].load();
                if (not tail_believed(me, from, rr, head, tail))
                {
                    return Verdict::RESERVE;
                }
                // Subtracted rather than added to `owed`, which a modular count near the top of
                // the range would carry past.
                uint32_t const used = outstanding(head, tail);
                if (used >= RING_SLOTS or (RING_SLOTS - used) <= owed)
                {
                    return Verdict::RESERVE;
                }
                return Verdict::TOOK;
            }
        }

        namespace
        {
            // Release one held slot of a ring this node consumes, answering whether its lane's
            // tail moved. The held run is tail..taken, so a masked index names exactly one of its
            // slots and an index outside it maps past the run rather than into it.
            bool release_on(Class cls, uint32_t me, uint32_t from, uint32_t slot)
            {
                Ring& r = ring_for(cls, me, from);
                Lane const ln = lane_at(cls, me, slot);
                Inbox& ib = inbox_of(cls, me, from, ln.index);
                uint32_t tail = r.tail.v[ln.index].load();
                uint32_t const held = outstanding(ib.taken, tail);
                uint32_t const off = ((slot & RING_MASK) - ln.base - tail) & (ln.slots - 1u);
                if (off >= held)
                {
                    return false;
                }
                ib.released = ib.released | (1u << off);
                uint32_t const was = tail;
                while ((ib.released & 1u) != 0u and tail != ib.taken)
                {
                    ib.released = ib.released >> 1;
                    tail = tail + 1u;
                }
                r.tail.v[ln.index].store(tail);
                return tail != was;
            }

            // A reply slot's release, and the CREDIT RETURN its advance owes (take_reply).
            void reply_release_on(uint32_t me, uint32_t from, uint32_t slot)
            {
                if (release_on(Class::REPLY, me, from, slot))
                {
                    ring_peer(me, from);
                }
            }

            // A reply hold's token: the ring's generation over an index past every record's, so
            // hold_payload and hold_release tell the two kinds apart by the index alone.
            constexpr uint32_t HOLD_REPLY_BASE = RECORD_MAX;
            static_assert(HOLD_REPLY_BASE + RECORD_MAX < RECORD_MASK,
                          "a reply hold's index must stay below the all-ones half as a record's "
                          "does");

            uint32_t reply_hold_of(uint32_t me, uint32_t from, uint32_t slot)
            {
                return record_token(HOLD_REPLY_BASE + record_index(me, from, slot),
                                    g_reply_gen[me][from]);
            }

            // True where a reply reached a parked caller, who then holds its slot.
            bool dispatch_reply(uint32_t me, uint32_t from, ReplyTag const& tag, uint32_t badge,
                                uint32_t len, uint32_t slot, Held held)
            {
                if (endpoint_far_reply_deliver(from, tag, reply_hold_of(me, from, slot), len, badge,
                                               held))
                {
                    return true;
                }
                count_up(me, KOS_AMP_COUNT_REPLY_DROP);
                return false;
            }
        }

        Verdict take_reply(uint32_t from, uint32_t* out_len, uint32_t* out_port,
                           ReplyTag* out_tag, uint32_t* out_badge, uint32_t* out_slot)
        {
            uint32_t const me = self();
            if (not is_peer(from))
            {
                return Verdict::EMPTY;
            }

            Ring& r = ring_for(Class::REPLY, me, from);
            Lane const ln = lane_of(Class::REPLY, me, PORT_REPLY);
            Inbox& ib = inbox_of(Class::REPLY, me, from, ln.index);
            uint32_t const tail = r.tail.v[ln.index].load();
            // FAR: the producer owns this index, and it is NEVER used as one.
            uint32_t const head = r.head.v[ln.index].load();
            uint32_t const unread = outstanding(head, ib.taken);
            if (outstanding(head, tail) == 0u and unread == 0u)
            {
                return Verdict::EMPTY;
            }

            // ONE EXIT PAST THIS POINT, so the credit raise below cannot be reached around.
            Verdict v = Verdict::DEPTH;
            if (depth_ok(Class::REPLY, me, from, r, ln, head, tail))
            {
                v = Verdict::EMPTY;
                if (unread != 0u)
                {
                    uint32_t const at = ib.taken;
                    // The slot index comes from this node's OWN cursor.
                    Slot const& s = r.slot[at & RING_MASK];
                    // ONE LOAD EACH: every clause below spends the snapshot.
                    uint32_t const len = s.len.load();
                    uint32_t const port = s.port.load();
                    v = slot_ok(Class::REPLY, me, ln, len, port);
                    ib.taken = at + 1u;
                    if (v == Verdict::TOOK)
                    {
                        *out_len = len;
                        *out_port = port;
                        *out_tag = s.tag;
                        *out_badge = s.badge.load();
                        *out_slot = at & RING_MASK;
                        count_up(me, KOS_AMP_COUNT_TOOK);
                    }
                    else
                    {
                        (void)release_on(Class::REPLY, me, from, at & RING_MASK);
                    }
                }
            }

            // CREDIT RETURN, whose omission costs liveness and not latency (ampwindow.h). It
            // rings wherever the tail advances: a drop or a resynchronisation here, a release in
            // reply_release_on.
            if (r.tail.v[ln.index].load() != tail)
            {
                ring_peer(me, from);
            }
            return v;
        }

        void release_call(uint32_t from, uint32_t slot)
        {
            uint32_t const me = self();
            if (not is_peer(from))
            {
                return;
            }
            if (release_on(Class::CALL, me, from, slot))
            {
                ring_peer(me, from);
            }
        }

        void release_reply(uint32_t from, uint32_t slot)
        {
            uint32_t const me = self();
            if (not is_peer(from))
            {
                return;
            }
            reply_release_on(me, from, slot);
        }

        uint32_t call_ring_room(uint32_t to, uint32_t lane, uint32_t* out_tail)
        {
            *out_tail = 0u;
            if (not is_peer(to) or lane >= LANES.of[to].count)
            {
                return ROOM_REFUSED;
            }
            uint32_t const slots = LANES.of[to].slots;
            Ring const& r = ring_for(Class::CALL, to, self());
            // FAR: the consumer owns the tail, and it is compared, never spent.
            uint32_t const tail = r.tail.v[lane].load();
            *out_tail = tail;
            uint32_t const used = outstanding(r.head.v[lane].load(), tail);
            if (used > slots)
            {
                return ROOM_REFUSED;
            }
            return slots - used;
        }

        Verdict take_call(uint32_t from, uint32_t lane, uint32_t* out_len, uint32_t* out_port,
                          ReplyTag* out_tag, uint32_t* out_badge, uint32_t* out_slot)
        {
            uint32_t const me = self();
            if (not is_peer(from) or lane >= LANES.of[me].count)
            {
                return Verdict::EMPTY;
            }

            Ring& r = ring_for(Class::CALL, me, from);
            uint32_t const slots = LANES.of[me].slots;
            Lane const ln = {lane, lane * slots, slots};
            Inbox& ib = inbox_of(Class::CALL, me, from, lane);
            uint32_t const tail = r.tail.v[lane].load();
            uint32_t const head = r.head.v[lane].load();
            if (not depth_ok(Class::CALL, me, from, r, ln, head, tail))
            {
                return Verdict::DEPTH;
            }

            // Held plus unread is the far head over this node's tail, which the depth clause
            // above bounds at the lane's width: a lane with every slot held has nothing unread.
            if (outstanding(head, ib.taken) == 0u)
            {
                return Verdict::EMPTY;
            }
            uint32_t const at = ib.taken;
            uint32_t const slot = lane_slot(ln, at);
            Slot const& s = r.slot[slot];
            uint32_t const len = s.len.load();
            uint32_t const port = s.port.load();
            Verdict const v = slot_ok(Class::CALL, me, ln, len, port);
            if (v != Verdict::TOOK)
            {
                // UNCONDITIONALLY, and ahead of the reserve below: a malformed slot owes no
                // reply, so it may hold no record.
                ib.taken = at + 1u;
                release_call(from, slot);
                return v;
            }
            // AFTER the verdict, because only a TOOK owes a reply. The cursor has NOT moved and
            // must not: a refusal that advanced it would skip this call for good.
            Verdict const admitted = reply_reserved(me, from, slot);
            // A stopped node drains no answer, so its ring never has the slot reserved here.
            if (admitted != Verdict::TOOK
                and not (admitted == Verdict::RESERVE and endpoint_far_node_stopped(from)))
            {
                count_up(me, KOS_AMP_COUNT_REPLY_RESERVE);
                return admitted;
            }
            ib.taken = at + 1u;
            *out_len = len;
            *out_port = port;
            *out_tag = s.tag;
            *out_badge = s.badge.load();
            *out_slot = slot;
            count_up(me, KOS_AMP_COUNT_TOOK);
            return Verdict::TOOK;
        }

        namespace
        {
            // THE ANSWERS A REFUSED PUBLICATION DEFERRED. What is retained is the obligation and
            // never the payload: an empty PORT_REPLY says "no answer", as true now as at the
            // refusal, and a deferred refusal is still one.
            //
            // A refusal here is not counted again: the answer's bytes were counted lost once.
            //
            // AND THE OBLIGATION EXPIRES AT DEFER_PASSES (ampwindow.h): at the bound the slot
            // goes back and the record dies UNANSWERED, which writes no far index and leaves
            // the peer's own unread answers alone.
            void answer_deferred(uint32_t me, uint32_t from)
            {
                for (uint32_t i = 0; i < RING_SLOTS; i++)
                {
                    Inbound& r = g_inbound[me][from][i];
                    if (r.pending == Inbound::PENDING_NONE)
                    {
                        continue;
                    }
                    if (answer(from, r.tag, r.word, nullptr, 0u) != Sent::OK)
                    {
                        r.defers = static_cast<uint8_t>(r.defers + 1u);
                        if (r.defers < DEFER_PASSES)
                        {
                            // RETURN AND NOT CONTINUE: every record of this pair publishes into
                            // the one ring ring_for(REPLY, from, me) names, so a refusal here
                            // refuses the rest this pass too and walking on would spend their
                            // strikes on a verdict already known.
                            return;
                        }
                    }
                    uint32_t const slot = r.slot;
                    bool const gone = r.pending == Inbound::PENDING_GONE;
                    record_drop(r);
                    // NO RELEASE FOR AN ABANDONED RUN. release_call spends a MASKED index
                    // against the run that stands NOW, so once a resynchronisation has moved
                    // the run, that index names a later wrap's call whose own reply is owed.
                    if (not gone)
                    {
                        release_call(from, slot);
                    }
                }
            }
        }

        namespace
        {
            // In a shared image node 0 alone does, and the far waits are its own: no lock keeps another core off them.
            bool runs_kernel(uint32_t node)
            {
                return not KICKOS_AMP_SHARED_IMAGE or node == 0u;
            }

            void stops_hear(uint32_t me)
            {
                if (not runs_kernel(me))
                {
                    return;
                }
                for (uint32_t from = 0; from < NODE_MAX; from++)
                {
                    if (from == me)
                    {
                        continue;
                    }
                    uint32_t const notice = ring_for(Class::REPLY, me, from).head.stopped.load();
                    if (notice == NODE_STOPPED)
                    {
                        kickos_amp_node_stopped(from);
                    }
                    else if (notice == NODE_ABSENT)
                    {
                        endpoint_far_node_absent(from);
                    }
                }
            }
        }

        void absent_tell(uint32_t node)
        {
            for (uint32_t to = 0; to < NODE_MAX; to++)
            {
                if (to != node)
                {
                    ring_for(Class::REPLY, to, node).head.stopped.store(NODE_ABSENT);
                }
            }
        }

        void stop_tell(void)
        {
            uint32_t const me = self();
            // Ahead of the notice: a peer takes over a register this node was writing.
            arch_ipi_fence();
            for (uint32_t to = 0; to < NODE_MAX; to++)
            {
                if (to == me)
                {
                    continue;
                }
                auto& notice = ring_for(Class::REPLY, to, me).head.stopped;
                // A ring below that faults comes back here through the panic it makes, which has to print.
                if (notice.load() == NODE_STOPPED)
                {
                    return;
                }
                notice.store(NODE_STOPPED);
            }
            for (uint32_t to = 0; to < NODE_MAX; to++)
            {
                if (to != me)
                {
                    ring(to);
                }
            }
        }

        void node_service(Held held)
        {
            uint32_t const me = self();
            count_up(me, KOS_AMP_COUNT_SERVICED);
            ring_hold(me);

            // AHEAD OF THE REPLIES: a peer publishes nothing after its notice, so the drain below
            // finds every answer it gave, and what is still parked after it is owed none.
            stops_hear(me);

            // BOUNDED BOTH WAYS. This body runs with this core's interrupts masked, so a peer
            // refilling its ring as the tail advances would otherwise keep the core in the
            // handler indefinitely, and a malformed slot is dropped and counted, so refusals
            // are not an exit either. What the bounds give up is nothing: a publication made
            // after this call started rings the doorbell itself, and the raise is latched while
            // the handler runs, so the next entry takes it.
            //
            // The REPLY ring first, and that order is the contract: a reply wakes a parked
            // caller and waits on no service thread, so a burst of inbound calls may not
            // delay one.
            uint32_t done = 0;
            for (uint32_t from = 0; from < NODE_MAX and done < SERVICE_PER_CALL; from++)
            {
                if (from == me)
                {
                    continue;
                }
                for (uint32_t i = 0; i < SERVICE_PER_SENDER and done < SERVICE_PER_CALL; i++)
                {
                    uint32_t len = 0;
                    uint32_t port = PORT_MAX;
                    uint32_t slot = 0;
                    ReplyTag tag = {};
                    uint32_t badge = KOS_BADGE_NONE;
                    Verdict const v = take_reply(from, &len, &port, &tag, &badge, &slot);
                    if (v == Verdict::EMPTY or v == Verdict::DEPTH)
                    {
                        break;
                    }
                    done++;
                    if (v != Verdict::TOOK)
                    {
                        continue;
                    }
                    // A reply no caller lands is released here, or the tail never moves past it.
                    if (not dispatch_reply(me, from, tag, badge, len, slot, held))
                    {
                        reply_release_on(me, from, slot);
                    }
                }
            }

            // BETWEEN THE TWO DRAINS. After the replies, whose drain frees the slot a deferred
            // answer needs; before the calls, whose admission the call slot it gives back pays.
            for (uint32_t from = 0; from < NODE_MAX; from++)
            {
                if (from == me)
                {
                    continue;
                }
                answer_deferred(me, from);
            }

            // A lane's worth per lane per sender, which sums to no more than SERVICE_PER_SENDER.
            // RESERVE names the pair's one reply ring, so it ends that sender's every lane.
            done = 0;
            for (uint32_t from = 0;
                 not g_calls_held.of[me] and from < NODE_MAX and done < SERVICE_PER_CALL; from++)
            {
                if (from == me)
                {
                    continue;
                }
                bool reserved = false;
                Lanes const& lanes = LANES.of[me];
                for (uint32_t lane = 0; lane < lanes.count and not reserved; lane++)
                {
                    for (uint32_t i = 0; i < lanes.slots and done < SERVICE_PER_CALL; i++)
                    {
                        uint32_t len = 0;
                        uint32_t port = PORT_MAX;
                        uint32_t slot = 0;
                        ReplyTag tag = {};
                        uint32_t badge = KOS_BADGE_NONE;
                        Verdict const v = take_call(from, lane, &len, &port, &tag, &badge, &slot);
                        if (v == Verdict::RESERVE)
                        {
                            reserved = true;
                            break;
                        }
                        if (v == Verdict::EMPTY or v == Verdict::DEPTH or v == Verdict::STANDING)
                        {
                            break;
                        }
                        done++;
                        if (v != Verdict::TOOK)
                        {
                            continue;
                        }
                        if (not dispatch_call(me, from, port, tag, badge, len, slot, held))
                        {
                            release_call(from, slot);
                        }
                    }
                }
            }

            ring_flush(me);
        }

        uint32_t inbound_seat(uint32_t from, uint32_t slot, ReplyTag const& tag, uint32_t badge)
        {
            uint32_t const me = self();
            if (not is_peer(from))
            {
                return FAR_RECORD_NONE;
            }
            Inbound& r = g_inbound[me][from][slot & RING_MASK];
            if (r.live != 0u)
            {
                return FAR_RECORD_NONE;
            }
            r.tag = tag;
            r.badge = badge;
            r.from = static_cast<uint8_t>(from);
            r.slot = static_cast<uint8_t>(slot & RING_MASK);
            r.live = 1u;
            r.word = KOS_BADGE_NONE;
            // The generation is not touched here: it counts deaths, so a seat inherits the
            // count the last death left, which a holder of the dead record does not carry.
            return record_token(record_index(me, from, slot), static_cast<uint16_t>(r.gen));
        }

        Inbound const* inbound_at(uint32_t token)
        {
            return record_of(token);
        }

        kos_reply_t inbound_take(uint32_t token, uint8_t taker)
        {
            Inbound* const r = record_of(token);
            if (r == nullptr)
            {
                return KOS_REPLY_NONE;
            }
            r->taker = taker;
            return record_address(token_index(token) - record_index(self(), 0u, 0u), *r);
        }

        uint32_t inbound_of(kos_reply_t reply_to, uint8_t* taker)
        {
            uint32_t const at = static_cast<uint8_t>(reply_to >> ADDRESS_INDEX_SHIFT);
            if (at >= NODE_RECORDS)
            {
                return FAR_RECORD_NONE;
            }
            uint32_t const index = record_index(self(), 0u, 0u) + at;
            Inbound const& r = (&g_inbound[0][0][0])[index];
            if (r.taker == 0u or record_address(at, r) != reply_to)
            {
                return FAR_RECORD_NONE;
            }
            *taker = r.taker;
            return record_token(index, static_cast<uint16_t>(r.gen));
        }

        uint32_t inbound_owed_by(uint8_t taker)
        {
            uint32_t const first = record_index(self(), 0u, 0u);
            for (uint32_t index = first; index < first + NODE_RECORDS; index++)
            {
                Inbound const& r = (&g_inbound[0][0][0])[index];
                if (r.taker == taker)
                {
                    return record_token(index, static_cast<uint16_t>(r.gen));
                }
            }
            return FAR_RECORD_NONE;
        }

        void inbound_forget(uint32_t token)
        {
            Inbound* const r = record_of(token);
            if (r == nullptr)
            {
                return;
            }
            record_drop(*r);
        }

        namespace
        {
            void inbound_answer(uint32_t token, uint32_t word, void const* payload, uint32_t len)
            {
                Inbound* const r = record_of(token);
                if (r == nullptr)
                {
                    // A resynchronisation ate this record: the masked index it carried names a
                    // later wrap's call by now, whose reply is still owed.
                    return;
                }
                uint32_t const from = r->from;
                uint32_t const slot = r->slot;
                ReplyTag const tag = r->tag;
                uint32_t const me = self();
                ring_hold(me);
                Sent const sent = answer(from, tag, word, payload, len);
                if (sent == Sent::OK)
                {
                    record_drop(*r);
                    release_call(from, slot);
                }
                ring_flush(me);
                if (sent == Sent::OK)
                {
                    return;
                }
                // NOT REACHABLE IN A LIVE PARTITION: the take reserved a slot in this very ring
                // for this answer and every reply since has spent one reservation for one slot,
                // so the room cannot have gone. What reaches this is a peer whose reply tail
                // regressed under the reservation. The answer's BYTES are lost with no path
                // holding an address to remake them for, and this is what tells that loss apart
                // from a caller's own refused call, KOS_AMP_COUNT_SEND_REFUSED.
                count_up(self(), KOS_AMP_COUNT_REPLY_UNSENT);
                // THE OBLIGATION OUTLIVES THE ANSWER. The token dies here as on the sent path, so
                // no holder answers twice; the record stays live and pending, which holds its
                // call slot back and keeps a later call off the same masked slot, and
                // node_service publishes an empty answer for it once the producer's own strike
                // bound has made that ring believable.
                record_defer(*r, Inbound::PENDING_HELD, word);
            }
        }

        void inbound_reply(uint32_t token, void const* payload, uint32_t len)
        {
            inbound_answer(token, KOS_BADGE_NONE, payload, len);
        }

        void inbound_refuse(uint32_t token)
        {
            inbound_answer(token, REPLY_REFUSED, nullptr, 0u);
        }

        void inbound_fault(uint32_t token)
        {
            inbound_answer(token, REPLY_FAULTED, nullptr, 0u);
        }

        void inbound_withdraw(uint32_t token)
        {
            Inbound* const r = record_of(token);
            if (r == nullptr)
            {
                return;
            }
            uint32_t const from = r->from;
            uint32_t const slot = r->slot;
            record_drop(*r);
            release_call(from, slot);
        }

        bool call_withdrawn(uint32_t token)
        {
            Inbound const* const r = record_of(token);
            if (r == nullptr)
            {
                return false;
            }
            return ring_for(Class::CALL, self(), r->from).slot[r->slot].withdrawn.load() != 0u;
        }

        uint32_t call_head(uint32_t to, uint32_t lane)
        {
            if (not is_peer(to) or lane >= LANES.of[to].count)
            {
                return 0u;
            }
            return ring_for(Class::CALL, to, self()).head.v[lane].load();
        }

        void call_withdraw(uint32_t to, uint32_t lane, uint32_t at)
        {
            if (not is_peer(to) or lane >= LANES.of[to].count)
            {
                return;
            }
            uint32_t const slots = LANES.of[to].slots;
            Ring& r = ring_for(Class::CALL, to, self());
            // FAR: the consumer owns the tail. Only this node publishes into the lane and it holds
            // its lock here, so a slot still outstanding cannot be published again under the store.
            uint32_t const tail = r.tail.v[lane].load();
            if (at - tail >= slots)
            {
                return;
            }
            Lane const ln = {lane, lane * slots, slots};
            r.slot[lane_slot(ln, at)].withdrawn.store(1u);
            ring_peer(self(), to);
        }

        void const* hold_payload(uint32_t hold)
        {
            uint32_t index = token_index(hold);
            Class cls = Class::CALL;
            if (index >= HOLD_REPLY_BASE)
            {
                index = index - HOLD_REPLY_BASE;
                cls = Class::REPLY;
            }
            if (index >= RECORD_MAX)
            {
                return nullptr;
            }
            uint32_t const me = index / (NODE_MAX * RING_SLOTS);
            uint32_t const from = (index / RING_SLOTS) % NODE_MAX;
            if (from == me)
            {
                return nullptr;
            }
            return ring_for(cls, me, from).slot[index % RING_SLOTS].payload;
        }

        bool hold_live(uint32_t hold)
        {
            uint32_t const index = token_index(hold);
            if (index < HOLD_REPLY_BASE)
            {
                return record_of(hold) != nullptr;
            }
            uint32_t const at = index - HOLD_REPLY_BASE;
            if (at >= RECORD_MAX)
            {
                return false;
            }
            uint32_t const me = at / (NODE_MAX * RING_SLOTS);
            uint32_t const from = (at / RING_SLOTS) % NODE_MAX;
            if (me != self() or from == me or token_gen(hold) != g_reply_gen[me][from])
            {
                return false;
            }
            Inbox const& ib = inbox_of(Class::REPLY, me, from, 0u);
            uint32_t const tail = ring_for(Class::REPLY, me, from).tail.v[0].load();
            uint32_t const off = ((at % RING_SLOTS) - tail) & RING_MASK;
            return off < outstanding(ib.taken, tail) and (ib.released & (1u << off)) == 0u;
        }

        void hold_release(uint32_t hold)
        {
            uint32_t const index = token_index(hold);
            if (index < HOLD_REPLY_BASE)
            {
                inbound_reply(hold, nullptr, 0u);
                return;
            }
            uint32_t const at = index - HOLD_REPLY_BASE;
            if (at >= RECORD_MAX)
            {
                return;
            }
            uint32_t const me = at / (NODE_MAX * RING_SLOTS);
            uint32_t const from = (at / RING_SLOTS) % NODE_MAX;
            // A hold the ring's generation has moved past names a later wrap's reply.
            if (from == me or token_gen(hold) != g_reply_gen[me][from])
            {
                return;
            }
            reply_release_on(me, from, at % RING_SLOTS);
        }

        void window_init(void)
        {
            // Masked from the first store: this node's own doorbell handler reads what is seated
            // below.
            IrqLock lock;
            uint32_t const me = self();
            g_calls_held.of[me] = true;

            // This node's row and no other's. The tail is the only per-node field not already
            // at its identity here, and it lives in the region every node writes: a warm start
            // can present a non-zero one, and adopting it is what stops this node handing out
            // a slot the peer still believes outstanding.
            for (unsigned cls = 0; cls < static_cast<unsigned>(Class::CLASS_MAX); cls++)
            {
                for (uint32_t from = 0; from < NODE_MAX; from++)
                {
                    if (from == me)
                    {
                        continue;
                    }
                    Ring const& r = ring_for(static_cast<Class>(cls), me, from);
                    for (uint32_t lane = 0; lane < LANE_MAX; lane++)
                    {
                        Inbox& ib = inbox_of(static_cast<Class>(cls), me, from, lane);
                        ib.taken = r.tail.v[lane].load();
                        ib.released = 0u;
                    }
                }
            }

            // The peer's half of the bring-up pairing: a sender that found this node unseatable
            // published anyway and skipped only the raise, so what it sent is in a ring with no
            // notice coming. The fence is required and is NOT the one the seating store
            // carries: seating then reading is a store then a load on both sides, and without a
            // full barrier on each the two may both read the older value.
            arch_ipi_fence();
            node_service(lock);
        }

        void calls_open(void)
        {
            {
                IrqLock lock;
                g_calls_held.of[self()] = false;
                node_service(lock);
            }
            // A node that stopped before this one booted.
            endpoint_far_stopped_say();
        }
    }
}

extern "C" void kickos_amp_node_service(void)
{
    {
        ::kickos::IrqLock lock;
#if KICKOS_AMP_CLOCK_SHARED
        ::kickos::realtime_rekey(lock);
#endif
        ::kickos::amp::node_service(lock);
        // Not inside node_service: the IRQ red zone does not hold both frames. Inert on a node that
        // runs no kernel, whose wait table is zeroed.
        ::kickos::endpoint_far_send_wake(lock);
        uint32_t const me = ::kickos::amp::self();
        ::kickos::amp::ring_hold(me);
        if (::kickos::amp::runs_kernel(me))
        {
            ::kickos::endpoint_far_stopped_abort(lock);
        }
        ::kickos::endpoint_far_held_withdrawn(lock);
        ::kickos::amp::ring_flush(me);
    }
    if (::kickos::amp::runs_kernel(::kickos::amp::self()))
    {
        ::kickos::endpoint_far_stopped_say();
    }
}

#if KICKOS_AMP_OWN_IMAGE
extern "C" void kickos_amp_stop_tell(void)
{
    ::kickos::amp::stop_tell();
}

extern "C" int kickos_amp_peer_runs(void)
{
    using namespace ::kickos::amp;
    // Between this node's own notice and the load of a peer's: of two nodes that stop at once, one
    // at least finds the other stopped.
    arch_ipi_fence();
    uint32_t const me = self();
    for (uint32_t node = 0; node < NODE_MAX; node++)
    {
        if (node != me and counts(node).of[KOS_AMP_COUNT_SERVICED].load() != 0u
            and ring_for(Class::REPLY, me, node).head.stopped.load() != NODE_STOPPED)
        {
            return 1;
        }
    }
    return 0;
}
#endif

#endif
