"""Each provider stage has its own ROS process and serial service callback."""

from array import array

from rclpy.node import Node
from orangebot_interfaces.srv import Recognize, Converse, Synthesize

from .common import run
from .providers import make_provider


class Service(Node):
    def __init__(self, stage, service_type):
        super().__init__('orangebot_' + stage)
        mode = self.declare_parameter('provider', 'mock').value
        invoke = getattr(make_provider(mode), stage)

        def handle(request, response):
            try:
                result = invoke(bytes(request.pcm) if stage == 'asr' else request.text)
                if stage == 'tts':
                    response.pcm = array('B', result)
                else:
                    response.text = result
                response.ok = True
            except Exception as exc:
                # No exception details, request content, tokens or PCM in logs.
                self.get_logger().error(f'{stage} failed ({type(exc).__name__})')
                response.ok = False
            return response

        self.create_service(service_type, '/orangebot/' + stage, handle)
        self.get_logger().info(f'{stage} provider={mode}')


def asr():
    run(lambda: Service('asr', Recognize))


def chat():
    run(lambda: Service('chat', Converse))


def tts():
    run(lambda: Service('tts', Synthesize))
