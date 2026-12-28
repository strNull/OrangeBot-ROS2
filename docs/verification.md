# 验证记录

本记录将编译、状态机仿真、真实 ROS 进程和硬件运行分开。实验基线为 [6d41d4f](https://github.com/strNull/OrangeBot-ROS2/commit/6d41d4f5e98644cc6c19c2aa2bcd7fada053cc5b)，使用模拟输入和模型，未读取板卡、写入 Flash、调用真实 WebHost 或付费推理。

## 已执行

| 范围 | 证据与结论 |
| --- | --- |
| 主机单元测试 | Windows，Python 3.12。18 项全部通过，包括 FFmpeg 8.0 重采样、10 秒边界、HTTP 契约、丢帧、迟到结果、重启和取消。HTTP 使用内存测试响应，未访问真实模型 |
| C++ 和 Python 状态机互通 | MinGW 和 Linux g++ 均运行 100 轮，注入 4,294 次随机丢失和 100 次强制丢失最终上传确认，并插入重复帧。逐字节比对成功，每轮仅一次推理。使用虚拟时钟，无 DDS 和射频链路 |
| 板端传输单测 | C++17，`-Wall -Wextra -Werror -pedantic`。检查按键防抖、边界、重复播放、重传、取消及超时，最长回复 320,000 字节 |
| [Linux ROS 2 Jazzy](https://github.com/strNull/OrangeBot-ROS2/actions/runs/52214624115/job/161466222127) | Flake8 与包构建通过。Linux 镜像中 17 项通过，1 项因没有 FFmpeg 跳过，该项已在 Windows 实测。两个 ROS 包生成并加载。五个进程连续跑通两轮，每轮输入 64,000 字节，模拟终端按实际收到的 16,000 字节 PCM 与参考信号比对，网关返回 DONE 和 idle |
| ESP-IDF 本机检查 | v6.0.3 的分区工具验证 CSV。使用本机 Xtensa 15.2.0 和 IDF 头文件检查采集、播放和 Wi-Fi 三个源文件。完整编译另见下方 Linux 证据 |

协议探针最初使用额外的 best-effort 订阅者。一次 CI 中模拟终端已完成播放，但旁路探针等待帧集超时。随后调整为直接检验接收端缓冲区及同轮网关终态，保留部署时 QoS。另通过失败用例复现并修复了设备重启或终态丢失后旧回答影响下一轮的问题。

## 为什么需要第二次固件构建

仓库默认留空 SSID，驱动在此条件下提前返回。编译器可以移除后续的 Wi-Fi 实现。[空配置构建](https://github.com/strNull/OrangeBot-ROS2/actions/runs/52213600331/job/161462962142) 的 BIN 为 393,168 字节。CI 随后改用合成的 `orangebot-ci.invalid`，不提供真实密码，也不上传产物。相同板端源码的 [联网路径构建](https://github.com/strNull/OrangeBot-ROS2/actions/runs/52214624115/job/161466222497) 产生 908,944 字节 BIN，3 MiB 应用分区剩余约 71%。

流水线进一步用 `xtensa-esp-elf-nm` 验证了 `esp_wifi_start`、`rmw_uros_ping_agent` 和 AudioFrame 的 micro-XRCE-DDS 类型支持确实存在于 ELF。此检查能排除链路代码未参与链接的假阳性，不能证明设备已连上 Agent。上游交叉构建有 GCC 扩展和 ROS 生成工具警告。对 SDK 内部头文件的警告未做屏蔽。

容器镜像可用以下摘要复核。运行 `docker run` 时可将标签换成对应的 `仓库名@sha256:摘要`。micro-ROS 组件固定在 `5cd71f525eedc1e59a48e3a12184ba75b60b05b7`，其传递依赖仍有浮动分支，不能保证二进制逐位相同。

| 镜像 | 本次拉取的摘要 |
| --- | --- |
| ROS 2 Jazzy | `ros@sha256:87607f86c5b50042f4f0c966554e0e0b8ebf31b95834b7fd37855a81995be363` |
| ESP-IDF v6.0.3-1870-g4e4ef3a9d6c | `espressif/idf@sha256:368b78d448f2da4540805120f0a228f075a0816b46ac11c62740cce9ec6607d8` |

## 实板前仍需确认

- [ ] 物理板卡身份、I²S 左槽、功放方向、PSRAM 分配及启动余量。按键前保持闭麦，断线恢复后不自行录音。
- [ ] 真实 Wi-Fi 上 micro-ROS Agent 的发现、双向消息、断线销毁与重建。测量 RTT、端到端延迟、丢包、内存、栈高水位和关闭省电的功耗影响。
- [ ] 上板验证首词留存、2 秒录音边界、播放音量、削波、DMA 尾音和静音噪声。完成连续十轮、播放中取消、重启 Agent 和断网恢复。
- [ ] 使用本地模型进行中文短句识别、真实推理和合成，单独记录各阶段耗时与听感。原 WebHost 需在获准的配置下独立联调。
- [ ] 评估唤醒词、可调静音与屏幕反馈迁移。当前实现每轮需要新按键，暂不支持连续对话、边录边传、打断或多终端并用。

## 复核方法

在 [部署实验](lab.md) 的环境中运行 `bash scripts/check.sh`、`bash scripts/build-host.sh`、`bash scripts/smoke.sh`。硬件构建使用单独的 IDF shell。验收以同一 Git 提交、实际输出和相应测试条件为准。发布检查仅覆盖本仓库 Git 历史、待发布路径与已知敏感模式，未包含外部服务、原工程及其私有配置。
