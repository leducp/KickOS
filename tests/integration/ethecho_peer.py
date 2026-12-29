#!/usr/bin/env python3
# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc
#
# The far end of the wire of `ethecho` (user/apps/common/ethecho), over a stream that gives each frame behind its
# length in 4 bytes, the high one first: QEMU's `stream` network, or a bridge to a real cable. Each echo must be the
# frame that was sent, back to this end, and in its place in the order.
#
#   ethecho_peer.py <socket to listen on> <file that appears once the program is ready> <seconds> [cable] [crash]
#
# QEMU's network holds what the program has no room for. A cable does not, so with `cable` this end has at most a ring
# less one frame of its own under way. Then it overruns the ring on purpose: frames are lost, and those that come back
# are still whole and in order, and the port goes on.
#
# With `crash` the program is ethrestart's: this end crashes it in the middle of its frames, again and again, and each
# life must echo again. Over a cable that takes less time than a negotiation does, so the link stayed up.

import os
import random
import socket
import struct
import sys
import threading
import time

PORT = bytes.fromhex("52540012345a")  # what the test gives the emulated controller
MINE = bytes.fromhex("020000000001")
EVERYONE = b"\xff" * 6
A_GROUP = bytes.fromhex("01005e000001")
ETHERTYPE = b"\x88\xb5"
SHORTEST, LONGEST = 60, 1518
CABLE_LONGEST = 1514  # what Linux sends untagged on an interface whose MTU is 1500
DEPTH = 8  # the program's receive ring
CRASHES = 10  # `restart` in ethrestart's compositions
CABLE_AWAY = 1.0  # seconds. With a negotiation it is 1.8 on the frdmk64f.


class Failure(Exception):
    pass


class Wire:
    def __init__(self, link, window, longest):
        self.link = link
        self.came = b""
        self.longest = longest
        self.window = window  # the frames under way at most, None for no bound
        self.random = random.Random(1518)
        self.turns = {}  # length: the seconds each frame sent alone took to come back

    def frame(self, letter, length, to=PORT):
        head = to + MINE + ETHERTYPE + letter
        return head + self.random.randbytes(length - len(head))

    def put(self, frames):
        self.link.sendall(b"".join(struct.pack(">I", len(f)) + f for f in frames))

    def next(self):
        """The next frame. A TimeoutError loses nothing of one that came in part."""
        while True:
            if len(self.came) >= 4:
                need = 4 + struct.unpack(">I", self.came[:4])[0]
                if len(self.came) >= need:
                    break
            more = self.link.recv(65536)
            if not more:
                raise Failure("the emulator closed the wire")
            self.came += more
        frame, self.came = self.came[4:need], self.came[need:]
        return frame

    def get(self, what):
        try:
            return self.next()
        except TimeoutError as late:
            raise Failure("no echo of %s" % what) from late

    def forget(self):
        """Drops what came so far: over a cable, frames of the board's last program."""
        self.link.settimeout(0.05)
        try:
            while True:
                self.next()
        except TimeoutError:
            self.link.settimeout(10)

    def expect(self, sent, what):
        got = self.get(what)
        want = MINE + PORT + sent[12:]
        if got != want:
            at = next((i for i, (a, b) in enumerate(zip(got, want)) if a != b), min(len(got), len(want)))
            raise Failure("%s, %d bytes, came back as %d, the first difference at byte %d"
                          % (what, len(sent), len(got), at))

    def one_by_one(self, letter, lengths, what):
        for length in lengths:
            frame = self.frame(letter, length)
            start = time.monotonic()
            self.put([frame])
            self.expect(frame, "%s frame" % what)
            self.turns.setdefault(length, []).append(time.monotonic() - start)

    def at_once(self, frames, echoes, what, first=0):
        """Sends without waiting for an answer, so the receive ring fills and the wire backs up. Over a cable the
        window bounds it, `first` frames going at once whatever it is."""
        if self.window is None:
            sender = threading.Thread(target=self.put, args=(frames,), daemon=True)
            sender.start()
            for i, frame in enumerate(echoes):
                self.expect(frame, "%s frame %d" % (what, i))
            sender.join()
            return
        sent = max(first, self.window)
        self.put(frames[:sent])
        for i, frame in enumerate(echoes):
            self.expect(frame, "%s frame %d" % (what, i))
            more = i + 1 + self.window
            self.put(frames[sent:more])
            sent = max(sent, more)

    def crash(self, letter, what):
        """Crashes the program with frames under way. The seconds until a frame sent after that comes back."""
        around = [self.frame(letter, self.random.randint(SHORTEST, self.longest)) for _ in range(DEPTH - 2)]
        half = len(around) // 2
        sent = around[:half] + [self.frame(b"X", SHORTEST)] + around[half:]
        self.put(sent)
        start = time.monotonic()
        at, back = 0, None
        self.link.settimeout(0.02)
        while back is None:
            if time.monotonic() - start > 10:
                raise Failure("%s: no echo from the next life" % what)
            sent.append(self.frame(letter, SHORTEST))
            self.put(sent[-1:])
            at, back = self.echoes(sent, at, half, what)
        # The damage of a start in the middle of a frame is forgiven, and what is under way comes ahead of this one.
        sent.append(self.frame(b"O", SHORTEST))
        self.put(sent[-1:])
        self.link.settimeout(10)
        while at < len(sent):
            at = self.place(sent, at, self.get("the frame after the %s" % what), what)
        return back - start

    def echoes(self, sent, at, crash, what):
        """Takes echoes until none comes for a while. The place behind the last, and when the first one from behind
        `crash` came, or None."""
        back = None
        while True:
            try:
                got = self.next()
            except TimeoutError:
                return at, back
            at = self.place(sent, at, got, what)
            if back is None and at > crash + 1:
                back = time.monotonic()

    def place(self, sent, at, got, what):
        """The place behind `got` in `sent`, which it must have from `at` on."""
        while at < len(sent) and got != MINE + PORT + sent[at][12:]:
            at += 1
        if at < len(sent) and sent[at][14:15] == b"X":
            raise Failure("%s: the program did not crash" % what)
        if at == len(sent):
            raise Failure("%s: a frame of %d bytes that was not sent, or came out of its place" % (what, len(got)))
        return at + 1

    def overrun(self, letter, length, what):
        """Sends far more than the ring holds, as fast as the cable takes them. How many came back."""
        frames = [self.frame(letter, length) for _ in range(40 * DEPTH)]
        # The program forgives the damage counted ahead of this one, which is sent once the wire is quiet.
        last = self.frame(b"O", SHORTEST)
        sender = threading.Thread(target=self.put, args=(frames,), daemon=True)
        sender.start()
        at = 0
        came = 0
        self.link.settimeout(1)
        while True:
            try:
                got = self.next()
            except TimeoutError:
                break
            at = self.place(frames, at, got, what)
            came += 1
        sender.join()
        self.link.settimeout(10)
        self.put([last])
        self.expect(last, "frame after the %s" % what)
        if came < DEPTH:
            raise Failure("%s: %d frames came back, and the ring holds %d" % (what, came, DEPTH))
        print("ethecho_peer: %s: %d of %d frames of %d bytes came back, whole and in order"
              % (what, came, len(frames), length))
        return came


def play(wire):
    lengths = list(range(SHORTEST, wire.longest + 1))
    count = 0
    for letter, what in ((b"L", "lent"), (b"C", "copied")):
        # The first is echoed the way of the frame before it.
        wire.one_by_one(letter, [SHORTEST] + lengths, what)
        burst = [wire.frame(letter, wire.random.randint(SHORTEST, wire.longest)) for _ in range(500)]
        wire.at_once(burst, burst, what + " burst")
        count += 1 + len(lengths) + len(burst)
    wire.one_by_one(b"L", [SHORTEST], "lent")

    held = [wire.frame(b"H", wire.random.randint(SHORTEST, wire.longest)) for _ in range(DEPTH)]
    behind = [wire.frame(b"L", wire.random.randint(SHORTEST, wire.longest)) for _ in range(5 * DEPTH)]
    wire.at_once(held + behind, held[::-1] + behind, "held", first=DEPTH)
    count += 1 + len(held) + len(behind)

    for to, what in ((EVERYONE, "broadcast"), (A_GROUP, "group")):
        frame = wire.frame(b"L", 100, to)
        wire.put([frame])
        wire.expect(frame, what + " frame")
        count += 1
    if wire.window is not None:
        for letter, what in ((b"L", "lent"), (b"C", "copied")):
            for length in (SHORTEST, wire.longest):
                count += wire.overrun(letter, length, "%s overrun" % what) + 1
    last = wire.frame(b"Q", wire.longest)
    wire.put([last])
    wire.expect(last, "last frame")
    return count + 1


def crashes(wire):
    away = []
    for i in range(CRASHES):
        letter, what = ((b"L", "lent"), (b"C", "copied"))[i % 2]
        wire.one_by_one(letter, [SHORTEST, wire.longest], what)
        away.append(wire.crash(letter, "%s crash %d" % (what, i)))
    last = wire.frame(b"Q", wire.longest)
    wire.put([last])
    wire.expect(last, "last frame")
    away.sort()
    print("ethecho_peer: away for %.0f ms at best and %.0f at worst, over %d crashes"
          % (away[0] * 1e3, away[-1] * 1e3, len(away)))
    if wire.window is not None and away[-1] > CABLE_AWAY:
        raise Failure("the link did not stay up")


def main():
    path, ready, seconds = sys.argv[1], sys.argv[2], float(sys.argv[3])
    window, longest = None, LONGEST
    if "cable" in sys.argv[4:]:
        window, longest = DEPTH - 1, CABLE_LONGEST
    end = time.monotonic() + seconds
    with socket.socket(socket.AF_UNIX) as listener:
        listener.bind(path)
        listener.listen(1)
        listener.settimeout(seconds)
        link, _ = listener.accept()
    link.settimeout(10)
    while not os.path.exists(ready):
        if time.monotonic() > end:
            print("ethecho_peer: the program never said it was ready")
            return 1
        time.sleep(0.05)
    try:
        wire = Wire(link, window, longest)
        if window is not None:
            wire.forget()
        if "crash" in sys.argv[4:]:
            crashes(wire)
            print("ethecho_peer: every life came back whole and in order")
            return 0
        count = play(wire)
    except (Failure, OSError) as failure:
        print("ethecho_peer: %s" % failure)
        return 1
    for length in (SHORTEST, wire.longest):
        turns = sorted(wire.turns[length])
        print("ethecho_peer: %d bytes there and back: %.0f us at best, over %d frames"
              % (length, turns[0] * 1e6, len(turns)))
    print("ethecho_peer: %d frames came back whole and in order" % count)
    return 0


if __name__ == "__main__":
    sys.exit(main())
