# OrangeBot ROS 2

[![Verify OrangeBot](https://github.com/strNull/OrangeBot-ROS2/actions/workflows/verify.yml/badge.svg)](https://github.com/strNull/OrangeBot-ROS2/actions/workflows/verify.yml)

把 ESP32-S3 语音终端的采集、传输、识别、推理、合成和播放拆开验证。开发板负责音频时序，Linux 主机承担计算密集的模型推理。固件和模拟器使用相同的 ROS 消息。

[Linux 部署与联调实验](docs/lab.md) · [硬件、时序与通信协议](docs/architecture.md) · [验证记录与待测项](docs/verification.md) · [第三方说明](THIRD_PARTY.md)

```mermaid
flowchart LR
  subgraph MCU["ESP32-S3 · ESP-IDF"]
    MIC["INMP441"] --> RX["I²S1 采集"]
    RX --> DEV["micro-ROS 节点"]
    DEV --> TX["I²S1 播放"]
    TX --> AMP["MAX98357A"]
  end
  DEV <-->|"Wi-Fi · XRCE-DDS / UDP"| AG["micro-ROS Agent"]
  subgraph HOST["Ubuntu 24.04 · ROS 2 Jazzy"]
    AG <-->|"音频帧、确认、状态"| GW["音频网关"]
    SIM["模拟终端"] <-->|"无板实验"| GW
    GW -->|"PCM"| ASR["ASR 服务"]
    ASR -->|"文本"| GW
    GW <-->|"问题和答复"| LLM["对话服务"]
    GW <-->|"答复和 PCM"| TTS["TTS 服务"]
  end
```

**先做无板实验。** 在已安装 ROS 2 Jazzy、colcon、g++ 的 Ubuntu 24.04 主机执行以下命令。默认模式不使用麦克风、扬声器、模型或付费接口。

```bash
git clone https://github.com/strNull/OrangeBot-ROS2.git
cd OrangeBot-ROS2
bash scripts/check.sh
bash scripts/build-host.sh
bash scripts/smoke.sh
```

验收目标是看到两次 `PASS mock turn`。探针通过 ROS 服务触发模拟终端，逐字节核对每轮下行的 16,000 字节测试音。`check.sh` 不需要 ROS 环境，包含 C++ 设备状态机和 Python 网关之间的 100 轮丢包仿真。

| 路线 | 输入和输出 | 适用场景 |
| --- | --- | --- |
| `mock`（默认） | 固定识别文本、固定回答、0.5 秒测试音 | 验证 ROS 通信、状态机、重传和播放流程 |
| `local` | whisper.cpp → Ollama → eSpeak NG / FFmpeg | 使用预装的本地模型完成真实语音处理 |
| `webhost` | 原 OrangeBot WebHost 的 ASR、Agent 与 TTS 接口 | 显式启用后复用既有后端，可能涉及云调用、工具执行和费用 |

硬件路线使用 ESP32-S3-DevKitC-1 v1.1 N8R8。联网后松开再按 BOOT 才触发一次录音。每轮预热 512 ms，采集 2 秒，完整接收最长 10 秒的回答后播放。首版优先验证单设备半双工链路。旧系统的自动唤醒、可调静音、显示与灯效保持独立。

- `firmware/` 包含 ESP-IDF 工程、板级适配、Wi-Fi 和 micro-ROS 节点。
- `ros2_ws/src/orangebot_interfaces/` 是两端共同使用的消息及服务定义。
- `ros2_ws/src/orangebot_voice/` 包含音频网关、三个服务进程、后端适配器和模拟器。
- `tests/` 与 `scripts/` 提供离线测试、构建和联调入口。

本项目处于研发阶段。构建通过不能证明实际音质、声学时序或板端稳定性。脚本不自动烧录，勿在原设备直接覆盖旧分区、模型及配置。依赖与发布范围见 [第三方说明](THIRD_PARTY.md)。
