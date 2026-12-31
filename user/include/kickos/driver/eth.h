// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The Ethernet driver class: whole raw frames, copied or lent, and the state of the link. It knows
// nothing of IP. It must keep compiling as C.
//
// The task that opens a port drives it: the chip's engine runs in the calling thread, over a ring of
// descriptors for each direction. A task may hold several ports open at once, each through its own
// kos_eth: no state is kept outside that object.
//
// A FRAME runs from the destination address to the end of its data, without the FCS, which the controller adds
// and checks. A received one keeps its padding, so it is 60 bytes at least. One sent shorter is padded with
// zeroes to 60 by the controller.
//
// TWO WAYS TO MOVE ONE, over the same rings, which a program may mix:
//   - COPIED: kos_eth_send and kos_eth_receive. The caller's buffer is its own again at the return.
//   - LENT: the caller works in the ring's own memory. kos_eth_rx_take lends a received frame and
//     kos_eth_rx_give returns it; kos_eth_tx_take lends an empty room and kos_eth_tx_give sends it. Each
//     buffer is either the caller's or the port's, and each call moves one.
// LENT IS NOT ALWAYS FASTER: that memory is uncached where the chip has a data cache, so a program that
// reads a whole frame more than once may gain by copying it first.
//
// NO CALL WAITS FOR A FRAME, and the class has no wait of its own. Where there is nothing to do a call
// answers -KOS_EAGAIN, and the port then raises its event, `port.event`:
//   - for a frame received since kos_eth_rx_take or kos_eth_receive last answered -KOS_EAGAIN;
//   - for room in the transmit ring since kos_eth_tx_take or kos_eth_send last did.
// The event does not say which, so ONE THREAD WAITS FOR A PORT: two that waited, a reader and a writer, would
// take each other's wake. The loop is:
//
//     while (true)
//     {
//         while (kos_eth_receive(&port, frame, sizeof(frame)) != -KOS_EAGAIN) { ... }
//         kos_event_wait(port.event, until, NULL);
//     }
//
// NO WAKE IS LOST between the -KOS_EAGAIN and the wait: a frame that comes there leaves the interrupt line
// up, and the wait hands the line back on entry, so it raises the bit at once.
// ONLY A CALL THAT ANSWERS -KOS_EAGAIN LOWERS THE LINE. A program that waits again without one, with a
// frame not taken, is woken at once, again and again. One that only sends is woken by received frames too,
// until the ring is full of them. A wait may also return with nothing to do.
//
// ONE ENGINE PER IMAGE, which a program links by naming the class (kickos_link_class_backends).
//
// THE CONTROLLER WRITES MEMORY BY ITSELF, at addresses the caller gives it. Where nothing of the chip
// confines it, the owner of a port can reach all of memory, and the composition says so
// (`accepts: [bus_master]`, docs/reference/ethernet.md).

#ifndef KICKOS_DRIVER_ETH_H
#define KICKOS_DRIVER_ETH_H

#include <kickos/sys/abi.h> // kos_cap_t

#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

    enum
    {
        // The longest frame a port takes and gives: 1500 bytes of payload, the header and one VLAN tag.
        KOS_ETH_FRAME_MAX = 1518,
        // The shortest one the class sends: the two addresses and the type.
        KOS_ETH_FRAME_MIN = 14,
        KOS_ETH_ADDR_LEN = 6
    };

    // When the port interrupts for the frames of one direction: after `frames` of them, or `usecs`
    // microseconds after the first, whichever comes first. 0 leaves that limit out, and both 0 is an
    // interrupt for each frame, the default. One frame is the same as none.
    //
    // THEY MEAN "NO LATER THAN". A value the hardware cannot hit is rounded to the earlier side: a larger
    // one becomes the largest there is, and a time under one step of the timer turns the coalescing of that
    // direction off. A count above the depth of the ring becomes that depth.
    // Where the hardware needs both limits, the one left out is set to its largest.
    //
    // A CONTROLLER WITH NO REGISTER FOR A COUNT marks the frames that interrupt in its rings. With a count of received
    // frames, and no time beside it, the last frames of a burst wait for the next ones. The K64F's has no time, and
    // counts received frames alone: `tx_frames` becomes 0. The XMC4800's has a time for received frames, and tells of
    // sent ones after a count or once its transmit ring runs empty.
    struct kos_eth_coalesce
    {
        uint32_t rx_frames;
        uint32_t rx_usecs;
        uint32_t tx_frames;
        uint32_t tx_usecs;
    };

    // Where what is sent comes back from, for a test with no cable. The link then reads as up.
    enum kos_eth_loopback
    {
        KOS_ETH_LOOP_NONE = 0,
        KOS_ETH_LOOP_MAC = 1, // inside the controller, which still needs the clocks of its PHY: NXP's not over RMII
        KOS_ETH_LOOP_PHY = 2  // the PHY's standard loopback bit, which some PHYs need a bit of their own beside
    };

    struct kos_eth_config
    {
        // What the port raises, one bit. ALL ZERO, WHAT MOST PROGRAMS WANT: what its lines raise in the
        // composition, which the open finds. Else yours, for a line you attached with kos_watch: the
        // notification it signals, unbadged, and the bit it raises there. The port raises it too.
        struct kos_event event;
        uint16_t rx_count; // the depth of each ring in frames, 1 at least; some controllers receive into 2
        uint16_t tx_count;
        // All zero: the address the controller holds, where a boot loader or its last user left one. The XMC4800's loses
        // it at each close.
        uint8_t mac[KOS_ETH_ADDR_LEN];
        uint8_t promiscuous;           // 1: every frame, whoever it is for
        uint8_t loopback;              // enum kos_eth_loopback
        struct kos_eth_coalesce coalesce;
    };

    struct kos_eth_link_state
    {
        uint8_t up;
        uint8_t full_duplex;
        uint16_t mbps; // 10, 100 or 1000, 0 while the link is down
    };

    // IMPLEMENTATION-PRIVATE: one ring of `count` slots. `next` is the slot the next take empties, and the
    // `lent` slots behind it are empty: the first of them is the one the next give fills.
    struct kos_eth_ring
    {
        uint16_t count;
        uint16_t next;
        uint16_t lent;
    };

    // `regs` is 0 in a CLOSED HANDLE, a zero-initialised one included. A HANDLE IS THE TASK'S, as the window,
    // the capability and the memory of the rings are: any thread of it may use one, ONE THREAD AT A TIME.
    // Wait on `event`, read the two counters, and leave the rest.
    struct kos_eth
    {
        struct kos_event event; // what the port raises
        uintptr_t regs;
        unsigned char* memory; // the port's DMA memory, where the task reaches it
        uint32_t device;       // and as the controller does
        uint16_t window;       // the place of the register window in the task's window list
        uint8_t phy;           // the PHY's MDIO address
        uint8_t mode;          // how the board wires it
        struct kos_eth_ring rx;
        struct kos_eth_ring tx;
        struct kos_eth_coalesce coalesce;
        struct kos_eth_link_state link; // as kos_eth_link last found it
        struct kos_eth_link_state run;  // what the controller moves frames at, all zero until it does
        kos_cap_t raise;                // the notification of `event`, badged with its bit
        uint8_t mac[KOS_ETH_ADDR_LEN];
        uint8_t promiscuous;
        uint8_t loopback;
        uint8_t tx_wanted;  // a take found no room, so a sent frame interrupts
        uint8_t rx_kept;    // the newest slot of the receive ring has its buffer and is not armed yet
        uint8_t rx_waits;   // the last take found no frame
        uint8_t part;       // which PHY it is, where the standard registers are not enough
        uint16_t rx_silent; // the slots armed behind the last one that interrupts
        uint32_t rx_errors; // frames received damaged, or cut for want of room, and dropped
        uint32_t tx_errors; // frames the controller says it did not send whole
    };

    // The name of the i-th Ethernet port of the board whose device the calling task holds, in the board file's
    // order, or NULL past the last. kos_eth_open takes it.
    char const* kos_eth_name(uint32_t i);

    // Open the board's port `name` ("/dev/eth0"), which THE CALLING TASK DRIVES ITSELF. Returns 0, or a
    // negative kos_errno. `cfg->coalesce` comes back as it was really set. Any thread of the task may
    // open it.
    //
    // The open turns the block on, stops it, takes its DMA memory (kos_dma_get), routes the pins of its
    // board row, and has the PHY negotiate, which takes seconds. A link that is up on the same
    // offer stays up. The open returns ahead of the link: NOTHING MOVES UNTIL kos_eth_link HAS FOUND IT UP, but
    // in a loopback, which is up at once.
    //
    // The port receives what is sent to its address, to every station, and to any group. Pause frames are
    // neither obeyed nor given.
    //
    // The open arms the lines of the port the composition gives the task and raises the event once. It takes no bit.
    //
    // THE DMA MEMORY IS SIZED BY THE COMPOSITION, `dma: { /raw/enet1: 32768 }`: at most 1568 bytes for each frame of
    // either ring, and 64 more (docs/reference/ethernet.md has each chip's).
    //
    // An open takes up to a second where the PHY is slow to come out of a power on, or absent.
    //
    //   -KOS_EINVAL   a null argument, a cfg->event that is not a notification and one bit of it, a ring of no frame,
    //                 a group address as `mac`, no address at all, or a field with a value it does not have.
    //   -KOS_ENOENT   a name no Ethernet row of the board carries.
    //   -KOS_EACCES   a row whose raw device the caller does not hold, or one of its pins, a port it does not watch
    //                 where cfg->event is zero, or a notification it may not signal.
    //   -KOS_EPERM    a thread whose core mask is not the line's core.
    //   -KOS_EBADF    a notification that names none, or a window shorter than the registers.
    //   -KOS_EMFILE   no room for one more capability, which the open mints from the notification.
    //   -KOS_ENOMEM   the composition gives the port less DMA memory than the rings need, or none.
    //   -KOS_ENXIO    no PHY answers at the address the board file states.
    //   -KOS_EIO      a block that never left reset, or whose MDIO never ends.
    //   -KOS_ENOTSUP  a block the chip cannot turn on or clocks too slowly, a wiring to the PHY, a loopback or a limit
    //                 of `coalesce` that its controller does not have, or DMA memory past the addresses it reaches.
    //   What else kos_periph_enable and kos_dma_get answer.
    //
    // A refusal but one for a null `e` leaves the handle closed and the controller stopped.
    // CLOSE AN OPEN HANDLE BEFORE IT IS OPENED AGAIN.
    int32_t kos_eth_open(struct kos_eth* e, char const* name, struct kos_eth_config* cfg);

    // Queue the `len` bytes at `frame`. Returns `len`, or a negative kos_errno with nothing queued. What the
    // wire did with it is not told: tx_errors counts the frames that failed, as their slots are used again.
    //
    //   -KOS_EAGAIN    no room in the ring. The bit is raised once there is.
    //   -KOS_ENETDOWN  the link is down, as kos_eth_link last found it.
    //   -KOS_EMSGSIZE  more than KOS_ETH_FRAME_MAX.
    //   -KOS_EINVAL    a null argument, or fewer than KOS_ETH_FRAME_MIN.
    //   -KOS_EBADF     a closed handle, here and in every call below but the close.
    //   -KOS_EIO       the controller stopped on a bus error. Close the port and open it.
    int32_t kos_eth_send(struct kos_eth* e, void const* frame, uint32_t len);

    // Copy the oldest received frame into `buf`. Returns ITS LENGTH, or a negative kos_errno. WHERE THAT IS
    // MORE THAN `cap`, `cap` bytes were copied and the rest is lost, as recv(2) does with MSG_TRUNC. `buf` may
    // be null for a `cap` of 0, which drops the frame.
    //
    // A damaged frame is dropped, counted in rx_errors, and never seen here. A link that is down is no error:
    // the frames that came before are still given.
    //
    //   -KOS_EAGAIN   no frame. The bit is raised once one has come.
    //   -KOS_EINVAL   a null argument.
    //   -KOS_EIO      as kos_eth_send.
    int32_t kos_eth_receive(struct kos_eth* e, void* buf, uint32_t cap);

    // Lend the caller the oldest received frame. Returns its length with `*frame` set, or what
    // kos_eth_receive answers. The caller may write to it too.
    //
    // THE RING IS SHORTER BY EACH FRAME NOT GIVEN BACK. With all of them lent it receives nothing and the call
    // answers -KOS_EAGAIN: no bit comes until one is given back.
    int32_t kos_eth_rx_take(struct kos_eth* e, void const** frame);

    // Give back a frame kos_eth_rx_take lent, by the pointer it gave. In any order. Returns 0, or -KOS_EINVAL
    // for a pointer that is none of them. GIVE EACH ONCE: like a second free(), a second give is not seen, and
    // two frames then share one buffer.
    int32_t kos_eth_rx_give(struct kos_eth* e, void const* frame);

    // Lend the caller an empty room for a frame. Returns KOS_ETH_FRAME_MAX, what fits in it, with `*room` set, or
    // what kos_eth_send answers. Several may be lent at once. With all of them lent the call answers
    // -KOS_EAGAIN, and no bit comes for a room the caller holds itself.
    int32_t kos_eth_tx_take(struct kos_eth* e, void** room);

    // Send the first `len` bytes of a room kos_eth_tx_take lent. Returns 0, and the room is no longer the
    // caller's. Frames leave in the order they are given, not taken. A `len` of 0 gives the room back unsent.
    // On a refusal the room is still the caller's: -KOS_EMSGSIZE and -KOS_EINVAL as in kos_eth_send, and
    // -KOS_EINVAL for a pointer that is no room of this port. GIVE EACH ONCE, as with kos_eth_rx_give.
    //
    // A frame given after the link went down is lost, without an error.
    int32_t kos_eth_tx_give(struct kos_eth* e, void* room, uint32_t len);

    // Ask the PHY for the state of the link, and have the controller follow it. Returns 0 with `*out` set, or a
    // negative kos_errno.
    //
    // THE CALL IS HOW THE PORT LEARNS OF ITS LINK: nothing asks the PHY behind the caller's back. A program calls
    // it until the link is up, and then as often as it wants to notice a change. It takes up to eight MDIO
    // accesses, about 26 us each, in which the thread sleeps.
    //
    // Where the speed or the duplex is another than before, the controller stops and starts: the frames received and
    // not taken and those not yet sent may be lost, what is lent stays lent, and the bit is raised.
    //
    //   -KOS_ENXIO    the PHY no longer answers.
    //   -KOS_EIO      the MDIO access never ended, or as kos_eth_send. Or a frame on the wire that never ends keeps the
    //                 controller from a new speed: it is stopped, and the next call tries again.
    int32_t kos_eth_link(struct kos_eth* e, struct kos_eth_link_state* out);

    // The port's own address. 0, or a refusal.
    int32_t kos_eth_mac(struct kos_eth const* e, uint8_t out[KOS_ETH_ADDR_LEN]);

    // Change when the port interrupts, on an open port and under traffic. `*c` comes back as it was really set.
    // It raises the bit once, so that no frame the old setting held back stays unseen.
    //
    // On a controller with no register for a count, the controller stops and starts, for the new count to hold from the
    // next frame on. What was received, queued or lent stays. The K64F's does so for a smaller `rx_frames`: a frame
    // coming in at that moment is lost, and one on its way out is cut: it may be sent again, or lost with those the
    // controller had already read. The XMC4800's does so at each call, which waits for the end of the frames on the wire,
    // 250 us at 100 Mbit/s. What comes in while its receiver is stopped waits in a memory of 2048 bytes, and is lost past
    // that: a caller kept off the core just then may lose frames.
    //
    //   -KOS_ENOTSUP  a limit the controller does not have: a time on one that only counts frames, or two
    //                 settings where one serves both directions. Nothing was changed.
    //   -KOS_EIO      as kos_eth_send, or a frame on the wire that never ends: nothing was changed.
    int32_t kos_eth_coalesce_set(struct kos_eth* e, struct kos_eth_coalesce* c);

    // The setting in force, a time rounded up to a whole microsecond.
    int32_t kos_eth_coalesce_get(struct kos_eth const* e, struct kos_eth_coalesce* out);

    // Stop the port. THE CONTROLLER READS AND WRITES NO MEMORY ONCE IT RETURNS. Frames not yet sent are lost, one
    // under way is cut and its receiver drops it, and every frame and room lent is no longer the caller's.
    // Returns 0, or what kos_periph_disable refused, the handle then still open. Idempotent: a closed handle
    // returns 0. A null `e` is -KOS_EINVAL.
    //
    // The window, the line and the DMA memory are still the task's, and the link stays up.
    int32_t kos_eth_close(struct kos_eth* e);

#ifdef __cplusplus
}
#endif

#endif
