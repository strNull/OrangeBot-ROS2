# Linux 部署与联调实验

目标环境为原生 Ubuntu 24.04（推荐 x86-64）、Bash、ROS 2 Jazzy、ESP-IDF 6.0 系列、ESP32-S3 N8R8。先做 A 和 B，以上两项不需要开发板、声卡、模型或云账号。以下命令从仓库根目录执行。ROS 和 IDF 请分开终端，避免自动加载两套 Python 环境。

## A · 安装开发环境

已有 ROS 2 Jazzy 可从构建步骤开始。新系统先对照 [Jazzy 官方 Ubuntu 安装指南](https://docs.ros.org/en/jazzy/Installation/Ubuntu-Install-Debs.html) 检查系统为 noble、区域为 UTF-8，软件源包括 noble-updates 与 noble-backports，完成系统常规更新。以下为 Ubuntu 24.04 的安装示例。

```bash
. /etc/os-release
echo "$VERSION_CODENAME"
locale
sudo apt update
sudo apt install -y git curl software-properties-common build-essential
sudo add-apt-repository -y universe
base=https://github.com/ros-infrastructure/ros-apt-source/releases
version=$(curl -fsSL -o /dev/null -w '%{url_effective}' "$base/latest")
version=${version##*/}
curl -fL "$base/download/$version/ros2-apt-source_${version}.noble_all.deb" \
  -o /tmp/ros2-apt-source.deb
sudo apt install -y /tmp/ros2-apt-source.deb
sudo apt update
sudo apt install -y ros-jazzy-ros-base ros-dev-tools ros-jazzy-ros2launch \
  ros-jazzy-std-srvs ros-jazzy-rosidl-default-generators python3-flake8 ffmpeg
```

```bash
git clone https://github.com/strNull/OrangeBot-ROS2.git
cd OrangeBot-ROS2
bash scripts/check.sh
python3 -m flake8 ros2_ws/src tests
bash scripts/build-host.sh
bash scripts/smoke.sh
```

`check.sh` 仅依赖 Python 3.11+ 和 C++17 编译器，缺少 FFmpeg 时仅跳过其集成用例。`build-host.sh` 构建消息包和节点包。`smoke.sh` 在本机域 72 启动五个独立进程，清除可选录音与 WebHost 开关，执行两轮并退出。运行前确保这个实验域没有其他节点。每次应看到两条 `PASS mock turn`。默认测试音只在内存中比对。

也可用与 CI 同系列的 ROS 容器做无板实验。在已安装 Docker 的 Linux 主机执行以下命令。容器内构建只写临时副本，宿主机目录只读。

```bash
docker run --rm -v "$PWD:/source:ro" ros:jazzy-ros-base bash -ec '
  mkdir /lab && cd /lab
  cp -r /source/{scripts,tests,firmware,ros2_ws} .
  bash scripts/check.sh
  bash scripts/build-host.sh
  bash scripts/smoke.sh'
```

建议从干净克隆启动容器，不要复制本机已有的 build / install。容器默认无板运行，不需要映射串口。

### 单独运行丢包实验

在 Linux 仓库根目录编译一个小型 C 接口，将真实固件传输状态机交给 Python 驱动。

```bash
mkdir -p build
g++ -std=c++17 -O2 -fPIC -shared tests/wire_adapter.cpp -o build/wire_adapter.so
PYTHONPATH=ros2_ws/src/orangebot_voice python3 tests/wire_sim.py build/wire_adapter.so
```

随机种子为 203，每个方向均注入约 5% 的随机丢失和部分重复帧。每轮额外丢掉最后一个上传 ACK，检查网关是否只调用一次推理。用 2、398、400、402、16000、319998 和 320000 字节的回复覆盖末帧和上限，验证接收区与原始数据完全相同。该实验使用虚拟时钟，不测无线网络吞吐量。

## B · 手动观察消息、服务和故障

终端 1 启动模拟终端和四个主机进程。

```bash
export ROS_DOMAIN_ID=72 ROS_AUTOMATIC_DISCOVERY_RANGE=LOCALHOST
bash scripts/start.sh simulate:=true provider:=mock
```

终端 2 使用相同的环境和工作空间。其他观察终端也要执行最初三行。

```bash
source /opt/ros/jazzy/setup.bash
source ros2_ws/install/local_setup.bash
export ROS_DOMAIN_ID=72 ROS_AUTOMATIC_DISCOVERY_RANGE=LOCALHOST
ros2 node list
ros2 topic list -t
ros2 topic info /orangebot/uplink --verbose
ros2 interface show orangebot_interfaces/msg/AudioFrame
ros2 service list -t | grep orangebot
ros2 service call /orangebot/health std_srvs/srv/Trigger '{}'
ros2 service call /orangebot/simulate std_srvs/srv/Trigger '{}'
ros2 topic echo /orangebot/device_state --qos-reliability best_effort --once
```

观察 `online=True`、`missing=none`，触发返回非零 turn。模拟器直接从 2 上传开始，最终 phase=6 且 next_offset=16000。网关日志显示相同轮次的 `completed reply_bytes=16000`。状态可能快速变化，可先在第三个终端持续 echo，去掉 `--once`。没有扬声器输出是预期行为。

尝试以下三项实验，记录现象和恢复方式。

1. 在忙时再次调用 simulate，观察是否返回 busy。在线路较快时可改用下面的失效实验。
2. 关闭终端 1，用 `bash scripts/start.sh simulate:=false` 重启，观察 health 不再报告设备在线。可在另一终端 `ros2 run orangebot_voice simulator`，恢复后再触发一轮。停止单独的模拟器，约 4 秒后重新查 health。
3. 在活跃轮次执行 `ros2 service call /orangebot/cancel std_srvs/srv/Trigger '{}'`，观察 FAILED 或已空闲。确定性的丢包、重复、错序、超时与取消在 `tests/test_protocol.py` 和 `tests/test_transfer.cpp` 中复现，不需要修改网络配置。

## C · 本地模型与原 WebHost

### 使用已有本地模型

先检查可用磁盘、模型授权和离线资源。下列命令只安装本地工具。若已有可执行程序和中文多语言权重，跳到环境变量设置。

```bash
sudo apt install -y cmake espeak-ng ffmpeg
git clone --depth 1 https://github.com/ggml-org/whisper.cpp.git "$HOME/whisper.cpp"
cmake -S "$HOME/whisper.cpp" -B "$HOME/whisper.cpp/build" -DCMAKE_BUILD_TYPE=Release
cmake --build "$HOME/whisper.cpp/build" --target whisper-cli -j2
export PATH="$HOME/whisper.cpp/build/bin:$PATH"
whisper-cli --help
espeak-ng --voices | grep cmn
ffmpeg -version
```

按 [whisper.cpp 模型说明](https://github.com/ggml-org/whisper.cpp/tree/master/models) 准备多语言 ggml-base.bin，英文专用 .en 模型不适合中文。按 [Ollama Linux 指南](https://docs.ollama.com/linux) 安装 Ollama。主机需提前备有 `qwen2.5:0.5b`。如需联网预取，分别用官方 `models/download-ggml-model.sh base` 和 `ollama pull qwen2.5:0.5b`。下载前核对来源与权重许可，启动脚本不自动下载。

在独立终端启动 `OLLAMA_NO_CLOUD=1 ollama serve`。已用系统服务运行时，在服务进程设置该变量并重启该服务，避免启动第二个实例。通过 `ollama list` 确认本地模型。执行模型时只访问 127.0.0.1 的 11434 端口，使用 [非流式 chat](https://docs.ollama.com/api/chat)。

```bash
export ROS_DOMAIN_ID=72 ROS_AUTOMATIC_DISCOVERY_RANGE=LOCALHOST
export PATH="$HOME/whisper.cpp/build/bin:$PATH"
export ORANGEBOT_WHISPER_MODEL="$HOME/whisper.cpp/models/ggml-base.bin"
export ORANGEBOT_SIM_WAV="$HOME/short-question.wav"
bash scripts/start.sh simulate:=true provider:=local
```

用获得授权的 0 到 2 秒之间的非空 16 kHz、单声道、PCM16 WAV，短于两秒会补零。模拟器只装入这一份文件，不采集声卡。再从 B 的终端 2 调用 simulate。默认静音输入可能无法被真实 ASR 识别。模拟器完成时输出回答字节数，需上板或独立检查 TTS 才能判断听感。CLI 超时 15 秒，FFmpeg 超时 5 秒，HTTP socket 超时 15 秒。过慢的 CPU、空识别、过长的回复或模型未就绪会导致本轮失败。

### 可选复用原服务

WebHost 路线**可能产生费用、写入对话记忆或触发工具**。仅在明确允许且服务端配置符合用途时开启。实验和 CI 一律不需要它。服务与 ROS 主机同机，在原 WebHost 的 LAN 模式运行，仅使用本机回环接口。

| 变量 | 配置 |
| --- | --- |
| `ORANGEBOT_ALLOW_WEBHOST` | 必须为 `1`，并指定 `provider:=webhost` |
| `ORANGEBOT_WEBHOST_URL` | 只允许 `http://127.0.0.1:<端口>`，不跟随重定向 |
| `ORANGEBOT_WEBHOST_TOKEN` | 按服务端要求在进程环境中提供，不放入启动参数、ROS 参数或版本库 |
| `ORANGEBOT_MODEL_PROFILE` | 可选的已有配置 ID，空值使用服务端默认值 |

接口依次为 `POST /api/speech/asr`（audio/wav，读取 text）、`POST /api/agent/chat`（message、modelProfileId、requestId、sourceKind=asr，要求 completed，优先 speechText）、`POST /api/speech/tts`（text，返回 audio/mpeg）。FFmpeg 将 MP3 解码为规定格式。每阶段只请求一次，禁用或失败时不会回退到其他提供方。原服务端的设备会话、音频令牌和工具授权并未迁移到 ROS。

## D · 编译 ESP32-S3 固件

建议用新的 Linux shell，不能 source ROS。可使用已配置的 ESP-IDF 6.0 系列，执行 `source "$IDF_PATH/export.sh"`。也可使用与 CI 同系列的官方容器构建。宿主机需安装 [Docker Engine](https://docs.docker.com/engine/install/ubuntu/)。从新克隆目录执行，容器使用专用构建副本，不挂载设备。

```bash
docker run --rm -it -v "$PWD:/source:ro" espressif/idf:release-v6.0 bash
mkdir /lab && cd /lab
cp -r /source/{firmware,ros2_ws,scripts} .
source "$IDF_PATH/export.sh"
python3 -m pip install catkin_pkg colcon-common-extensions lark
bash scripts/prepare-firmware.sh
cd firmware
idf.py set-target esp32s3
idf.py build
idf.py size
```

容器从第二行起执行，退出后副本和产物会消失。要保留构建结果，可改用本地安装的 IDF，从仓库根目录执行上面从 source 起的步骤。组件源码固定在脚本内的提交号，传递依赖由上游 Makefile 拉取 Jazzy 等分支。初次构建需要访问 GitHub 和包源，网络或上游变更会影响复现。容器标签跟随发行分支，验收时请记录实际镜像摘要、IDF 版本、组件提交和构建时间。

`prepare-firmware.sh` 在忽略目录放入官方组件并把相同的接口包链接至 `firmware/extra_ros_packages`。消息或 app-colcon.meta 改动后，在 firmware 目录执行 `idf.py clean-microros`、`idf.py reconfigure`、`idf.py build`，主机也重新构建并重新 source。不要把会产生大量文件的 SDK 拉到 ROS 工作空间内。

### 联调准备

1. 在 `firmware/` 执行 `idf.py menuconfig`。在 **OrangeBot station** 填写 2.4 GHz 实验网 SSID 和口令。在 **micro-ROS Settings** 选择 XRCE-DDS、WLAN，配置 Linux 主机实际可达的 IPv4 和 8888。组件自带示例的 Wi-Fi 字段不参与连接。默认 192.0.2.1 是文档保留地址，空 SSID 时设备不会开启录音。
2. 重新执行 `idf.py build`。本地 sdkconfig、构建日志、ELF 和 BIN 都可能含网络信息，不要上传。确认 N8R8、分区与引脚一致。旧系统另有模型区、NVS 和回退流程，勿在原机执行 erase-flash、全量 flash 或复制旧私有配置。
3. 仅对明确可覆盖的独立实验板，核对串口和备份后，常规 ESP-IDF 命令为 `idf.py -p /dev/ttyACM0 flash monitor`。请按实际设备替换端口。这个命令会写闪存，本轮没有执行。原机应沿用原项目的镜像核验、保护分区和回退流程。
4. 在可信 Linux 实验网启动 `bash scripts/agent.sh`。使用 host 网络的官方 Agent 容器监听 UDP 8888，不需要 privileged。若在 ROS 容器中部署网关，需确保它与 Agent 的 DDS 发现和数据可达。优先用原生 Linux 主机。

```bash
# 主机终端，先结束 B 的模拟器和网关
unset ROS_AUTOMATIC_DISCOVERY_RANGE ORANGEBOT_SIM_WAV
export ROS_DOMAIN_ID=0
bash scripts/start.sh simulate:=false provider:=mock
```

观察终端同样设域 0，加载 ROS 和工作空间，按 B 的命令检查 health 和 device_state。确认板端输出 Agent connected，再松开 BOOT、短按至少 40 ms，约半秒后说一句短话。复位时不要按住 BOOT。先验证录音与测试音，再切换到 local。没有授权时不做实机录音。

## E · 排查和验收记录

| 现象 | 先查什么 |
| --- | --- |
| colcon 找不到包或出现 Python ABI 错误 | 使用 Ubuntu 24.04 系统 Python，确认不是 IDF venv，重新 source 两个 setup 文件 |
| IDF 配置阶段超时、嵌套 colcon 构建失败 | 新 shell 中检查 `ROS_DISTRO` 为空、GitHub 可达、IDF Python 依赖齐全。找最早出现的 clone 或编译错误 |
| ESP 反复等待 Agent | 板上 DHCP、Agent IP 是否仍为文档地址、UDP 8888、防火墙、AP 客户端隔离和容器 host 网络 |
| Agent 显示会话但 ROS 无数据 | 域 0、同版接口定义、DDS 发现范围和 QoS。执行 `ros2 topic info --verbose /orangebot/device_state` |
| 经常 FAILED | 记录阶段与错误计数。上传时测 RTT，推理时查三个服务及模型就绪情况，播放时查下行长度和 I²S 错误 |
| 无声、噪声或截字 | 核对左槽、供电与共地、BCLK/WS 顺序、放大器接线。排除 512 ms 预热窗口、2 秒采集边界、音频格式或静音输入 |
| 重启 Agent 后未恢复 | 确认实体已重新出现，等 health 恢复后重新按键。若报告 cleanup 锁定，排查 I²S 后重新启动板卡 |

每次联调建议记录 Git SHA、版本、提供方、轮次号、各阶段耗时、重传次数、空闲堆栈与 PSRAM、终态、是否只播放一次和听感。可用 `ros2 topic echo /orangebot/device_state --qos-reliability best_effort` 观察阶段，重传次数需单独统计重复偏移。断网、重启 Agent、播放中取消和连续十轮都应单独验收。保留脱敏统计，不公开录音、转写、网络标识或服务配置。
