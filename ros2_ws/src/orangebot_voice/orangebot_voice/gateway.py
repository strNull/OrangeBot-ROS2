"""Single-threaded ROS gateway. Inference never blocks the device executor."""

from array import array
import time

from rclpy.node import Node
from std_srvs.srv import Trigger
from orangebot_interfaces.msg import AudioFrame, Control, DeviceState
from orangebot_interfaces.srv import Recognize, Converse, Synthesize

from .common import WIRE, decode, encode, run
from .protocol import Bridge


class Gateway(Node):
    def __init__(self):
        super().__init__('orangebot_audio')
        self.commands = self.create_publisher(Control, '/orangebot/control', WIRE)
        self.speaker = self.create_publisher(AudioFrame, '/orangebot/downlink', WIRE)
        self.bridge = Bridge(time.monotonic, self.control,
                             lambda f: self.speaker.publish(encode(f)),
                             self.infer, self.get_logger().info)
        self.create_subscription(AudioFrame, '/orangebot/uplink',
                                 lambda msg: self.bridge.frame(decode(msg)), WIRE)
        self.create_subscription(DeviceState, '/orangebot/device_state', self.state, WIRE)
        self.clients_by_stage = {
            'asr': self.create_client(Recognize, '/orangebot/asr'),
            'chat': self.create_client(Converse, '/orangebot/chat'),
            'tts': self.create_client(Synthesize, '/orangebot/tts'),
        }
        self.pending = None
        self.was_online = False
        self.create_service(Trigger, '/orangebot/health', self.health)
        self.create_service(Trigger, '/orangebot/cancel', self.cancel)
        self.create_timer(0.025, self.tick)

    def state(self, msg):
        self.bridge.state(msg.turn, msg.phase, msg.next_offset, msg.errors)

    def control(self, turn, offset, abort):
        self.commands.publish(Control(turn=turn, next_offset=offset, abort=abort))

    def health(self, request, response):
        missing = [k for k, client in self.clients_by_stage.items()
                   if not client.service_is_ready()]
        turn, phase, errors = self.bridge.device
        online = self.bridge.online()
        response.success = online and not missing
        response.message = (f'online={online} turn={turn} device={phase.name} errors={errors} '
                            f'gateway={self.bridge.stage} missing={",".join(missing) or "none"}')
        return response

    def cancel(self, request, response):
        response.success = bool(self.bridge.turn)
        response.message = 'abort requested' if response.success else 'idle'
        self.bridge.cancel()
        return response

    def tick(self):
        self.bridge.tick()
        online = self.bridge.online()
        if online != self.was_online:
            self.get_logger().info('device online' if online else 'device offline')
            self.was_online = online
        if self.pending and self.pending[0] != self.bridge.turn:
            self.pending[1].cancel()
            self.pending = None

    def infer(self, turn, pcm):
        self.call(turn, 'asr', Recognize.Request(pcm=array('B', pcm)))

    def call(self, turn, stage, request):
        client = self.clients_by_stage[stage]
        if not client.service_is_ready():
            self.bridge.cancel(f'{stage} unavailable')
            return
        try:
            future = client.call_async(request)
        except Exception:
            self.bridge.cancel(f'{stage} dispatch failed')
            return
        self.pending = (turn, future)
        future.add_done_callback(lambda f: self.complete(turn, stage, f))

    def complete(self, turn, stage, future):
        if self.pending != (turn, future) or self.bridge.turn != turn:
            return
        self.pending = None
        try:
            response = future.result()
            if not response.ok:
                self.bridge.cancel(f'{stage} rejected request')
            elif stage == 'asr':
                self.call(turn, 'chat', Converse.Request(text=response.text))
            elif stage == 'chat':
                self.call(turn, 'tts', Synthesize.Request(text=response.text))
            else:
                self.bridge.result(turn, bytes(response.pcm))
        except Exception:
            self.bridge.cancel(f'{stage} response failed')


def main():
    run(Gateway)
