"""Run the simulator as the probe and compare its actual playback buffer."""

import time

import rclpy
from std_srvs.srv import Trigger
from orangebot_voice.protocol import Phase
from orangebot_voice.providers import make_provider
from orangebot_voice.simulator import Simulator


def main():
    rclpy.init()
    probe = Simulator()
    deadline = time.monotonic() + 50

    def until(condition):
        while not condition():
            if time.monotonic() >= deadline:
                raise TimeoutError(f'turn={probe.turn} phase={probe.phase.name} '
                                   f'received={len(probe.reply)}')
            rclpy.spin_once(probe, timeout_sec=0.1)

    def call(client):
        future = client.call_async(Trigger.Request())
        until(future.done)
        return future.result()

    try:
        health = probe.create_client(Trigger, '/orangebot/health')
        simulate = probe.create_client(Trigger, '/orangebot/simulate')
        until(lambda: health.service_is_ready() and simulate.service_is_ready()
              and probe.count_publishers('/orangebot/downlink') == 1)
        until(lambda: call(health).success)
        for _ in range(2):
            result = call(simulate)
            assert result.success, result.message
            turn = int(result.message)
            until(lambda: probe.phase in (Phase.DONE, Phase.FAILED))
            assert probe.turn == turn and probe.phase == Phase.DONE
            assert len(probe.reply) == 16000 and probe.reply == make_provider().tts('test')
            until(lambda: f'turn={turn} device=DONE' in call(health).message)
            assert 'gateway=idle' in call(health).message
            print('PASS mock turn, 16000 PCM bytes received and checked', flush=True)
    finally:
        probe.destroy_node()
        rclpy.try_shutdown()


if __name__ == '__main__':
    main()
