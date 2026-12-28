#!/usr/bin/env bash
# Use a separate domain so the synthetic turns cannot hit a live voice graph.
set -eo pipefail
cd "$(dirname "$0")/.."
source /opt/ros/jazzy/setup.bash
source ros2_ws/install/local_setup.bash
export ROS_DOMAIN_ID=72 ROS_AUTOMATIC_DISCOVERY_RANGE=LOCALHOST
unset ORANGEBOT_SIM_WAV ORANGEBOT_ALLOW_WEBHOST ORANGEBOT_WEBHOST_TOKEN
# The probe spins the fifth node itself to inspect its acknowledged audio.
setsid bash scripts/start.sh provider:=mock simulate:=false &
launch_pid=$!
cleanup() {
    kill -TERM -- "-$launch_pid" 2>/dev/null || true
    wait "$launch_pid" || true
}
trap cleanup EXIT
timeout 65s python3 tests/ros_smoke.py
