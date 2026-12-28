"""Bounded, single-device gateway. No ROS dependencies or wall-clock sleeps."""

from collections import deque
from dataclasses import dataclass
from enum import IntEnum

FRAME = 400
CAPTURE = 64000
MAX_REPLY = 320000
RETRY = 0.100


class Phase(IntEnum):
    IDLE = 0
    RECORDING = 1
    UPLOADING = 2
    WAITING = 3
    RECEIVING = 4
    PLAYING = 5
    DONE = 6
    FAILED = 7


@dataclass(frozen=True)
class Frame:
    turn: int
    offset: int
    total: int
    pcm: bytes


def pack(turn: int, data: bytes, offset: int) -> Frame:
    return Frame(turn, offset, len(data), data[offset:offset + FRAME].ljust(FRAME, b'\0'))


class Bridge:
    """Callbacks are serialized by one executor. Only acknowledged bytes advance."""

    def __init__(self, clock, control, downlink, infer, report):
        self.clock, self.control, self.downlink = clock, control, downlink
        self.infer, self.report = infer, report
        self.last_seen = float('-inf')
        self.device = (0, Phase.IDLE, 0)
        self.closed = deque(maxlen=32)
        self.turn = 0
        self.stage = 'idle'
        self.upload = bytearray()
        self.reply = b''
        self.offset = 0

    def online(self):
        return self.clock() - self.last_seen < 4

    def _finish(self, reason, abort=True):
        if self.turn:
            if abort:
                self.control(self.turn, 0, True)
            self.report(f'turn={self.turn} {reason}')
            self.closed.append(self.turn)
        self.turn, self.stage = 0, 'idle'
        self.upload.clear()
        self.reply = b''

    def cancel(self, reason='cancelled'):
        self._finish(reason)

    def state(self, turn, phase, received, errors):
        try:
            phase = Phase(phase)
        except ValueError:
            return
        if (turn == 0) != (phase == Phase.IDLE):
            return
        if turn in self.closed:
            if phase not in (Phase.DONE, Phase.FAILED, Phase.IDLE):
                self.control(turn, 0, True)
            if self.turn or self.device[0] != turn:
                return
        # One device per domain. A fresh press or reboot can be the first
        # observation after a lost terminal heartbeat from the previous turn.
        if self.turn and turn != self.turn:
            if phase not in (Phase.IDLE, Phase.RECORDING, Phase.UPLOADING):
                return
            self._finish('superseded by device', abort=False)
        self.last_seen = self.clock()
        self.device = (turn, phase, errors)
        if turn in self.closed:
            return
        if not self.turn and phase in (Phase.RECORDING, Phase.UPLOADING):
            self.turn, self.stage = turn, 'upload'
            self.started = self.progress = self.clock()
            self.report(f'turn={turn} accepting audio')
        if not self.turn or self.turn != turn:
            return
        if phase == Phase.FAILED:
            self._finish('device failed', abort=False)
            return
        if self.stage == 'reply' and phase in (Phase.RECEIVING, Phase.PLAYING, Phase.DONE):
            expected = min(self.offset + FRAME, len(self.reply))
            if received == expected:
                self.progress, self.offset = self.clock(), received
                if received < len(self.reply):
                    self._send()
                else:
                    self.stage = 'playback'
        if phase == Phase.DONE and self.stage == 'playback' and received == len(self.reply):
            self._finish(f'completed reply_bytes={received}', abort=False)

    def frame(self, frame: Frame):
        if not self.turn or frame.turn != self.turn:
            return
        if (frame.total != CAPTURE or len(frame.pcm) != FRAME
                or not 0 <= frame.offset < CAPTURE or frame.offset % FRAME):
            self.cancel('invalid uplink')
            return
        # A lost final ACK must not start another inference.
        if self.stage != 'upload':
            self.control(self.turn, CAPTURE, False)
            return
        if frame.offset == len(self.upload):
            self.upload.extend(frame.pcm)
            self.progress = self.clock()
        self.control(self.turn, len(self.upload), False)
        if len(self.upload) == CAPTURE:
            self.stage = 'inference'
            pcm = bytes(self.upload)
            self.upload.clear()
            self.infer(self.turn, pcm)

    def result(self, turn, pcm):
        if turn != self.turn or self.stage != 'inference':
            return
        if not pcm or len(pcm) > MAX_REPLY or len(pcm) % 2:
            self.cancel('invalid reply')
            return
        self.reply, self.offset = pcm, 0
        self.progress, self.stage = self.clock(), 'reply'
        self._send()

    def _send(self):
        self.sent = self.clock()
        self.downlink(pack(self.turn, self.reply, self.offset))

    def tick(self):
        if not self.turn:
            return
        now = self.clock()
        limit = {'upload': 6, 'inference': 85, 'reply': 5, 'playback': 14}[self.stage]
        if not self.online():
            self.cancel('device offline')
        elif now - self.progress > limit or now - self.started > 145:
            self.cancel(f'timeout during {self.stage}')
        elif self.stage == 'reply' and now - self.sent >= RETRY:
            self._send()
