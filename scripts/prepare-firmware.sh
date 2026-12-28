#!/usr/bin/env bash
# Stages dependencies only. Keep the IDF and ROS shell environments separate.
set -eo pipefail
cd "$(dirname "$0")/../firmware"
if [[ -n "${ROS_DISTRO:-}" || -n "${AMENT_PREFIX_PATH:-}" ]]; then
    echo 'Start a fresh ESP-IDF shell without ROS setup.bash.' >&2
    exit 2
fi
component=components/micro_ros_espidf_component
revision=5cd71f525eedc1e59a48e3a12184ba75b60b05b7
mkdir -p components extra_ros_packages
if [[ ! -d "$component/.git" ]]; then
    git clone --no-checkout https://github.com/micro-ROS/micro_ros_espidf_component.git "$component"
    git -C "$component" checkout --detach "$revision"
fi
if [[ "$(git -C "$component" rev-parse HEAD)" != "$revision" ]] ||
   ! git -C "$component" diff --quiet HEAD --; then
    echo "Expected a clean component at $revision. Check $component." >&2
    exit 1
fi
# The upstream makefile follows symlinks when importing extra ROS packages.
link=extra_ros_packages/orangebot_interfaces
if [[ ! -e "$link" ]]; then
    ln -s ../../ros2_ws/src/orangebot_interfaces "$link"
fi
test "$link" -ef ../ros2_ws/src/orangebot_interfaces
echo 'Ready. Build from firmware/ with idf.py build (no flashing).'
