from launch import LaunchDescription
from launch.actions import DeclareLaunchArgument
from launch.conditions import IfCondition
from launch.substitutions import LaunchConfiguration
from launch_ros.actions import Node


def generate_launch_description():
    provider = LaunchConfiguration('provider')
    common = {'package': 'orangebot_voice', 'output': 'screen'}
    return LaunchDescription([
        DeclareLaunchArgument('provider', default_value='mock',
                              choices=['mock', 'local', 'webhost']),
        DeclareLaunchArgument('simulate', default_value='false', choices=['true', 'false']),
        Node(**common, executable='audio'),
        *(Node(**common, executable=stage, parameters=[{'provider': provider}])
          for stage in ('asr', 'chat', 'tts')),
        Node(**common, executable='simulator',
             condition=IfCondition(LaunchConfiguration('simulate'))),
    ])
