# SentryProtocol

哨兵自主决策发送模块：把 Topic 上的决策请求写入 Referee 的哨兵决策数据并发送给裁判系统服务器 / Sentry decision sender Module that writes decision requests from Topics into the Referee sentry decision data and sends it to the referee system server

## 1. 模块作用 / Purpose

SentryProtocol 创建 5 个决策请求 Topic。接收回调只缓存最新目标，40 ms 专用线程合并目标后调用 `Referee::SubmitSentryTargets()`，由 Referee 根据裁判反馈决定是否发送哨兵决策数据（0x0120）。所有目标具有独立的 200 ms 接收超时和比赛阶段编号。过期或跨比赛阶段的目标停止主动重发。

| 默认 Topic | 类型 | 处理 |
| --- | --- | --- |
| `sentry_buy_bullet_num` | `uint16_t` | 本局非远程累计兑换发弹量目标 |
| `sentry_remote_buy_bullet_times` | `uint16_t` | 本局累计远程兑换发弹量次数目标 |
| `sentry_remote_buy_hp_times` | `uint16_t` | 本局累计远程兑换血量次数目标 |
| `sentry_buy_resurrection` | `bool` | 兑换立即复活请求 |
| `sentry_state` | `uint8_t` | 目标姿态（1–6） |

发送线程同时订阅 `referee_sentry_tp_name`（`Referee::RobotGameRefereePack`）。当反馈显示机器人阵亡（`max_hp != 0` 且 `remain_hp == 0`）时确认复活，存活或比赛阶段切换时清除确认。`OnMonitor()` 保留生成代码调用接口。`SetSwitchMode(State)` 与姿态 Topic 一样更新缓存目标。`referee` 为 `nullptr` 时跳过发送。

SentryProtocol creates five decision request Topics. Callbacks cache the latest target. A dedicated 40 ms worker combines the targets and calls `Referee::SubmitSentryTargets()`, which uses official referee feedback and sends sentry decision data (0x0120) when needed. Each cached target has a 200 ms reception timeout and a match phase epoch. Expired targets and targets from other epochs stop triggering retries.

| Default Topic | Type | Handling |
| --- | --- | --- |
| `sentry_buy_bullet_num` | `uint16_t` | Cumulative non-remote projectile exchange target for the match |
| `sentry_remote_buy_bullet_times` | `uint16_t` | Cumulative remote projectile exchange count target for the match |
| `sentry_remote_buy_hp_times` | `uint16_t` | Cumulative remote HP exchange count target for the match |
| `sentry_buy_resurrection` | `bool` | Immediate revival exchange request |
| `sentry_state` | `uint8_t` | Target posture (1–6) |

The worker owns the `referee_sentry_tp_name` (`Referee::RobotGameRefereePack`) subscription and confirms revival when the referee summary indicates death (`max_hp != 0` and `remain_hp == 0`). It clears confirmation when the robot is alive or the phase epoch changes. `OnMonitor()` retains the generated-code entry point. `SetSwitchMode(State)` caches posture just like the posture Topic. With `referee` set to `nullptr`, sends are skipped.

## 2. 构造接口 / Constructor

```cpp
SentryProtocol(Referee* referee,
               const char* referee_sentry_tp_name = "robot_game_ref",
               const char* buy_bullet_topic_name = "sentry_buy_bullet_num",
               const char* remote_buy_bullet_times_topic_name = "sentry_remote_buy_bullet_times",
               const char* remote_buy_hp_times_topic_name = "sentry_remote_buy_hp_times",
               const char* buy_resurrection_topic_name = "sentry_buy_resurrection",
               const char* state_topic_name = "sentry_state");
```

依赖：

- `referee`：`Referee*`，Referee 实例的指针。

配置参数：

- `referee_sentry_tp_name`：订阅的裁判摘要 Topic，默认 `"robot_game_ref"`（`Referee` 的默认 `referee_robot_game_tp_name`）。
- `buy_bullet_topic_name`：自主兑换发弹量 Topic，默认 `"sentry_buy_bullet_num"`。
- `remote_buy_bullet_times_topic_name`：远程兑换发弹量 Topic，默认 `"sentry_remote_buy_bullet_times"`。
- `remote_buy_hp_times_topic_name`：远程兑换血量 Topic，默认 `"sentry_remote_buy_hp_times"`。
- `buy_resurrection_topic_name`：兑换立即复活 Topic，默认 `"sentry_buy_resurrection"`。
- `state_topic_name`：切换姿态 Topic，默认 `"sentry_state"`。

Dependencies:

- `referee`: `Referee*`, pointer to the Referee instance.

Configuration parameters:

- `referee_sentry_tp_name`: subscribed referee summary Topic, default `"robot_game_ref"` (the default `referee_robot_game_tp_name` of `Referee`).
- `buy_bullet_topic_name`: Topic for the autonomous projectile exchange, default `"sentry_buy_bullet_num"`.
- `remote_buy_bullet_times_topic_name`: Topic for the remote projectile exchange, default `"sentry_remote_buy_bullet_times"`.
- `remote_buy_hp_times_topic_name`: Topic for the remote HP exchange, default `"sentry_remote_buy_hp_times"`.
- `buy_resurrection_topic_name`: Topic for the immediate revival exchange, default `"sentry_buy_resurrection"`.
- `state_topic_name`: Topic for the posture switch, default `"sentry_state"`.

## 3. Topic

| Topic（默认名称） | 方向 | 类型 | 说明 |
| --- | --- | --- | --- |
| `referee_sentry_tp_name`（`robot_game_ref`） | 订阅 | `Referee::RobotGameRefereePack` | 裁判摘要，发送线程用于判断是否阵亡 |
| `buy_bullet_topic_name`（`sentry_buy_bullet_num`） | 创建并订阅 | `uint16_t` | 非远程累计兑换发弹量目标 |
| `remote_buy_bullet_times_topic_name`（`sentry_remote_buy_bullet_times`） | 创建并订阅 | `uint16_t` | 累计远程兑换发弹量次数目标 |
| `remote_buy_hp_times_topic_name`（`sentry_remote_buy_hp_times`） | 创建并订阅 | `uint16_t` | 累计远程兑换血量次数目标 |
| `buy_resurrection_topic_name`（`sentry_buy_resurrection`） | 创建并订阅 | `bool` | 兑换立即复活 |
| `state_topic_name`（`sentry_state`） | 创建并订阅 | `uint8_t` | 切换姿态 |

| Topic (default name) | Direction | Type | Meaning |
| --- | --- | --- | --- |
| `referee_sentry_tp_name` (`robot_game_ref`) | Subscribe | `Referee::RobotGameRefereePack` | Referee summary, used by the worker to detect death |
| `buy_bullet_topic_name` (`sentry_buy_bullet_num`) | Create and subscribe | `uint16_t` | Cumulative non-remote projectile exchange target |
| `remote_buy_bullet_times_topic_name` (`sentry_remote_buy_bullet_times`) | Create and subscribe | `uint16_t` | Cumulative remote projectile exchange count target |
| `remote_buy_hp_times_topic_name` (`sentry_remote_buy_hp_times`) | Create and subscribe | `uint16_t` | Cumulative remote HP exchange count target |
| `buy_resurrection_topic_name` (`sentry_buy_resurrection`) | Create and subscribe | `bool` | Immediate revival exchange |
| `state_topic_name` (`sentry_state`) | Create and subscribe | `uint8_t` | Posture switch |

## 4. 配置示例 / Configuration Example

`xrobot instance add QDU-Robomaster/SentryProtocol` 写入的实例，`referee` 填写为 `QDU-Robomaster/Referee` 实例，指针依赖写成 `'&id'`：

An instance written by `xrobot instance add QDU-Robomaster/SentryProtocol`, with `referee` set to a `QDU-Robomaster/Referee` instance, pointer dependencies written as `'&id'`:

```yaml
modules:
  - module: QDU-Robomaster/SentryProtocol
    id: SentryProtocol_0
    args:
      - referee: '&ref'
      - referee_sentry_tp_name: "robot_game_ref"
      - buy_bullet_topic_name: "sentry_buy_bullet_num"
      - remote_buy_bullet_times_topic_name: "sentry_remote_buy_bullet_times"
      - remote_buy_hp_times_topic_name: "sentry_remote_buy_hp_times"
      - buy_resurrection_topic_name: "sentry_buy_resurrection"
      - state_topic_name: "sentry_state"
```

被引用的 `Referee` 实例列在本实例之前。

The referenced `Referee` instance is listed before this instance.

## 5. 依赖与硬件 / Dependencies and Hardware

依赖：

- `QDU-Robomaster/Referee@27referee` 提供哨兵决策数据、`SubmitSentryTargets()` 和 `robot_game_ref` 摘要 Topic。
- LibXR。

硬件：经 `Referee` 连接裁判系统的串口。

Dependencies:

- `QDU-Robomaster/Referee@27referee` provides the sentry decision data, `SubmitSentryTargets()` and the `robot_game_ref` summary Topic.
- LibXR.

Hardware: the UART to the referee system, provided through `Referee`.
