// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The AMP shared window: the memory one node writes and another reads, and the validation
// the reading node owes it.
//
// EVERY FIELD BELOW COMMENTED `far` IS ANOTHER NODE'S WRITING AND IS UNTRUSTED INPUT. No
// index read out of the window is ever used as an index, and no length read out of it is used
// as a length before it is bounded. BOTH SIDES VALIDATE: the consumer reads a head the
// producer owns, and the producer reads a tail the consumer owns.
//
// Every node must see the window's bytes with no cache maintenance: nothing here cleans or
// invalidates a line. The build maps the whole region cached where the chip file states the nodes'
// cores coherent, else normal non-cacheable on every node (kickos_amp_window_type,
// cmake/amp_share.cmake). So no exclusive access and no read-modify-write either: each word has one
// writer, and kickos::Atomic offers a load and a store alone.
//
// NOT AN ISOLATION BOUNDARY BETWEEN KERNELS. What a node can reach of a peer's own RAM is the
// port's: some leave the peer's slice unmapped, rv64 also shuts it out in the PMP, others do
// neither. The window itself is writable by every node, so a compromised peer kernel can rewrite
// any ring in it, a third node's stop notice included. The validation below defends a node against
// a MALFORMED peer, never a hostile one.

#ifndef KICKOS_AMPWINDOW_H
#define KICKOS_AMPWINDOW_H

#include <stdint.h>

#include <kickos/arch/arch.h>
#include <kickos/instance_local.h>

#include <kickos/config/amp_ports.h>
#include <kickos/sys/abi.h>
#include <kickos/sys/atomic.h>
#include <kickos/held.h>

#if KICKOS_AMP_NODE

namespace kickos
{
    namespace amp
    {
        // The PARTITION's width, which is not how many cores this image drives: an own-image
        // node drives one and still names every peer it can reach.
        constexpr uint32_t NODE_MAX = KICKOS_AMP_NODES;
        static_assert(NODE_MAX <= 32,
                      "a node mask is 32 bits wide, as the doorbell's core mask is");
#if KICKOS_AMP_SHARED_IMAGE
        static_assert(NODE_MAX >= KICKOS_NUM_CORES,
                      "one image drives every node under this posture, so a core it drives "
                      "that the partition does not name would index past the window");
#else
        static_assert(KICKOS_AMP_NODE_ID < NODE_MAX,
                      "this image is built as a node its own partition does not hold");
        static_assert(KICKOS_NUM_CORES == 1,
                      "an own-image node drives one core: a count above it names peers this "
                      "image does not launch");
#endif

        // WHICH NODE THIS IMAGE IS, and the only site that answers it.
        inline uint32_t self(void)
        {
#if KICKOS_AMP_SHARED_IMAGE
            return arch_cpu_id();
#else
            return KICKOS_AMP_NODE_ID;
#endif
        }

        // The partition's port list, in the order the kernel seats it into root's table. AN
        // ENTRY'S POSITION IS ITS CAPABILITY INDEX, so reordering renumbers every constant
        // derived from it. Both nodes of a crossing read the same entry and derive opposite
        // roles: node == self() binds a local endpoint, any other node is a far endpoint.
        constexpr uint32_t PORT_COUNT = KICKOS_AMP_PORT_COUNT;
        constexpr uint8_t PORT_NODE[PORT_COUNT] = {KICKOS_AMP_PORT_NODE_LIST};
        constexpr uint8_t PORT_PORT[PORT_COUNT] = {KICKOS_AMP_PORT_PORT_LIST};

        // The node the seating runs for, as a build constant. Asserted equal to self() where
        // the seating happens: under the shared image self() is a core register, this is not.
        constexpr uint32_t SELF_NODE = KICKOS_AMP_SELF_NODE;

        constexpr uint32_t RING_SLOTS = KOS_AMP_RING_SLOTS;
        static_assert((RING_SLOTS & (RING_SLOTS - 1u)) == 0u,
                      "RING_SLOTS must be a power of two");

        constexpr uint32_t SLOT_BYTES = KOS_EP_MSG_MAX;

        // WHAT ONE SERVICE CALL WILL DO, per sender and across every sender. node_service
        // runs inside the masked doorbell handler, so an unbounded drain is a peer keeping
        // this core in the handler for as long as it keeps publishing. One ring's worth per
        // sender empties a ring that was full on entry; anything past that was published
        // AFTER entry and carries a doorbell raise of its own.
        constexpr uint32_t SERVICE_PER_SENDER = RING_SLOTS;
        constexpr uint32_t SERVICE_PER_CALL = RING_SLOTS * (NODE_MAX - 1u);

        // Consecutive incredible far indices on ONE ring before the index THIS NODE OWNS is
        // resynchronised to it: the far HEAD at a consumer, the far TAIL at the producer of a
        // reply ring. Neither refusal advances anything, so without a bound the ring stays
        // dead for the life of the image; the resynchronisation loses whatever that ring held
        // and is counted, and the far index it takes is still only ever spent modulo
        // RING_SLOTS.
        //
        // THE PRODUCER'S HALF IS THE REPLY RING'S ALONE. A refused CALL reaches an application
        // that can act on it, so a wedged call ring costs no caller its answer; discarding an
        // outstanding call would strand a caller nothing on this node can then answer.
        constexpr uint32_t DEPTH_STRIKES = 4u;

        // Service passes ONE DEFERRED ANSWER may hold its call slot for before the obligation
        // is abandoned: the slot goes back to the peer and the record dies (answer_deferred).
        // AN EXACTLY FULL REPLY RING REACHES NO STRIKE ABOVE, that outstanding count being one
        // a well-formed consumer presents, so a node holding an answer for such a ring can
        // move neither index and the pair is dead for the life of the image without this.
        //
        // Distinct from DEPTH_STRIKES and not its value by inheritance: that one destroys a
        // ring's contents, so it may only fire on a reading no well-formed side could have
        // produced; this touches no far index and abandons one obligation of this node's own.
        //
        // FOUR BECAUSE A LIVE PEER NEEDS ONE: its callers land a full reply ring once its
        // drain wakes them, and each release that frees a slot rings this node, so the rest is
        // margin for a peer whose callers or doorbell sit behind a masked region of its own. A
        // pass is any doorbell THIS node takes, so above two nodes an unrelated peer's traffic
        // spends the budget too.
        //
        // PER RECORD, so the held run is back within RING_SLOTS * DEFER_PASSES passes at worst.
        constexpr uint32_t DEFER_PASSES = 4u;

        // A53 line size (DDI 0500J section 2.1). Too low costs sharing: the two indices below
        // have one writer each and different owners.
        constexpr uint32_t LINE_BYTES = 64u;

        // The window layer's own port, which every node mints and no node binds, and the width
        // of the mint mask. Every other port is the partition's (PORT_NODE above).
        enum : uint32_t
        {
            PORT_REPLY = KOS_AMP_PORT_REPLY,
            PORT_MAX = 32u // the mint is a 32-bit mask, so this is its width
        };

        // Which ring of the ordered pair. The two are reclaimed differently and cannot be one:
        // a CALL slot is this node's record of the caller until the reply is sent, a REPLY slot
        // is released once its caller has landed it, which waits on no service. Merged, a node's
        // parked callers fill the ring toward them with the peer's un-replied calls and the reply
        // that would free them finds no slot.
        enum class Class : uint8_t
        {
            CALL = 0,
            REPLY,
            CLASS_MAX
        };

        // What one receive found. Every refusal but RESERVE names WHICH untrusted field was
        // malformed; RESERVE names this node's own reply ring and no field at all, and is
        // separate from EMPTY because a ring holding unread calls is not an empty one.
        enum class Verdict : uint8_t
        {
            EMPTY = 0, // the producer has published nothing this node has not taken
            TOOK,      // one message taken, its header copied out
            DEPTH,     // the far head names more outstanding slots than the ring holds
            LENGTH,    // the far length exceeds one slot
            PORT,      // the far port names nothing this node minted
            CLASS,     // a message of the other class: a reply on the call ring, or the reverse
            RESERVE,   // no slot is free in the reply ring this call's reply would have to use
            STANDING   // the slot's previous record still stands, so none could be seated for it
        };

        enum class Sent : uint8_t
        {
            OK = 0,
            FULL,   // every slot is outstanding
            DEPTH,  // the far tail names more outstanding slots than the ring holds
            LENGTH, // the caller's own length exceeds one slot
            NODE,   // the target names no node this image drives
            PORT    // the target port is outside the mint width, or no lane of the ring
        };

        // A caller's reply route, carried across and handed straight back: its Thread::call_id in
        // two halves. Neither field is ever spent as an index or a length here, which is the whole
        // of why an unvalidated one may cross.
        //
        // A peer that REPLAYS the tag of a call still open answers it, and always will: the
        // validation defends a node against a MALFORMED peer and not a hostile one.
        struct ReplyTag
        {
            uint32_t thread; // far: the caller's slot, and the low bits of its count of calls
            uint32_t seq;    // far: the high bits of that count, and REPLY_SEND
        };

        // A SEND's route, in the one bit of the count the tag gives up: the calling node's writing,
        // read by the serving node's landing alone, which then discloses no reply address and
        // answers the record with the count its receiver took. A malformed peer flipping it costs
        // its own caller alone.
        constexpr uint32_t REPLY_SEND = 1u << 31;

        constexpr ReplyTag reply_tag(kos_reply_t call_id)
        {
            return ReplyTag{static_cast<uint32_t>(call_id),
                            static_cast<uint32_t>(call_id >> 32) & ~REPLY_SEND};
        }

        // ATOMIC BECAUSE A TAKE VALIDATES THEM AND THEN SPENDS THEM, and a producer that
        // rewrites a slot it wrongly believes free may land between the two: a plain field lets
        // the compiler re-load one, so the length that bounds the copy need not be the length
        // that was bounded. RELAXED: the ordering that publishes a slot is the head index's
        // release, not these. A take loads each ONCE
        // (tests/static/check_amp_slot_snapshot.sh) and spends only that snapshot.
        //
        // `tag` is two words and cannot be one atomic; it is spent by nothing here, so a torn
        // one is handed back torn and refused at the calling node's own clause.
        struct Slot
        {
            Atomic<uint32_t, Order::RELAXED> len;  // far: payload bytes, bounded before any copy
            Atomic<uint32_t, Order::RELAXED> port; // far: bounded against this node's own mint
            ReplyTag tag; // far: handed back to the taker, spent by nothing in this file
            // far: on a call, the badge of the sender's capability, delivered to the receiver as
            // it stands; on a reply, KOS_BADGE_NONE for an answer, or a REPLY_* word.
            Atomic<uint32_t, Order::RELAXED> badge;
            // far: set by the producer on a call slot still outstanding whose caller left, and
            // cleared by its publication. RELAXED: the doorbell raised after the set, which
            // orders what precedes it, and the head index after the clear are what publish it.
            Atomic<uint32_t, Order::RELAXED> withdrawn;
            uint8_t payload[SLOT_BYTES];
        };

        // A reply's badge where the call's port has no receiver: its caller is answered
        // -KOS_ECONNREFUSED. A word no REPLY_* constant names reads as an answer.
        constexpr uint32_t REPLY_REFUSED = 1u;
        static_assert(REPLY_REFUSED != KOS_BADGE_NONE, "a refusal is not an answer");
        // A reply's badge where the answer's bytes could not be read, or the request's could not
        // be landed: its caller is answered -KOS_EFAULT, as the local rendezvous answers both ends
        // of a refused copy.
        constexpr uint32_t REPLY_FAULTED = 2u;
        static_assert(REPLY_FAULTED != KOS_BADGE_NONE and REPLY_FAULTED != REPLY_REFUSED,
                      "a fault is neither an answer nor a refusal");
        // A reply's badge where the receiver the call met took no metadata: the caller is answered
        // -KOS_ENOTSUP, as a local one is.
        constexpr uint32_t REPLY_NO_CALLS = 3u;

        // A CALL ring is split into LANES, one per port the partition names its receiving node,
        // each owning an equal power-of-two run of the ring's slots with a head and a tail of its
        // own. Reclamation is in order within a lane only, so a port whose receiver keeps every
        // slot of its lane holds no other port's. A REPLY ring is one lane of every slot.
        constexpr uint32_t LANE_MAX = RING_SLOTS;

        // The ports a call ring toward `node` carries, bit n for port n.
        constexpr uint32_t call_ports(uint32_t node)
        {
            uint32_t mask = 0u;
            for (uint32_t i = 0; i < PORT_COUNT; i++)
            {
                if (PORT_NODE[i] == node and PORT_PORT[i] < PORT_MAX)
                {
                    mask = mask | (1u << PORT_PORT[i]);
                }
            }
            return mask & ~(1u << PORT_REPLY);
        }

        constexpr uint32_t lane_count(uint32_t node)
        {
            uint32_t n = 0;
            for (uint32_t bits = call_ports(node); bits != 0u; bits = bits & (bits - 1u))
            {
                n++;
            }
            return n;
        }

        // The slots of each lane of the call ring toward `node`, 0 for a node serving no port.
        constexpr uint32_t lane_slots(uint32_t node)
        {
            if (lane_count(node) == 0u)
            {
                return 0u;
            }
            uint32_t slots = 1u;
            while (slots * 2u <= RING_SLOTS / lane_count(node))
            {
                slots = slots * 2u;
            }
            return slots;
        }

        constexpr bool lanes_fit()
        {
            for (uint32_t node = 0; node < NODE_MAX; node++)
            {
                if (lane_count(node) > LANE_MAX)
                {
                    return false;
                }
            }
            return true;
        }
        static_assert(lanes_fit(), "a node of the partition serves more ports than its call "
                                   "ring has slots: one slot per port is the least share");

        // One lane of a ring: which of its head and tail words, its first slot and its width.
        // `slots` is 0 for a port the ring carries no lane for.
        struct Lane
        {
            uint32_t index;
            uint32_t base;
            uint32_t slots;
        };

        // The lane of the `cls` ring toward `to` that `port` publishes on.
        constexpr Lane lane_of(Class cls, uint32_t to, uint32_t port)
        {
            if (cls == Class::REPLY)
            {
                return Lane{0u, 0u, RING_SLOTS};
            }
            if (to >= NODE_MAX or port >= PORT_MAX or (call_ports(to) & (1u << port)) == 0u)
            {
                return Lane{0u, 0u, 0u};
            }
            uint32_t index = 0;
            for (uint32_t below = call_ports(to) & ((1u << port) - 1u); below != 0u;
                 below = below & (below - 1u))
            {
                index++;
            }
            return Lane{index, index * lane_slots(to), lane_slots(to)};
        }

        // lane_of for a node and port known only at run time.
        Lane lane_for(Class cls, uint32_t to, uint32_t port);

        struct alignas(LINE_BYTES) Index
        {
            Atomic<uint32_t, Order::ACQUIRE | Order::RELEASE> v[LANE_MAX]; // one per lane
            // far: NODE_STOPPED once the producer's kernel has stopped for good, NODE_ABSENT where the
            // producer was never loaded, on the head of a reply ring alone. In the head's line because a
            // drain reads that line anyway.
            Atomic<uint32_t, Order::ACQUIRE | Order::RELEASE> stopped;
        };
        static_assert(sizeof(Index) == LINE_BYTES, "the stop notice must fit the head's own line");

        // Any other word is no notice, so a stray write does not stop a node.
        constexpr uint32_t NODE_STOPPED = 0x53544F50u;
        constexpr uint32_t NODE_ABSENT = 0x474F4E45u;

        // ONE ring per ORDERED PAIR of nodes: one inbox shared by every sender would put
        // several producers on one head, and moving that head needs a read-modify-write.
        struct Ring
        {
            Index head; // the producer's; far on the receive side
            Index tail; // the consumer's; far on the send side
            Slot slot[RING_SLOTS];
        };

        // [class][receiver][sender], the senders being the receiver's peers in node order: a node
        // has no ring to itself.
        struct Window
        {
            Ring inbox[static_cast<unsigned>(Class::CLASS_MAX)][NODE_MAX][NODE_MAX - 1u];
        };
        static_assert(NODE_MAX > 1u, "a partition of one node has no peer to hold a ring for");

        // The sender's identity is the RING it wrote; no field in the window claims a sender.
        // `to` and `from` must differ.
        Ring& ring_for(Class cls, uint32_t to, uint32_t from);

        // Bind a port of THIS node to one of its own endpoints, so a call arriving on it
        // reaches a thread. Static: no capability authorises the crossing. A port bound
        // to nothing is not an error: the window layer refuses every call arriving on it.
        void port_bind(uint32_t port, uint16_t endpoint);

        // The endpoint `port` is bound to on THIS node, or EP_BOUND_NONE. Binding to
        // EP_BOUND_NONE itself unbinds, the store being biased so that the two coincide.
        constexpr uint16_t EP_BOUND_NONE = 0xFFFFu;
        uint16_t port_endpoint(uint32_t port);

        // True where `node` has minted `port`. Total: an out-of-range node or port answers
        // false rather than reading past the record.
        //
        // Per node: a mint spread over every row makes a far endpoint mintable for a node that
        // serves nothing, which then answers a caller with silence rather than a refusal.
        //
        // A sender validates a far port against its OWN copy of the far node's row
        // (kernel/syscall/syscall_ipc.cc), which is why an image holds every row and not just its
        // own. Both images derive the mint from the one partition list, so neither has to
        // check the other.
        bool port_minted(uint32_t node, uint32_t port);

        // Ring `to`'s doorbell. kernel/amp/ampmap.cc owns the node-to-core map it needs.
        void ring(uint32_t to);

        // Which machine core carries `node`. The partition states the map; nothing derives it.
        // TOTAL: a node the partition does not hold answers KICKOS_DOORBELL_CORES, which every
        // core-indexed backend refuses, so no caller owes a range check beside this one.
        uint32_t core_of(uint32_t node);

        // Publish `len` bytes into `to`'s inbox from THIS node, on the lane `port` names, and
        // ring its doorbell. A null `payload` publishes the length alone, which a send's answer
        // carries as the count its receiver took.
        //
        // THE LOCAL NODE IS REFUSED: the window holds no ring to it.
        Sent send(uint32_t to, uint32_t port, ReplyTag const& tag, uint32_t badge,
                  void const* payload, uint32_t len);

        // Take one REPLY out of the ring `from` writes to THIS node and HOLD its slot; the local
        // node reads EMPTY, no ring being its own. On TOOK `*out_len`,
        // `*out_port`, `*out_tag`, `*out_badge` and `*out_slot` (masked to the ring) are the
        // snapshot and none is touched on any other verdict. The slot is TAKEN AND NOT RELEASED:
        // the caller the tag names lands the payload out of it and releases it, and the service
        // releases it where the tag names no caller (release_reply). The tail advances over
        // released slots from the oldest, so landings may complete OUT OF ORDER while
        // reclamation stays in order.
        //
        // THE WHOLE SLOT HEADER IS HANDED BACK RATHER THAN LEFT TO BE RE-READ: a producer with a
        // stale tail may rewrite a held slot, so a length re-read after it was bounded is a
        // length nothing bounded.
        //
        // A MALFORMED SLOT IS DROPPED AND RELEASED AT ONCE. Leaving it would let one bad
        // publication wedge the ring for good; the verdict is counted, so the drop is visible.
        //
        // AN ADVANCE OF THE TAIL RINGS `from`, AND THAT RAISE IS NOT A HINT. This tail is what
        // `from` measures its room to answer against, so the advance is the only event that can
        // admit a call `from` left unread at RESERVE, and `from` has no publication of its own
        // pending to ring it. Nothing rescans for it either: the reservation is read inside
        // take_call, which runs from the doorbell alone.
        Verdict take_reply(uint32_t from, uint32_t* out_len, uint32_t* out_port,
                           ReplyTag* out_tag, uint32_t* out_badge, uint32_t* out_slot);

        // Release a held reply slot, with the raise its advance owes `from`.
        void release_reply(uint32_t from, uint32_t slot);

        // Take one CALL off lane `lane` of the ring `from` writes to THIS node and HOLD its slot:
        // on TOOK the slot is this node's record of the caller until release_call frees it, so
        // outstanding inbound calls from one peer are RING_SLOTS by construction. `*out_slot`
        // names the held slot, masked to the ring, and is what release_call takes back. The
        // header is copied OUT rather than re-read from the held slot, which a malformed
        // producer may have touched. The PAYLOAD is not copied: it is read out of the held slot
        // by whoever the call is handed to.
        //
        // A CALL IS ADMITTED ONLY WHERE ITS REPLY ALREADY HAS A SLOT: the reply ring toward
        // `from` must hold room for one more than the replies this node still owes it, or the
        // slot is left unread and the verdict is RESERVE. Without it a peer with more callers
        // than RING_SLOTS gets a reply refused at publish, which no path can retry. THE RESERVE
        // IS OWED BY A TOOK ALONE: a malformed slot owes no reply, so it is dropped and the tail
        // advances whatever the reply ring holds. A slot whose record still owes an answer is left
        // unread the same way, the verdict STANDING, which holds up that lane alone. A stopped node
        // drains no reply, so its calls are taken with no slot reserved.
        Verdict take_call(uint32_t from, uint32_t lane, uint32_t* out_len, uint32_t* out_port,
                          ReplyTag* out_tag, uint32_t* out_badge, uint32_t* out_slot);

        // A held call's record: the origin node and the reply token, stored verbatim and never
        // spent here. One per slot of every ordered pair, so the table is a build constant.
        //
        // `gen` counts the deaths of this slot's record. The record IS the ring slot,
        // and the resynchronisation in depth_ok is the one path
        // that frees one a server still keeps the address of; the generation bump is the only
        // thing that invalidates it there. The table slot is keyed by ring position, so without
        // the count that address would name the slot's NEXT tenant and would answer a stranger's
        // caller and release a stranger's slot.
        struct Inbound
        {
            ReplyTag tag;
            uint32_t badge; // the caller's, as its slot carried it
            uint64_t gen; // a token carries its low 16 bits, a reply address its low 48
            uint8_t from;
            uint8_t slot;
            uint8_t live;
            // No answer is owed beyond the live token.
            static constexpr uint8_t PENDING_NONE = 0u;
            // The answer was refused; the token is dead, the obligation stands.
            static constexpr uint8_t PENDING_HELD = 1u;
            // The held run that named this record's slot was abandoned by a resynchronisation.
            static constexpr uint8_t PENDING_GONE = 2u;
            // A pending record keeps its call slot from going back to the peer and keeps a later
            // call off its masked slot: the held run covers that slot, or, once a
            // resynchronisation has set taken = tail = head, take_call leaves a call landing there
            // unread until the record dies. A PENDING_GONE record's `slot`
            // may not be spent as a release and no length of run accounts for what it owes; the
            // masked index cannot say either, an abandoned record and a later wrap's call
            // sharing one.
            uint8_t pending;
            // Service passes this obligation has been carried over, against DEFER_PASSES.
            // Meaningless unless pending, and record_defer is the one writer that arms it.
            uint8_t defers;
            // The deferred answer's badge word: KOS_BADGE_NONE or a REPLY_* word.
            // Meaningless unless pending.
            uint8_t word;
            // The thread that received the call, its pool slot plus one: 0 until a receive landed
            // the call, and once the record is dead or pending.
            uint8_t taker;
        };

        // Seat a record for a held call and answer a TOKEN for it, or FAR_RECORD_NONE where the
        // table has none free. Kernel only, from the doorbell service. The token is the record's
        // generation in its upper half and the flat table index in its lower.
        constexpr uint32_t FAR_RECORD_NONE = 0xFFFFFFFFu;
        uint32_t inbound_seat(uint32_t from, uint32_t slot, ReplyTag const& tag, uint32_t badge);

        // What record `token` names, or nullptr where it names nothing: an index outside the
        // table, a free record, or a record whose generation has moved past this token's.
        Inbound const* inbound_at(uint32_t token);

        // Seats `taker`, a pool slot plus one, as the thread that received the call of the record
        // `token` names, and answers its reply address: KOS_REPLY_NONE over a token naming nothing.
        kos_reply_t inbound_take(uint32_t token, uint8_t taker);

        // The token of the record `reply_to` names, an address with REPLY_FAR in its low byte, or
        // FAR_RECORD_NONE where no thread owes an answer of that address. `*taker` is the thread
        // that received the call, untouched where none did: the caller tells whether it may answer.
        uint32_t inbound_of(kos_reply_t reply_to, uint8_t* taker);

        // The token of a record of this node that `taker` still owes an answer, or
        // FAR_RECORD_NONE. O(the records of this node).
        uint32_t inbound_owed_by(uint8_t taker);

        // Free the record `token` names WITHOUT answering and WITHOUT releasing its call slot.
        // For a path that seats a record and then can hand it to nobody: the slot is the caller's
        // answer and stays the taker's to release.
        void inbound_forget(uint32_t token);

        // Send `payload` as the reply the record `token` names, release its call slot, and
        // free the record. Total over a token naming nothing, which includes a record a ring
        // resynchronisation freed under its holder: that slot belongs to a later wrap's call
        // by then and its caller is gone, so nothing is sent and nothing is released.
        //
        // A REFUSED PUBLICATION IS COUNTED (KOS_AMP_COUNT_REPLY_UNSENT) AND ITS CALLER IS STILL
        // ANSWERED. The answer's BYTES cannot be remade from here, the reply address being spent, so
        // what outlives the refusal is the obligation alone: the record is left pending with
        // its call slot held, and node_service publishes an empty answer for it once that ring
        // is believable again. The payload is NOT retained: that would make the kernel the
        // keeper of an answer's staleness, which is the workload's property.
        //
        // The obligation is itself bounded, at DEFER_PASSES: nothing this node owns can make a
        // peer read a ring it has stopped reading.
        void inbound_reply(uint32_t token, void const* payload, uint32_t len);

        // Answer the record `token` names `word`: REPLY_REFUSED or REPLY_NO_CALLS.
        void inbound_refuse(uint32_t token, uint32_t word);

        // Answer the record `token` names REPLY_FAULTED.
        void inbound_fault(uint32_t token);

        // Free the record `token` names and release its call slot, answering nobody: its caller
        // withdrew the call. Total over a token naming nothing.
        void inbound_withdraw(uint32_t token);

        // True where the caller of the call the record `token` holds has withdrawn it.
        bool call_withdrawn(uint32_t token);

        // THIS node's head of lane `lane` of the call ring toward `to`: the index its next call
        // publication takes. 0 for a node or lane the ring has none of.
        uint32_t call_head(uint32_t to, uint32_t lane);

        // Withdraw the call this node published at index `at` of lane `lane` toward `to`, whose
        // caller left, and ring `to`. Nothing where `to` has already given that slot back.
        void call_withdraw(uint32_t to, uint32_t lane, uint32_t at);

        // Release a held call slot. The tail advances over released slots from the oldest, so
        // replies may complete OUT OF ORDER while reclamation stays in order. `slot` is the
        // index take_call handed out, masked to the ring; a resynchronisation between the take
        // and the release makes that index name a later wrap's slot, which the record
        // generation above keeps out of here. A release that moves the tail rings `from`, whose
        // blocking senders may be waiting for that slot.
        void release_call(uint32_t from, uint32_t slot);

        // The free slots of lane `lane` of the call ring toward `to`, and in `*out_tail` the far
        // tail they were counted from, which moves once per slot of that lane `to` gives back. 0
        // where a publication would be refused FULL; ROOM_REFUSED where it would be refused
        // anything else, `to` naming no peer or no such lane, or the far tail more outstanding
        // slots than the lane holds.
        constexpr uint32_t ROOM_REFUSED = UINT32_MAX;
        uint32_t call_ring_room(uint32_t to, uint32_t lane, uint32_t* out_tail);

        // A HOLD: a held slot a local thread still has to read, in its own context and out of
        // the masked service. A call's hold is its record's token, owned by the receiver until
        // it lands the call; a reply's is the slot under its ring's generation, owned by the
        // caller the tag named until it lands the reply.
        //
        // The payload of the slot `hold` names, or nullptr for a hold naming no slot. This
        // pointer alone says nothing about liveness. The landing snapshots the bytes with
        // interrupts open, checks hold_live on both sides under IrqLock, and copies to the user
        // only from that private snapshot. A reset that reused the slot is reported as EPIPE.
        void const* hold_payload(uint32_t hold);

        // True while a held call record or reply slot still belongs to this token. Caller
        // holds IrqLock; the landing checks on both sides of its unlocked payload snapshot.
        bool hold_live(uint32_t hold);

        // Give back what `hold` names: a reply slot is released, and a call record its holder
        // will never land is answered empty and its slot released (inbound_reply). Total over a
        // dead hold. Caller holds IrqLock.
        void hold_release(uint32_t hold);

        // Per-node bookkeeping, one row per node, each row written by that node alone.
        //
        // A count is a REPORT and never an input: no field of a peer's row is spent as an index
        // or a length anywhere, which is what lets it sit where a peer can write it.
        //
        // RELAXED ATOMICS BECAUSE THEY ARE READ ACROSS NODES: a syscall on node 0 sweeps every
        // node's row while a peer is inside its own doorbell handler writing its own. One
        // writer per row, so the load/store pair below carries no lost update, and there is no
        // read-modify-write above the seam.
        //
        // THIS STRUCT'S WIDTH IS SHARED-REGION BUDGET. It is placed as g_counts[NODE_MAX]
        // (kernel/amp/ampwindow.cc) inside KICKOS_AMP_SHARED_SIZE, and a chip script's ASSERT
        // on __kickos_amp_shared_end is the whole of the check.
        //
        // Indexed by the KOS_AMP_COUNT_* ids. A lost answer counts one REPLY_UNSENT, never one
        // per attempt to publish its refusal, and DELIVER_FAULT is this node's own buffer fault
        // on a message that arrived intact, one per arrival.
        constexpr uint32_t COUNT_IDS = KOS_AMP_COUNT_DELIVER_FAULT + 1u;
        struct Counts
        {
            Atomic<uint32_t, Order::RELAXED> of[COUNT_IDS];
        };

        Counts const& counts(uint32_t node);

        // One count of `node`'s row, named by its id. 0, or -KOS_EINVAL for a node outside the
        // partition or an unknown id.
        int count_read(uint32_t node, uint32_t which, uint32_t* out);

        // Count one KOS_AMP_COUNT_DELIVER_FAULT on THIS node, under its lock: one writer per row is
        // why a row may sit where a peer reads it.
        void count_deliver_fault(void);

        // Drain every inbox of THIS node, but none of its calls while they are held, routing a
        // PORT_REPLY to whatever local caller its tag names and answering every taken CALL the
        // endpoint layer neither delivered nor held with a REPLY_REFUSED reply carrying the same
        // tag on the sender's PORT_REPLY.
        //
        // AND DISCHARGE EVERY ANSWER A REFUSED PUBLICATION DEFERRED, between the two drains:
        // after the replies, whose drain makes the deferred answer sendable, and before the
        // calls, which the slots it frees admit. One carried DEFER_PASSES times is abandoned.
        //
        // The doorbells a pass owes go out once per peer, at its end.
        //
        // Reached from the backend's doorbell service, so it runs with this core's interrupts
        // masked.
        //
        // THE REPLY ROUTE READS kernel() AND IS INERT ON A NODE THAT RUNS NO KERNEL: a peer
        // node's Kernel is provisioned and never initialised, so its thread pool is zeroed and
        // refuses every index at the first clause. Nothing else here touches kernel() state.
        void node_service(Held held);

        // Tell every peer that this node's kernel has stopped for good, and ring it. The last thing
        // this node publishes, made with its interrupts masked for good: each caller parked on it
        // ends with -KOS_EPIPE. Takes no lock and waits on nothing.
        void stop_tell(void);

        // Write the notice of `node`, which was never loaded, to every other node. Rings nobody: a
        // node released after it finds the notice in window_init.
        void absent_tell(uint32_t node);

        // Seat THIS NODE'S OWN rows, then read the rings once, its calls left unread until
        // calls_open. Kernel init, before any node can be poked.
        //
        // A peer is already inside node_service by the time kmain reaches here, having been
        // released in arch_init, so writing a peer's row would race its own drain.
        void window_init(void);

        // Take THIS node's calls from now on, and drain the ones that waited. Kernel init, once
        // its ports are bound: a call taken before would read its port as bound to nothing.
        void calls_open(void);
    }
}

#endif

#endif
