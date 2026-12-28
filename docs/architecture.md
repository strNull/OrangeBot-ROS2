# 从原型到 ROS 2

## 先确定原系统做了什么

根据本地硬件验收、驱动源码和 2026-12-01 的最新安装记录复核。这里的“已安装”只描述历史记录，本次没有连接开发板。

| 项目 | 已核对的原机配置 | 新路线的处理 |
| --- | --- | --- |
| 主控 | ESP32-S3-DevKitC-1 v1.1，N8R8，8 MiB Flash，8 MiB 八线 PSRAM | 独立 ESP-IDF 6.0 系列工程、同一存储布局 |
| 输入 | 单颗 INMP441，BCLK 4、WS 5、SD 6，左声道 | 保留 16 kHz Philips 双 32 位槽，取左槽高 16 位，丢弃前 8192 帧 |
| 输出 | MAX98357A，BCLK 15、LRC 16、DIN 17，4 Ω / 3 W 扬声器 | 两个 16 位槽复制单声道，幅值除以 10，起始填零并等待 DMA 排空 |
| 显示和灯 | ST7789P Rev2，240×284，SPI2 DIN 11、CLK 12、CS 10、DC 9、RST 8、BL 7，WS2812 在 GPIO38 | 本版不初始化，避免引入厂商表及与音频竞争 |
| 固件 | ESP-IDF 6.0.3、ESP-SR 2.6.0，最新安装记录为 `official-wake-silence-12` | 旧版 WakeNet、提示音、可调静音、接话、显示、灯效和 WebSocket 路线留在旧工程 |
| 主机 | ASP.NET Core WebHost、AgentKernel 会话和模型服务。控制走 WebSocket，录音上传和回答下载走 HTTP | 用独立服务封装模型边界，可显式接回现有 WebHost，不要求复制私有工程 |

取证依据包括旧工程的 `HARDWARE_BRINGUP.md`、`lcd_smoke/BOARD_VALIDATION.md`、`official_runtime_update/validation/CURRENT-STATE.md`、`main/audio_playback.cpp`、`main/silence_capture.cpp` 和 WebHost 的 Speech / Agent 端点。早期 README 中的 2 MB、v3 入口已过时。实际两条音频驱动均申请 I²S1，故首版一次只让一个任务持有一个方向。原机 1300 ms 静音阈值的真人体验仍不能从安装记录推断。

## 一轮对话

```mermaid
sequenceDiagram
    actor U as 操作者
    participant E as ESP32-S3
    participant A as micro-ROS Agent
    participant G as 音频网关
    participant S as ASR
    participant M as 对话模型
    participant T as TTS
    U->>E: 联网后短按 BOOT
    E->>E: 预热、录制、释放 RX
    loop 160 个上行帧
        E->>A: AudioFrame
        A->>G: uplink
        G-->>A: Control.next_offset
        A-->>E: 上行确认
    end
    G->>S: Recognize(PCM)
    S-->>G: 文本
    G->>M: Converse(文本)
    M-->>G: 回答
    G->>T: Synthesize(回答)
    T-->>G: PCM
    loop 最多 800 个下行帧
        G->>A: downlink
        A->>E: AudioFrame
        E-->>A: DeviceState.next_offset
        A-->>G: 下行确认
    end
    E->>E: 完整收齐后播放、排空、释放 TX
    E-->>A: DONE 或 FAILED
    A-->>G: 终态
```

网关 `orangebot_audio` 通过异步 ROS 服务驱动三个独立 Python 进程。服务内部可以同步等待各自的模型。网关仍能收心跳、处理取消、补发帧。每个阶段的请求与响应通过 ROS 服务调用的 future 关联，旧轮次回调无法写入新轮次。

## 通信契约

话题均使用绝对路径、volatile、best effort。主机 KEEP_LAST 深度 4，设备使用 rclc best-effort 配置，RMW 静态历史池目标为 4。订阅端请求 reliable 将不能匹配 best-effort 发布者。ROS 2 服务沿用默认可靠 QoS。硬件使用域 0，以下消息统一来自 [orangebot_interfaces](../ros2_ws/src/orangebot_interfaces)。

| 话题 | 方向 | 类型 | 含义 |
| --- | --- | --- | --- |
| `/orangebot/uplink` | 板 → 网关 | AudioFrame | 录音块 |
| `/orangebot/control` | 网关 → 板 | Control | `next_offset` 确认连续接收的录音字节数，`abort` 终止当前轮。没有开麦命令 |
| `/orangebot/downlink` | 网关 → 板 | AudioFrame | 回答音频块 |
| `/orangebot/device_state` | 板 → 网关 | DeviceState | `turn, phase, errors, next_offset`。此处偏移是回答的累计接收字节数，约每秒及阶段变化、收到回答帧时发布 |

| 服务 | 类型 | 行为 |
| --- | --- | --- |
| `/orangebot/asr` | Recognize | 64,000 字节 PCM → ok、识别文本 |
| `/orangebot/chat` | Converse | 识别文本 → ok、回答文本 |
| `/orangebot/tts` | Synthesize | 回答文本 → ok、最多 320,000 字节 PCM |
| `/orangebot/health` | std_srvs/Trigger | 检查心跳和三个服务可发现性，返回阶段、累计错误与缺失服务。不会探测模型或产生推理费用 |
| `/orangebot/cancel` | std_srvs/Trigger | 请求终止活跃轮次，丢弃迟到结果。不能撤销已经开始的模型执行或费用 |
| `/orangebot/simulate` | std_srvs/Trigger | 仅模拟器提供，成功后返回轮次号，无权触发板端 |

### 字节与时序

- PCM 是 16,000 Hz、单声道、16 位有符号小端裸数据。每秒 32,000 字节。只在 CLI / HTTP 边界添加 WAV 头或解码 MP3。
- `AudioFrame` 由三个 uint32 字段 `turn, offset, total` 和固定 `uint8[400] pcm` 组成，字段合计 412 字节。偏移从 0 起，单位为字节。尾帧右侧补零，按 total 截取。接收方拒绝奇数长度、越界、错位、跨轮及不一致的长度。
- 每帧相当于 12.5 ms 音频，适配 512 字节 XRCE UDP MTU 并为协议头留余量。上行 160 帧，下行最多 800 帧。每个方向最多一帧未确认，100 ms 未确认重发同一帧。收齐后重复上行只补确认，同一回答只播放一次。网关保留最近 32 个已关闭轮次号，重启会清空。
- 这是先录后传、整段播放的实验。传输耗时约为帧数乘实测往返时延，再加重传时间。例如 5 ms 往返时延下，2 秒录音上传约 0.8 秒。该数字为估算。高时延链路应先测 RTT，再评估窗口化传输或压缩。
- 控制通道不承载音频。设备端一个 320,000 字节 PSRAM 区先存采集再存回答，I²S DMA 和回调留在内部内存。音频任务栈 8192 字节、ROS 任务栈 16384 字节。队列移交所有权，断线时先取消，等待音频任务归还后才可复用。板端停用 Wi-Fi 省电以降低确认延迟，需实测功耗。
- 状态值为 0 空闲、1 采集、2 上传、3 等待推理、4 接收、5 播放、6 完成、7 失败。6/7 保留到新一轮。只有 6 表示设备报告播放结束。收齐帧仅代表内存已就绪。

### 故障与恢复

| 现象 | 处理 |
| --- | --- |
| Agent 不在线、Wi-Fi 中断 | STA 退避重连，探测配置地址，正常运行时约每秒 ping。失败则终止该轮，逆序销毁实体并尝试重建。恢复后要重新按键 |
| 帧丢失或重复 | 重发、按连续字节数确认。板端收发连续 5 秒无进展结束此轮，不用重复帧延长超时 |
| 心跳消失 | 网关 4 秒后标为 offline，取消在途请求。服务不可用或返回错误也会发 abort |
| 等待模型过久 | 网关推理上限 85 秒，板端 90 秒。整轮分别 145 / 150 秒。终止后不自动重放模型请求 |
| I²S 清理不确定 | 本次启动锁定音频。检查硬件和日志后再重启，不在残留通道上启动第二个方向 |

单个 ROS 域只接一个终端，模拟器与板不可并用。轮次号用于相关性校验，不提供身份认证。XRCE UDP 与默认 DDS 链路未提供这里所需的隐私隔离。请在可信、隔离的实验网运行，限制 UDP 8888 和 ROS 发现范围，不对公网暴露。避免对真实会话录制 rosbag 或打印音频话题。

## 选型与资料

- [官方 ESP-IDF Component](https://github.com/micro-ROS/micro_ros_espidf_component/tree/5cd71f525eedc1e59a48e3a12184ba75b60b05b7) 负责交叉编译、rclc 和类型支持。[micro-ROS Agent](https://github.com/micro-ROS/micro-ROS-Agent/tree/jazzy) 负责在 DDS 网络中代理 MCU 实体。
- [Micro XRCE-DDS 的流与 MTU](https://micro-xrce-dds.docs.eprosima.com/en/latest/client.html) 和 [ROS 2 QoS](https://docs.ros.org/en/jazzy/Concepts/Intermediate/About-Quality-of-Service-Settings.html) 是分帧和匹配策略的依据。
- 评估了 [audio_common](https://github.com/ros-drivers/audio_common/tree/ros2)。其 AudioData 定义是变长字节数组，缺少本实验需要的轮次及偏移。设备侧采用定长消息，主机通过 [FFmpeg](https://ffmpeg.org/ffmpeg.html) 完成音频解码和重采样，复用成熟工具。
