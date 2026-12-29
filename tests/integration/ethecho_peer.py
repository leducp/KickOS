#!/usr/bin/env python3
# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc
#
# The far end of the wire of `ethecho` (user/apps/common/ethecho) under QEMU, whose `stream` network gives each
# frame behind its length in 4 bytes, the high one first. Each echo must be the frame that was sent, back to
# this end, and in its place in the order.
#
#   ethecho_peer.py <socket to listen on> <file that appears once the program is ready> <seconds>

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
DEPTH = 8  # the program's receive ring


class Failure(Exception):
    pass


class Wire:
    def __init__(self, link):
        self.link = link
        self.random = random.Random(1518)

    def frame(self, letter, length, to=PORT):
        head = to + MINE + ETHERTYPE + letter
        return head + self.random.randbytes(length - len(head))

    def put(self, frames):
        self.link.sendall(b"".join(struct.pack(">I", len(f)) + f for f in frames))

    def exactly(self, n):
        got = b""
        while len(got) < n:
            more = self.link.recv(n - len(got))
            if not more:
                raise Failure("the emulator closed the wire")
            got += more
        return got

    def get(self, what):
        try:
            return self.exactly(struct.unpack(">I", self.exactly(4))[0])
        except TimeoutError as late:
            raise Failure("no echo of %s" % what) from late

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
            self.put([frame])
            self.expect(frame, "%s frame" % what)

    def at_once(self, frames, echoes, what):
        """Sends without waiting for an answer, so the receive ring fills and the wire backs up."""
        sender = threading.Thread(target=self.put, args=(frames,), daemon=True)
        sender.start()
        for i, frame in enumerate(echoes):
            self.expect(frame, "%s frame %d" % (what, i))
        sender.join()


def play(wire):
    lengths = list(range(SHORTEST, LONGEST + 1))
    count = 0
    for letter, what in ((b"L", "lent"), (b"C", "copied")):
        # The first is echoed the way of the frame before it.
        wire.one_by_one(letter, [SHORTEST] + lengths, what)
        burst = [wire.frame(letter, wire.random.randint(SHORTEST, LONGEST)) for _ in range(500)]
        wire.at_once(burst, burst, what + " burst")
        count += 1 + len(lengths) + len(burst)
    wire.one_by_one(b"L", [SHORTEST], "lent")

    held = [wire.frame(b"H", wire.random.randint(SHORTEST, LONGEST)) for _ in range(DEPTH)]
    behind = [wire.frame(b"L", wire.random.randint(SHORTEST, LONGEST)) for _ in range(5 * DEPTH)]
    wire.at_once(held + behind, held[::-1] + behind, "held")
    count += 1 + len(held) + len(behind)

    for to, what in ((EVERYONE, "broadcast"), (A_GROUP, "group")):
        frame = wire.frame(b"L", 100, to)
        wire.put([frame])
        wire.expect(frame, what + " frame")
        count += 1
    last = wire.frame(b"Q", LONGEST)
    wire.put([last])
    wire.expect(last, "last frame")
    return count + 1


def main():
    path, ready, seconds = sys.argv[1], sys.argv[2], float(sys.argv[3])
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
        count = play(Wire(link))
    except (Failure, OSError) as failure:
        print("ethecho_peer: %s" % failure)
        return 1
    print("ethecho_peer: %d frames came back whole and in order" % count)
    return 0


if __name__ == "__main__":
    sys.exit(main())
