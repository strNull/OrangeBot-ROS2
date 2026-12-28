#!/usr/bin/env bash
set -eu
# Native Linux networking, no privileged devices or filesystem mounts.
exec docker run --rm --network host microros/micro-ros-agent:jazzy udp4 --port 8888 -v4
