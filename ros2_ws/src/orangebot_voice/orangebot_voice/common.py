"""Shared ROS runtime for the OrangeBot nodes."""

from array import array

import rclpy
from rclpy.executors import ExternalShutdownException
from rclpy.qos import QoSProfile, ReliabilityPolicy
from orangebot_interfaces.msg import AudioFrame

from .protocol import Frame

WIRE = QoSProfile(depth=4, reliability=ReliabilityPolicy.BEST_EFFORT)


def encode(frame):
    return AudioFrame(turn=frame.turn, offset=frame.offset, total=frame.total,
                      pcm=array('B', frame.pcm))


def decode(msg):
    return Frame(msg.turn, msg.offset, msg.total, bytes(msg.pcm))


def run(factory):
    rclpy.init()
    node = None
    try:
        node = factory()
        rclpy.spin(node)
    except (KeyboardInterrupt, ExternalShutdownException):
        pass
    finally:
        if node is not None:
            node.destroy_node()
        rclpy.try_shutdown()
