#pragma once

// clang-format off
/* === MODULE MANIFEST V2 ===
module_description: 哨兵自主决策发送模块：把 Topic 上的决策请求写入 Referee 的哨兵决策数据并发送给裁判系统服务器 / Sentry decision sender Module that writes decision requests from Topics into the Referee sentry decision data and sends it to the referee system server
depends:
- id: QDU-Robomaster/Referee
  ref: 27referee
=== END MANIFEST === */
// clang-format on

#include <cstdint>
#include <optional>

#include "Referee.hpp"
#include "libxr_def.hpp"
#include "message.hpp"
#include "mutex.hpp"
#include "thread.hpp"
#include "timebase.hpp"

/**
 * @brief 哨兵自主决策发送模块。
 *        Sentry decision sender Module.
 *
 * @details 缓存上位机的本局累计购买目标和姿态请求，由独立线程每 40 ms 合并处理。
 *          Referee 根据裁判反馈确认累计值并按官方协议发送 0x0120。
 *          Caches the host's cumulative purchase targets and posture requests for
 *          a dedicated 40 ms worker. Referee validates them against official
 *          feedback and sends the combined 0x0120 decision data.
 */
class SentryProtocol
{
 public:
  /**
   * @brief 哨兵姿态。
   *        Sentry posture.
   */
  using State = Referee::State;

  /**
   * @brief 构造 SentryProtocol，订阅裁判摘要 Topic 并创建、注册 5 个决策请求 Topic。
   *        Construct SentryProtocol, subscribe to the referee summary Topic and create
   *        and register the 5 decision request Topics.
   *
   * @param referee Referee 实例；为 `nullptr` 时跳过所有发送。
   *                Referee instance; all sending is skipped when `nullptr`.
   * @param referee_sentry_tp_name 订阅的裁判摘要 Topic 名称。
   *                               Name of the subscribed referee summary Topic.
   * @param buy_bullet_topic_name 自主累计兑换发弹量目标 Topic 名称。
   *                              Name of the cumulative projectile exchange target Topic.
   * @param remote_buy_bullet_times_topic_name 远程累计兑换弹量次数目标 Topic 名称。
   *                                           Name of the cumulative remote projectile
   *                                           exchange count target Topic.
   * @param remote_buy_hp_times_topic_name 远程累计兑换血量次数目标 Topic 名称。
   *                                       Name of the cumulative remote HP exchange
   *                                       count target Topic.
   * @param buy_resurrection_topic_name 兑换立即复活 Topic 名称。
   *                                    Name of the immediate revival exchange Topic.
   * @param state_topic_name 切换姿态 Topic 名称。
   *                         Name of the posture switch Topic.
   */
  SentryProtocol(
      Referee* referee, const char* referee_sentry_tp_name = "robot_game_ref",
      const char* buy_bullet_topic_name = "sentry_buy_bullet_num",
      const char* remote_buy_bullet_times_topic_name = "sentry_remote_buy_bullet_times",
      const char* remote_buy_hp_times_topic_name = "sentry_remote_buy_hp_times",
      const char* buy_resurrection_topic_name = "sentry_buy_resurrection",
      const char* state_topic_name = "sentry_state")
      : referee_(referee),
        referee_suber_(referee_sentry_tp_name),
        buy_bullet_topic_(LibXR::Topic::CreateTopic<uint16_t>(buy_bullet_topic_name)),
        remote_buy_bullet_times_topic_(
            LibXR::Topic::CreateTopic<uint16_t>(remote_buy_bullet_times_topic_name)),
        remote_buy_hp_times_topic_(
            LibXR::Topic::CreateTopic<uint16_t>(remote_buy_hp_times_topic_name)),
        buy_resurrection_topic_(
            LibXR::Topic::CreateTopic<bool>(buy_resurrection_topic_name)),
        state_topic_(LibXR::Topic::CreateTopic<uint8_t>(state_topic_name))
  {
    RegisterTopic<uint16_t, &SentryProtocol::OnBuyBulletTopic>(buy_bullet_topic_);
    RegisterTopic<uint16_t, &SentryProtocol::OnRemoteBuyBulletTopic>(
        remote_buy_bullet_times_topic_);
    RegisterTopic<uint16_t, &SentryProtocol::OnRemoteBuyHpTopic>(
        remote_buy_hp_times_topic_);
    RegisterTopic<bool, &SentryProtocol::OnBuyResurrectionTopic>(buy_resurrection_topic_);
    RegisterTopic<uint8_t, &SentryProtocol::OnStateTopic>(state_topic_);

    if (referee_ != nullptr)
    {
      revival_epoch_ = referee_->GetSentryCommandEpoch();
    }
    referee_suber_.StartWaiting();
    if (referee_ != nullptr)
    {
      thread_.Create(this, ThreadFunction, "SentryProtocol", 1536,
                     LibXR::Thread::Priority::MEDIUM);
    }
  }

  /**
   * @brief 缓存哨兵姿态目标，交由发送线程处理。
   *        Cache the sentry posture target for the sending thread.
   */
  void SetSwitchMode(State state)
  {
    const auto VALUE = static_cast<uint8_t>(state);
    if (VALUE >= 1 && VALUE <= 6)
    {
      CacheTarget(posture_, state);
    }
  }

  /** @brief 裁判摘要由发送线程处理 / The worker owns the referee subscription. */
  void OnMonitor() {}

 private:
  static constexpr uint32_t SEND_PERIOD_MS = 40;
  // The host repeats targets every 33.3 ms. Stop driving expired host requests.
  static constexpr uint32_t TARGET_TIMEOUT_MS = 200;

  template <typename Data>
  struct CachedTarget
  {
    std::optional<Data> value;
    uint32_t received_ms = 0;
    uint32_t epoch = 0;

    std::optional<Data> Get(uint32_t current_epoch, uint32_t now) const
    {
      if (epoch != current_epoch ||
          static_cast<uint32_t>(now - received_ms) >= TARGET_TIMEOUT_MS)
      {
        return std::nullopt;
      }
      return value;
    }
  };

  static uint32_t Now()
  {
    return static_cast<uint32_t>(LibXR::Timebase::GetMilliseconds());
  }

  template <typename Data, void (SentryProtocol::*HANDLER)(Data)>
  void RegisterTopic(LibXR::Topic& topic)
  {
    auto callback = LibXR::Topic::Callback::Create(
        [](bool in_isr, SentryProtocol* self, const Data& data)
        {
          // SharedTopic dispatches these commands in its receiving thread.
          if (!in_isr)
          {
            (self->*HANDLER)(data);
          }
        },
        this);
    topic.RegisterCallback(callback);
  }

  template <typename Data>
  void CacheTarget(CachedTarget<Data>& cache, Data value)
  {
    if (referee_ == nullptr)
    {
      return;
    }

    const uint32_t EPOCH = referee_->GetSentryCommandEpoch();
    const uint32_t RECEIVED_MS = Now();
    LibXR::Mutex::LockGuard lock(mutex_);
    cache = {value, RECEIVED_MS, EPOCH};
  }

  void OnBuyBulletTopic(uint16_t buy_bullet_num)
  {
    CacheTarget(bullet_num_, buy_bullet_num);
  }

  void OnRemoteBuyBulletTopic(uint16_t buy_bullet)
  {
    CacheTarget(remote_bullet_times_, buy_bullet);
  }

  void OnRemoteBuyHpTopic(uint16_t buy_hp) { CacheTarget(remote_hp_times_, buy_hp); }

  void OnBuyResurrectionTopic(bool buy_resurrection)
  {
    CacheTarget(buy_resurrection_, buy_resurrection);
  }

  void OnStateTopic(uint8_t state) { SetSwitchMode(static_cast<State>(state)); }

  static void ThreadFunction(SentryProtocol* self)
  {
    while (true)
    {
      const uint32_t START_MS = Now();
      self->ProcessOnce();
      const uint32_t ELAPSED_MS = Now() - START_MS;
      // If a UART operation overruns the interval, skip missed sends.
      LibXR::Thread::Sleep(ELAPSED_MS < SEND_PERIOD_MS ? SEND_PERIOD_MS - ELAPSED_MS
                                                       : 1U);
    }
  }

  void ProcessOnce()
  {
    if (referee_ == nullptr)
    {
      return;
    }

    const uint32_t EPOCH = referee_->GetSentryCommandEpoch();
    if (revival_epoch_ != EPOCH)
    {
      // Ignore a possibly buffered summary from the previous match phase.
      confirm_revival_ = false;
      revival_epoch_ = EPOCH;
      if (referee_suber_.Available())
      {
        static_cast<void>(referee_suber_.GetData());
        referee_suber_.StartWaiting();
      }
    }
    else if (referee_suber_.Available())
    {
      const auto& pack = referee_suber_.GetData();
      confirm_revival_ =
          pack.robot_status.max_hp != 0 && pack.robot_status.remain_hp == 0;
      referee_suber_.StartWaiting();
    }

    Referee::SentryTargets targets{};
    {
      LibXR::Mutex::LockGuard lock(mutex_);
      const uint32_t NOW = Now();
      targets.bullet_num = bullet_num_.Get(EPOCH, NOW);
      targets.remote_bullet_times = remote_bullet_times_.Get(EPOCH, NOW);
      targets.remote_hp_times = remote_hp_times_.Get(EPOCH, NOW);
      targets.posture = posture_.Get(EPOCH, NOW);
      targets.buy_resurrection = buy_resurrection_.Get(EPOCH, NOW);
    }
    targets.confirm_revival = confirm_revival_;
    // The UART may block. The input callbacks must remain free to replace targets.
    static_cast<void>(referee_->SubmitSentryTargets(targets, EPOCH));
  }

  Referee* referee_;
  LibXR::Topic::ASyncSubscriber<Referee::RobotGameRefereePack> referee_suber_;
  LibXR::Topic buy_bullet_topic_;
  LibXR::Topic remote_buy_bullet_times_topic_;
  LibXR::Topic remote_buy_hp_times_topic_;
  LibXR::Topic buy_resurrection_topic_;
  LibXR::Topic state_topic_;

  LibXR::Mutex mutex_;
  CachedTarget<uint16_t> bullet_num_{};
  CachedTarget<uint16_t> remote_bullet_times_{};
  CachedTarget<uint16_t> remote_hp_times_{};
  CachedTarget<State> posture_{};
  CachedTarget<bool> buy_resurrection_{};
  uint32_t revival_epoch_ = 0;
  bool confirm_revival_ = false;
  LibXR::Thread thread_;
};
