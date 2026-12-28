"""ROS device double. Uses synthetic input or a user-selected short WAV."""

import os
import secrets
import time
import wave

from rclpy.node import Node
from std_srvs.srv import Trigger
from orangebot_interfaces.msg import AudioFrame, Control, DeviceState

from .common import WIRE, decode, encode, run
from .protocol import CAPTURE, FRAME, MAX_REPLY, RETRY, Phase, pack


def source():
    path = os.environ.get('ORANGEBOT_SIM_WAV')
    if not path:
        return bytes(CAPTURE)
    with wave.open(path, 'rb') as wav:
        if (wav.getnchannels(), wav.getframerate(), wav.getsampwidth()) != (1, 16000, 2):
            raise ValueError('expected mono PCM16 16000 Hz WAV')
        pcm = wav.readframes(CAPTURE // 2 + 1)
        if not 0 < len(pcm) <= CAPTURE or len(pcm) != 2 * wav.getnframes():
            raise ValueError('expected a valid WAV up to two seconds')
        return pcm.ljust(CAPTURE, b'\0')


class Simulator(Node):
    def __init__(self):
        super().__init__('orangebot_simulator')
        self.turn = self.errors = self.total = 0
        self.phase = Phase.IDLE
        self.audio = source()
        self.reply = bytearray()
        self.status = self.create_publisher(DeviceState, '/orangebot/device_state', WIRE)
        self.uplink = self.create_publisher(AudioFrame, '/orangebot/uplink', WIRE)
        self.create_subscription(Control, '/orangebot/control', self.ack, WIRE)
        self.create_subscription(AudioFrame, '/orangebot/downlink', self.receive, WIRE)
        self.create_service(Trigger, '/orangebot/simulate', self.start)
        self.create_timer(1.0, self.heartbeat)
        self.create_timer(0.025, self.tick)

    def heartbeat(self):
        self.status.publish(DeviceState(turn=self.turn, phase=int(self.phase),
                                        next_offset=len(self.reply), errors=self.errors))

    def start(self, request, response):
        if self.phase not in (Phase.IDLE, Phase.DONE, Phase.FAILED):
            response.message = 'busy'
            return response
        self.turn = secrets.randbelow(0xffffffff) + 1
        self.reply.clear()
        self.offset = self.total = 0
        self.phase = Phase.UPLOADING
        self.started = self.progress = time.monotonic()
        self.heartbeat()
        self.send()
        response.success, response.message = True, str(self.turn)
        return response

    def send(self):
        self.sent = time.monotonic()
        self.uplink.publish(encode(pack(self.turn, self.audio, self.offset)))

    def fail(self):
        self.phase = Phase.FAILED
        self.errors += 1
        self.heartbeat()

    def ack(self, msg):
        if msg.turn != self.turn or self.phase in (Phase.IDLE, Phase.DONE, Phase.FAILED):
            return
        if msg.abort:
            self.fail()
        elif self.phase == Phase.UPLOADING and msg.next_offset == self.offset + FRAME:
            self.offset = msg.next_offset
            self.progress = time.monotonic()
            if self.offset == CAPTURE:
                self.phase = Phase.WAITING
                self.heartbeat()
            else:
                self.send()

    def receive(self, msg):
        frame = decode(msg)
        if frame.turn != self.turn or self.phase not in (Phase.WAITING, Phase.RECEIVING):
            return
        size = min(FRAME, frame.total - frame.offset)
        if (frame.offset == len(self.reply) and 0 < frame.total <= MAX_REPLY
                and frame.total % 2 == 0 and size > 0 and self.total in (0, frame.total)
                and not any(frame.pcm[size:])):
            self.total = frame.total
            self.reply.extend(frame.pcm[:size])
            self.progress = time.monotonic()
            self.phase = Phase.RECEIVING
            if len(self.reply) == self.total:
                self.phase = Phase.PLAYING
                self.get_logger().info(f'turn={self.turn} simulated playback bytes={self.total}')
        self.heartbeat()

    def tick(self):
        if self.phase in (Phase.IDLE, Phase.DONE, Phase.FAILED):
            return
        now = time.monotonic()
        elapsed = now - self.progress
        if self.phase == Phase.PLAYING:
            if elapsed >= self.total / 32000:
                self.phase = Phase.DONE
                self.heartbeat()
        elif elapsed > (90 if self.phase == Phase.WAITING else 5) or now - self.started > 150:
            self.fail()
        elif self.phase == Phase.UPLOADING and now - self.sent >= RETRY:
            self.send()


def main():
    run(Simulator)
