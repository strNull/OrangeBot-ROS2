# OrangeBot ROS 2

[![Verify OrangeBot](https://github.com/strNull/OrangeBot-ROS2/actions/workflows/verify.yml/badge.svg?branch=main)](https://github.com/strNull/OrangeBot-ROS2/actions/workflows/verify.yml)　[部署指南](docs/lab.md) · [通信协议与时序图](docs/architecture.md) · [验证记录](docs/verification.md)

OrangeBot 是一套基于 **ESP32-S3、micro-ROS 和 ROS 2 Jazzy** 的分布式智能语音交互系统。工程在已有 OrangeBot 的 ESP32-S3 音频硬件与驱动基础上，引入 micro-ROS 设备通信，将 Linux 主机上的语音识别、语言模型推理和语音合成拆分为独立 ROS 2 服务。更换语音后端时，设备固件和音频协议保持不变。

**已跑通 ROS 2 多进程语音交互软件闭环，完成 ESP32-S3 固件构建及跨语言通信验证。**

- **端到端软件联调：** 模拟终端上传 PCM 音频，音频网关依次调用 ASR、LLM、TTS 服务，回传测试音并确认模拟播放完成。五个 ROS 2 进程连续完成两轮对话。
- **可靠通信：** C++ / Python 状态机通过 100 轮故障注入，接收音频逐字节一致，每轮只触发一次推理请求。
- **工程构建：** ESP32-S3 固件完成交叉编译和链接，ROS 2 Jazzy 与 ESP32-S3 两项 CI 任务均通过。

## 已完成的工程验证

| 验证对象 | 实测结果 |
| --- | --- |
| ROS 2 多进程通信 | 模拟终端、网关和三个服务进程完成 **2 轮**对话。每轮上传 64,000 字节 PCM，回传 16,000 字节测试音，终端缓冲区逐字节校验通过 |
| C++ 与 Python 状态机 | **100 轮**故障注入，包含 **4,294 次随机丢包**和 **100 次最终上传确认丢失**。音频完整，未重复触发推理 |
| ESP32-S3 交叉编译 | ESP-IDF 编译与链接通过。固件 908,944 字节，3 MiB 应用分区剩余约 71%。已核对 Wi-Fi、Agent 探测和消息类型支持符号 |
| Windows 自动化测试 | 18 项 Python 测试全部通过，覆盖 FFmpeg 重采样和音频长度边界。C++17 传输测试通过 |
| Linux 与 GitHub Actions | [ROS 2 Jazzy 和 ESP32-S3 两项任务均通过](https://github.com/strNull/OrangeBot-ROS2/actions/runs/52214624115)。Linux 上 17 项 Python 测试通过，1 项 FFmpeg 测试因镜像缺少该工具而跳过 |

**实验复现：** 多进程联调运行于 ROS 2 Jazzy，采用模拟终端和 mock 语音后端；通信故障注入使用虚拟时钟，ESP32-S3 固件验证采用 ESP-IDF 编译与链接。完整实验条件、镜像版本、运行日志及各项验证范围见[验证记录](docs/verification.md)。

## 系统架构

```mermaid
flowchart TB
    MCU["ESP32-S3 · micro-ROS<br/>I²S 录音与播放"] <-->|Wi-Fi · XRCE-DDS / UDP| Agent["micro-ROS Agent"]
    Agent <-->|音频帧、确认与状态| Gateway
    Sim["模拟终端"] <-->|相同话题| Gateway
    subgraph ROS["Linux · ROS 2 Jazzy"]
        Gateway["音频网关"]
        Gateway <-->|录音 / 文本| ASR["① ASR 语音识别"]
        Gateway <-->|文本 / 回答| LLM["② LLM 对话推理"]
        Gateway <-->|回答 / 音频| TTS["③ TTS 语音合成"]
    end
```

每轮对话由音频网关依次调用 ASR、LLM 和 TTS。网关异步等待服务响应，期间仍可处理设备心跳、重传和取消。模拟终端与开发板使用同一组消息，单个 ROS 域内选择一种终端运行。

## 核心功能与工程设计

### 设备与音频

固件复用 OrangeBot 的 I²S 采集驱动与 Wi-Fi 重连逻辑。ESP32-S3-DevKitC-1 N8R8 通过 INMP441 采音、MAX98357A 播放。两者共用 I²S1，由独立的 FreeRTOS 音频任务分时控制。

按下 BOOT 后，设备预热 512 ms，采集 2 秒单声道 PCM16 音频。录音和回答共用 320,000 字节 PSRAM 缓冲区，最长可接收 10 秒回答，收齐后再播放。

### 消息、服务与恢复

- **音频分帧**　16 kHz 单声道 PCM16 每秒占 32,000 字节。每个 `AudioFrame` 携带 400 字节音频、轮次号、偏移和总长度，2 秒录音分成 160 帧。
- **QoS 与重传**　设备话题使用 best effort 和 volatile，ROS 2 服务使用 reliable。每个方向只保留一帧等待确认，100 ms 未收到确认就重发。网关收到重复的末帧时只补发确认，避免重复推理。
- **状态与恢复**　设备约每秒发布一次心跳。网关超过 4 秒未收到状态便取消当前轮次。设备断线后重连 Wi-Fi、探测 Agent 并重建通信实体，恢复后需重新按键。
- **监控与控制**　`/orangebot/health` 返回设备阶段、累计错误和服务可用性。通过 `/orangebot/cancel` 可终止当前轮次，网关会丢弃迟到的结果。

### 语音后端

| 运行模式 | 处理方式 |
| --- | --- |
| `mock`（默认） | 固定识别文本、回答和测试音，可重复核对整条软件链路 |
| `local` | whisper.cpp 识别中文，Ollama 执行推理，eSpeak NG 合成语音，FFmpeg 转换音频格式 |
| `webhost` | 接入原 OrangeBot WebHost 的 ASR、Agent 和 TTS 接口。需显式启用，服务端可能调用付费接口 |

## 快速开始

在 **Ubuntu 24.04** 上准备 ROS 2 Jazzy、colcon、Git 和支持 C++17 的 g++。从新系统安装或使用 Docker，请参阅 [Linux 部署指南](docs/lab.md)。默认测试不需要开发板、声卡或模型账号。

```bash
git clone https://github.com/strNull/OrangeBot-ROS2.git
cd OrangeBot-ROS2
bash scripts/check.sh
bash scripts/build-host.sh
bash scripts/smoke.sh
```

`check.sh` 运行单元测试和 100 轮故障注入。`build-host.sh` 构建接口与节点包。`smoke.sh` 启动五个进程，成功时输出两次 `PASS mock turn` 并退出。

**手动观察一轮对话**　从仓库根目录打开两个终端。先在终端 1 启动节点。

```bash
export ROS_DOMAIN_ID=72 ROS_AUTOMATIC_DISCOVERY_RANGE=LOCALHOST
bash scripts/start.sh simulate:=true provider:=mock
```

在终端 2 检查节点和服务，确认 `online=True` 且 `missing=none` 后触发对话。

```bash
source /opt/ros/jazzy/setup.bash
source ros2_ws/install/local_setup.bash
export ROS_DOMAIN_ID=72 ROS_AUTOMATIC_DISCOVERY_RANGE=LOCALHOST
ros2 node list
ros2 service call /orangebot/health std_srvs/srv/Trigger '{}'
ros2 service call /orangebot/simulate std_srvs/srv/Trigger '{}'
ros2 topic echo /orangebot/device_state --qos-reliability best_effort
```

观察同一轮次的 `phase` 和 `next_offset`。在默认模式下，`phase=6` 表示模拟播放完成，`next_offset=16000` 表示回答已全部接收。按 Ctrl+C 结束观察。

## 项目目录

```text
firmware/                             ESP-IDF 工程与分区配置
  main/                               micro-ROS 节点、音频驱动与传输状态机
ros2_ws/src/
  orangebot_interfaces/{msg,srv}/     设备消息与主机服务定义
  orangebot_voice/                    网关、语音服务、后端适配器与模拟终端
scripts/                              构建、启动、Agent 与联调脚本
tests/                                单元测试、跨语言故障注入与 ROS 2 验证
docs/                                 架构、部署与实验记录
```

## 后续研发计划

- [ ] **链路性能与恢复**　测量无线通信的往返时延、重传次数和内存余量，完善 Agent 重启与播放中取消的恢复流程。
- [ ] **中文语音评测**　用同一组短句分别测量识别、推理和合成耗时，检查首词、尾音和整轮响应时间。
- [ ] **交互能力迁移**　评估原 OrangeBot 的本地唤醒、可调静音检测与屏幕反馈，验证连续对话中的音频资源切换。

[硬件与协议细节](docs/architecture.md) · [部署与排障](docs/lab.md) · [依赖及第三方许可](THIRD_PARTY.md)
