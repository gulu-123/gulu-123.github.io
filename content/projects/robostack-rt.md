---
title: "RoboStack-RT：500 Hz 差速底盘控制仿真"
description: "用 ROS 2 和虚拟 CAN FD 搭建双轮控制闭环，验证断链恢复，并在负载下将周期绝对抖动 P99 从 1.83 ms 降至 0.19 ms。"
summary: "在单台 Ubuntu 虚拟机上复现差速底盘通信故障，测量 500 Hz 控制周期抖动，对比 Fast DDS 与 Zenoh 的同机消息延迟。"
status: "个人项目 · 纯软件仿真"
stack: ["C++17", "ROS 2 Jazzy", "SocketCAN", "Linux"]
weight: -1
hideMeta: true
ShowToc: true
ShowPostNavLinks: false
---

[查看 GitHub 源码 →](https://github.com/gulu-123/RoboStack-RT) · [故障回归记录](https://github.com/gulu-123/RoboStack-RT/blob/main/docs/fault_regression_report.md) · [压测报告与原始数据](https://github.com/gulu-123/RoboStack-RT/blob/main/docs/benchmark_report.md)

500 Hz 意味着每隔 2 ms 就要发出一帧轮速指令。给 Linux 加上 CPU 和内存负载后，指令还能按时到达吗？如果通信中断，恢复后的第一帧又会发什么？

为了让这两个问题可以反复验证，我在一台 Ubuntu 24.04 虚拟机里搭了一套差速底盘。下面的数据来自 2026 年 12 月 3 日的仿真实验，测量范围限于虚拟 CAN 和同机进程通信。

## 一条轮速指令如何走完闭环

`diff_drive_controller` 把底盘线速度和角速度换算成左右轮的目标转速。`ros2_control` 硬件插件把目标转速编码成 CAN FD 指令帧（RPDO），通过 `vcan0` 发给独立运行的电机模拟器。模拟器计算双轮惯性响应，再把编码器反馈发回插件，供下一轮控制读取。

帧编解码和 CRC32 校验放在独立的 C++17 协议库里，驱动和模拟器共用同一套实现。协议库和模拟器都能脱离 ROS 2 运行，驱动中的故障判断也可以用[单元测试](https://github.com/gulu-123/RoboStack-RT/blob/main/src/robostack_hw_can/test/test_can_hw_core.cpp)单独验证。

## 断链恢复后，先发零速急停

我用[回归脚本](https://github.com/gulu-123/RoboStack-RT/blob/main/scripts/run_fault_regression.py)分别注入丢帧、CRC 错误和链路中断，检查总线上实际出现的指令。三类故障共 **20 轮全部通过**。

| 故障 | 通过轮数 | 最长急停指令等待时间 | 最长恢复时间 |
| --- | ---: | ---: | ---: |
| 丢帧 | 7/7 | 51.99 ms | 21.95 ms |
| CRC 错误 | 7/7 | 5.36 ms | 21.22 ms |
| 链路中断 | 6/6 | 9.78 ms | 29.76 ms |

断链期间总线保持静默，因此这一组从**请求重新启用接口**开始计时。6 轮中，恢复后的第一帧轮速指令均为零速急停。随后可以观察到 `kDisable` 握手，再恢复非零轮速指令。表中的时间反映指令变化，实际车辆的制动距离和停车时间还需要实车测量。

## 控制器没有告警，总线还有多少长周期

在 6 vCPU 虚拟机上，我用 `stress-ng` 施加相同的 CPU 和内存负载。基线组使用默认的 CFS 调度，调优组启用 `SCHED_FIFO(80)`、锁定内存，并将控制线程和模拟器分别绑定到 CPU 1 和 CPU 2。

两组各预热 1,000 帧，再采集 100,000 个周期。[旁路探针](https://github.com/gulu-123/RoboStack-RT/blob/main/src/robostack_benchmark/src/vcan_jitter_probe.cpp)读取内核接收时间戳，计算相邻指令帧的间隔与目标 2 ms 相差多少。

| 指标 | 基线 | 实时调优后 |
| --- | ---: | ---: |
| 周期绝对抖动 P99 | 1,834.48 µs | 189.48 µs |
| 周期绝对抖动 P99.9 | 3,052.50 µs | 471.67 µs |
| 帧间隔超过 2.5 ms | 3,522 次 | 42 次 |
| 控制器超期告警 | 225 次 | 0 次 |

这组调优让 **P99 绝对抖动下降了 89.67%**。控制器日志记录控制循环超期，探针记录总线上两帧之间的间隔。只看日志就会漏掉那 42 个较长的间隔，这也是我保留独立探针的原因。

## 单独测量 ROS 2 消息延迟

我另外启动一对发布和订阅进程，固定 200 Hz 频率和 QoS，测量从发布到进入订阅回调的时间。这个实验没有施加前面的压测负载，每种组合采集 5,000 条消息。

| 消息载荷 | Fast DDS P99 | Zenoh P99 |
| --- | ---: | ---: |
| 64 B | 273.81 µs | 432.42 µs |
| 4 KiB | 259.30 µs | 348.68 µs |
| 64 KiB | 317.21 µs | 453.34 µs |

本轮三档载荷下，Fast DDS 的 P99 都更低。每组只测了一次，顺序固定为先 Fast DDS、后 Zenoh。跨主机通信或不同网络负载下的表现仍需另外验证。

## 复现实验

按[仓库说明](https://github.com/gulu-123/RoboStack-RT#一键复现)安装 ROS 2 Jazzy 依赖、配置 `vcan0` 并完成编译。在仓库根目录启动标准闭环后，可以在另一个终端检查控制器状态。

```bash
# 终端 1
source /opt/ros/jazzy/setup.bash
source install/setup.bash
ros2 launch robostack_bringup bringup.launch.py
```

```bash
# 终端 2
source /opt/ros/jazzy/setup.bash
source install/setup.bash
ros2 control list_controllers
ros2 control list_hardware_interfaces
```

复跑故障回归和基准测试前，先停止手动启动的闭环与速度发布器。测试脚本会自行启动所需进程。实时组还需要按仓库说明配置调度和锁内存权限，重新登录后生效。
