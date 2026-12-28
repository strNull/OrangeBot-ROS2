"""Probe a running mock graph using ROS services and the on-wire playback data."""

import time

import rclpy
from rclpy.node import Node
from std_srvs.srv import Trigger
from orangebot_interfaces.msg import AudioFrame, DeviceState
from orangebot_voice.common import WIRE
from orangebot_voice.providers import make_provider


def main():
    rclpy.init()
    probe = Node('orangebot_probe')
    deadline = time.monotonic() + 50
    frames, done = {}, {}

    def until(condition):
        while not condition():
            if time.monotonic() >= deadline:
                raise TimeoutError('ROS graph failed to complete the mock turn')
            rclpy.spin_once(probe, timeout_sec=0.1)

    def audio(frame):
        frames.setdefault(frame.turn, {})[frame.offset] = bytes(frame.pcm)

    def state(msg):
        if msg.phase == DeviceState.DONE:
            done[msg.turn] = msg.next_offset

    def call(client):
        future = client.call_async(Trigger.Request())
        until(future.done)
        return future.result()

    try:
        probe.create_subscription(AudioFrame, '/orangebot/downlink', audio, WIRE)
        probe.create_subscription(DeviceState, '/orangebot/device_state', state, WIRE)
        health = probe.create_client(Trigger, '/orangebot/health')
        simulate = probe.create_client(Trigger, '/orangebot/simulate')
        until(lambda: health.service_is_ready() and simulate.service_is_ready()
              and probe.count_publishers('/orangebot/downlink') == 1)
        until(lambda: call(health).success)
        for _ in range(2):
            result = call(simulate)
            assert result.success, result.message
            turn = int(result.message)
            until(lambda: turn in done and len(frames.get(turn, {})) == 40)
            audio_bytes = b''.join(frames[turn][i] for i in range(0, 16000, 400))
            assert done[turn] == 16000 and audio_bytes == make_provider().tts('test')
            until(lambda: 'gateway=idle' in call(health).message)
            print('PASS mock turn, 16000 PCM bytes received and checked', flush=True)
    finally:
        probe.destroy_node()
        rclpy.try_shutdown()


if __name__ == '__main__':
    main()
