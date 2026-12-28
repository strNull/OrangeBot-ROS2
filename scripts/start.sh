#!/usr/bin/env bash
set -eo pipefail
cd "$(dirname "$0")/.."
source /opt/ros/jazzy/setup.bash
source ros2_ws/install/local_setup.bash
exec ros2 launch orangebot_voice voice.launch.py "$@"
