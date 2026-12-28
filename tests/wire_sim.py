"""Deterministic fault injection between the real C++ and Python state machines."""

import ctypes as ct
from pathlib import Path
import random
import sys

from orangebot_voice.protocol import Bridge, FRAME, Phase, pack


def simulate(dev, turn, rng, lost):
    src = rng.randbytes(64000)
    reply = rng.randbytes([2, 398, 400, 402, 16000, 319998, 320000][turn % 7])
    ctrl, frames, inputs, report = [], [], [], []
    link = Bridge(lambda: clock / 1000, lambda *c: ctrl.append(c), frames.append,
                  lambda *args: inputs.append(args), report.append)
    dev.begin_turn(turn, 0)
    observed = -1
    final_ack_dropped = False
    for clock in range(0, 150000, 5):
        if clock % 1000 == 0 or observed != dev.phase():
            observed = dev.phase()
            if not lost():
                link.state(turn, observed, dev.received(), 0)
        if clock % 25 == 0:
            link.tick()
        offset = dev.upload(clock)
        if offset >= 0 and not lost():
            frame = pack(turn, src, offset)
            link.frame(frame)
            if rng.random() < .05:
                link.frame(frame)
        while ctrl:
            ident, next_offset, abort = ctrl.pop(0)
            if not final_ack_dropped and next_offset == len(src):
                final_ack_dropped = True
            elif not lost():
                dev.ack(ident, next_offset, int(abort), clock)
        if inputs and link.stage == 'inference':
            assert inputs == [(turn, src)]
            link.result(turn, reply)
        if frames:
            frame = frames.pop(0)
            assert len(frame.pcm) == FRAME == 400
            if not lost():
                dev.downlink(turn, frame.offset, frame.total, frame.pcm, clock)
                if rng.random() < .05:
                    dev.downlink(turn, frame.offset, frame.total, frame.pcm, clock)
                if not lost():
                    link.state(turn, dev.phase(), dev.received(), 0)
        if dev.phase() == Phase.PLAYING:
            assert ct.string_at(dev.reply(), dev.received()) == reply
            dev.finish(clock)
        if dev.phase() == Phase.DONE and link.stage == 'idle':
            assert final_ack_dropped and len(inputs) == 1 and 'completed' in report[-1], report
            return
        assert dev.phase() != Phase.FAILED, report
    raise TimeoutError((turn, report, dev.phase()))


def main():
    dev = ct.CDLL(str(Path(sys.argv[1]).resolve()))
    dev.reply.restype = ct.c_void_p
    dev.downlink.argtypes = [ct.c_uint, ct.c_uint, ct.c_uint, ct.c_char_p, ct.c_int]
    for name in ('begin_turn', 'ack', 'downlink', 'finish'):
        getattr(dev, name).restype = None
    rng = random.Random(203)
    drops = 0

    def lost():
        nonlocal drops
        if rng.random() < .05:
            drops += 1
            return True
        return False

    for turn in range(1, 101):
        simulate(dev, turn, rng, lost)
    print(f'PASS 100 turns, {drops} random drops and 100 forced final ACK losses')


if __name__ == '__main__':
    main()
