# 来源、依赖与公开范围

本仓库独立于历史 OrangeBot 固件及 WebHost 工程。历史工程未发现可直接套用的项目级开源许可证。仅发布项目自有的相关代码和本次新增内容，保留权利，暂未指定新的开源授权。ROS 包中的 `Proprietary` 反映这一状态。公开可读不代表对原工程或模型的再许可。

## 复用边界

- `firmware/main/legacy/capture.*`、`mic_config.h` 从原 `mic_smoke/main` 迁入。保留引脚、时钟、采样与 DMA 检查，改用调用方 PSRAM。Wi-Fi 代码来自原 `main/wifi_manager.*`，继续使用 STA 和断线退避，移除了 DHCP 地址输出。
- `board_audio.cpp` 沿用原项目对 I²S 播放格式、默认增益和清理顺序的约束，直接消费已收齐的 PCM。WebHost 通过本机 HTTP 契约复用，不分发其代码、数据和 Agent 依赖。
- 不打包旧二进制、模型、用户录音、屏幕厂商初始化表、第三方 SDK、示例凭据、私有配置、构建缓存或串口记录。独立 Git 历史不导入旧目录。测试中的 HTTP 数据由测试构造。

## 构建与运行时依赖

| 项目 | 上游许可和使用方式 |
| --- | --- |
| [ESP-IDF](https://github.com/espressif/esp-idf/blob/master/LICENSE) | 主体 Apache-2.0，各子组件另查原声明。外部工具链和 SDK |
| [micro-ROS ESP-IDF Component](https://github.com/micro-ROS/micro_ros_espidf_component/tree/5cd71f525eedc1e59a48e3a12184ba75b60b05b7) 与 [Agent](https://github.com/micro-ROS/micro-ROS-Agent/tree/jazzy) | Apache-2.0，构建时获取、容器运行。另见各仓库的 NOTICE、3rd-party-licenses.txt |
| [ROS 2 Jazzy](https://docs.ros.org/en/jazzy/) | 按包授权，如 [rclpy](https://github.com/ros2/rclpy/tree/jazzy) 为 Apache-2.0。使用系统安装 |
| [whisper.cpp](https://github.com/ggml-org/whisper.cpp) 与 [Ollama](https://github.com/ollama/ollama) | MIT，外部 CLI 与本地 HTTP 服务，权重许可独立 |
| [eSpeak NG](https://github.com/espeak-ng/espeak-ng) | GPL-3.0-or-later，通过独立命令行调用 |
| [FFmpeg](https://ffmpeg.org/legal.html) | LGPL-2.1-or-later 或适用的 GPL 等，取决于构建选项。通过独立命令行调用 |

后续若分发固件镜像、容器、语音包或权重，应按实际构建清单重新核对链接组件、版权声明、许可证和源码提供义务。这里仅发布源码与文档。
