#!/usr/bin/env bash
set -eo pipefail
cd "$(dirname "$0")/.."
export PYTHONPATH="$PWD/ros2_ws/src/orangebot_voice${PYTHONPATH:+:$PYTHONPATH}"
python3 -m compileall -q ros2_ws/src tests
python3 -m unittest discover -s tests -v
mkdir -p build
g++ -std=c++17 -Wall -Wextra -Werror -pedantic tests/test_transfer.cpp -o build/test_transfer
./build/test_transfer
g++ -std=c++17 -Wall -Wextra -Werror -pedantic -O2 -fPIC -shared \
    tests/wire_adapter.cpp -o build/wire_adapter.so
python3 tests/wire_sim.py build/wire_adapter.so
