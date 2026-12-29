#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <utility>
#include <vector>

#include "Referee.hpp"
#include "SentryProtocol.hpp"
#include "crc.hpp"
#include "libxr_system.hpp"
#include "message.hpp"
#include "timebase.hpp"
#include "timer.hpp"
#include "uart.hpp"

namespace
{
using Bytes = std::vector<uint8_t>;

uint64_t now_us = 10000;
std::vector<Bytes> writes;

class MockTimebaseInit : public LibXR::Timebase
{
 public:
  MockTimebaseInit()
  {
    ConfigureWrapRange(UINT64_MAX, UINT32_MAX);
    SetReady(true);
  }
};
}  // namespace

namespace LibXR
{
MicrosecondTimestamp Timebase::GetMicroseconds() { return MicrosecondTimestamp(now_us); }

MillisecondTimestamp Timebase::GetMilliseconds()
{
  return MillisecondTimestamp(static_cast<uint32_t>(now_us / 1000));
}
}  // namespace LibXR

namespace
{
constexpr const char* BULLET_NUM = "sentry_buy_bullet_num";
constexpr const char* REMOTE_BULLET = "sentry_remote_buy_bullet_times";
constexpr const char* REMOTE_HP = "sentry_remote_buy_hp_times";
constexpr const char* POSTURE = "sentry_state";

class MockUart : public LibXR::UART
{
 public:
  MockUart() : LibXR::UART(&rx_port_, &tx_port_), rx_port_(512), tx_port_(4, 512)
  {
    tx_port_ = WriteFun;
  }

  LibXR::ErrorCode SetConfig(Configuration, bool = false) override
  {
    return LibXR::ErrorCode::OK;
  }

  void PushRxBytes(const Bytes& bytes)
  {
    auto queue = rx_port_.GetReadQueue(false);
    assert(queue.PushBatch(bytes.data(), bytes.size()) == LibXR::ErrorCode::OK);
    queue.Publish();
  }

 private:
  static void WriteFun(LibXR::WritePort& port, bool in_isr)
  {
    while (true)
    {
      auto queue = port.GetWriteQueue(in_isr);
      if (queue.Empty())
      {
        break;
      }
      Bytes frame(queue.AvailableSize());
      queue.PopAll(frame.data());
      writes.push_back(std::move(frame));
    }
  }

  LibXR::ReadPort rx_port_;
  LibXR::WritePort tx_port_;
};

uint16_t ReadU16(const Bytes& bytes, size_t offset)
{
  return static_cast<uint16_t>(bytes.at(offset)) |
         static_cast<uint16_t>(bytes.at(offset + 1)) << 8;
}

uint32_t ReadU32(const Bytes& bytes, size_t offset)
{
  return static_cast<uint32_t>(ReadU16(bytes, offset)) |
         static_cast<uint32_t>(ReadU16(bytes, offset + 2)) << 16;
}

void WriteU16(Bytes& bytes, size_t offset, uint16_t value)
{
  bytes.at(offset) = static_cast<uint8_t>(value);
  bytes.at(offset + 1) = static_cast<uint8_t>(value >> 8);
}

void WriteU32(Bytes& bytes, size_t offset, uint32_t value)
{
  WriteU16(bytes, offset, static_cast<uint16_t>(value));
  WriteU16(bytes, offset + 2, static_cast<uint16_t>(value >> 16));
}

// Build independent on-wire frames using documented little-endian layout.
void FeedReferee(Referee& referee, MockUart& uart, uint16_t command, const Bytes& payload)
{
  Bytes bytes(payload.size() + 9, 0);
  bytes[0] = 0xA5;
  WriteU16(bytes, 1, static_cast<uint16_t>(payload.size()));
  bytes[3] = 1;
  bytes[4] = LibXR::CRC8::Calculate(bytes.data(), 4);
  WriteU16(bytes, 5, command);
  std::memcpy(bytes.data() + 7, payload.data(), payload.size());
  WriteU16(bytes, bytes.size() - 2,
           LibXR::CRC16::Calculate(bytes.data(), bytes.size() - 2));
  uart.PushRxBytes(bytes);
  referee.FindHeader();
  referee.last_parse_ = referee.ParseData();
  assert(referee.last_parse_);
  referee.Publish();
}

void FeedStatus(Referee& referee, MockUart& uart, uint16_t remain_hp = 100)
{
  Bytes payload(17, 0);
  payload[0] = 7;
  payload[1] = 1;
  WriteU16(payload, 2, remain_hp);
  WriteU16(payload, 4, 400);
  FeedReferee(referee, uart, 0x0201, payload);
}

void FeedGame(Referee& referee, MockUart& uart, uint8_t phase)
{
  Bytes payload(11, 0);
  payload[0] = static_cast<uint8_t>(0x01U | (phase << 4));
  WriteU16(payload, 1, 240);
  FeedReferee(referee, uart, 0x0001, payload);
}

void FeedFeedback(Referee& referee, MockUart& uart, uint16_t bullet_num,
                  uint8_t remote_bullet, uint8_t remote_hp, uint8_t posture)
{
  Bytes payload(14, 0);
  const uint32_t COUNT = static_cast<uint32_t>(bullet_num) |
                         (static_cast<uint32_t>(remote_bullet) << 11) |
                         (static_cast<uint32_t>(remote_hp) << 15);
  WriteU32(payload, 0, COUNT);
  const uint16_t BASE = posture > 3 ? posture - 3 : posture;
  WriteU16(payload, 4, (BASE << 12) | (posture > 3 ? (1U << 15) : 0));
  FeedReferee(referee, uart, 0x020D, payload);
}

void FeedHost(LibXR::Topic::Server& server, const char* name, uint16_t value,
              uint8_t payload_size)
{
  Bytes packet(LibXR::Topic::PACK_BASE_SIZE + payload_size, 0);
  packet[0] = 0x5A;
  packet[1] = payload_size;
  WriteU32(packet, 4, LibXR::CRC32::Calculate(name, std::strlen(name)));
  for (size_t i = 0; i < 6; ++i)
  {
    packet[8 + i] = static_cast<uint8_t>(now_us >> (8 * i));
  }
  packet[14] = 1;
  packet[15] = LibXR::CRC8::Calculate(packet.data(), 15);
  packet[16] = static_cast<uint8_t>(value);
  if (payload_size == 2)
  {
    packet[17] = static_cast<uint8_t>(value >> 8);
  }
  packet.back() = LibXR::CRC8::Calculate(packet.data(), packet.size() - 1);

  // Fragment at the header to exercise the parser used by decision_rx.
  constexpr size_t SPLIT = 9;
  assert(server.ParseData({packet.data(), SPLIT}) == 0);
  assert(server.ParseData({packet.data() + SPLIT, packet.size() - SPLIT}) == 1);
}

void FeedGoals(LibXR::Topic::Server& server, uint16_t bullet_num, uint16_t remote_bullet,
               uint16_t remote_hp, uint8_t posture)
{
  const size_t BEFORE = writes.size();
  FeedHost(server, BULLET_NUM, bullet_num, 2);
  FeedHost(server, REMOTE_BULLET, remote_bullet, 2);
  FeedHost(server, REMOTE_HP, remote_hp, 2);
  FeedHost(server, POSTURE, posture, 1);
  assert(writes.size() == BEFORE);  // No UART work in a USB callback.
}

void Advance(uint32_t milliseconds)
{
  for (uint32_t i = 0; i < milliseconds; ++i)
  {
    now_us += 1000;
    LibXR::Timer::Refresh();
  }
}

void Step(SentryProtocol& sentry, size_t expected_writes)
{
  const size_t BEFORE = writes.size();
  Advance(40);
  sentry.ProcessOnce();
  assert(writes.size() == BEFORE + expected_writes);
}

void AssertCommand(uint16_t bullet_num, uint8_t remote_bullet, uint8_t remote_hp,
                   uint8_t posture, bool revive = false)
{
  const Bytes& packet = writes.back();
  assert(packet.size() == 19);
  assert(packet[0] == 0xA5);
  assert(ReadU16(packet, 1) == 10);
  assert(LibXR::CRC8::Verify(packet.data(), 5));
  assert(LibXR::CRC16::Verify(packet.data(), packet.size()));
  assert(ReadU16(packet, 5) == 0x0301);
  assert(ReadU16(packet, 7) == 0x0120);
  assert(ReadU16(packet, 9) == 7);
  assert(ReadU16(packet, 11) == 0x8080);
  const uint32_t COMMAND = ReadU32(packet, 13);
  assert(((COMMAND >> 2) & 0x7FFU) == bullet_num);
  assert(((COMMAND >> 13) & 0xFU) == remote_bullet);
  assert(((COMMAND >> 17) & 0xFU) == remote_hp);
  assert(((COMMAND >> 21) & 0x7U) == posture);
  assert((COMMAND & 1U) == static_cast<uint32_t>(revive));
}

struct DecisionCapture
{
  Referee::SentryRefereePack latest{};
  size_t count = 0;
};

void AssertFeedback(const DecisionCapture& capture, uint16_t bullet_num,
                    uint16_t remote_bullet, uint16_t remote_hp)
{
  assert(capture.count > 0);
  assert(capture.latest.game_progress == 4);
  assert(capture.latest.exchanged_bullet_num == bullet_num);
  assert(capture.latest.exchanged_bullet_times == remote_bullet);
  assert(capture.latest.exchanged_blood_times == remote_hp);
}
}  // namespace

int main()
{
  MockTimebaseInit timebase_init;
  (void)timebase_init;
  LibXR::PlatformInit();

  MockUart uart;
  const Referee::Param PARAM = {
      .task_stack_depth_uart = 1536,
      .baudrate = 115200,
      .referee_chassis_tp_name = "chassis_ref",
      .referee_launcher_tp_name = "launcher_ref",
      .referee_robot_game_tp_name = "robot_game_ref",
      .referee_radar_tp_name = "radar_ref",
      .thread_priority_uart = LibXR::Thread::Priority::MEDIUM,
  };
  Referee referee(uart, PARAM, "sentry_ref", nullptr);
  SentryProtocol sentry(&referee);

  // Register the purchase/pose topics from the active xrobot.yaml case.
  LibXR::Topic::Server decision_server(256);
  for (const char* name : {BULLET_NUM, REMOTE_BULLET, REMOTE_HP, POSTURE})
  {
    auto* handle = LibXR::Topic::Find(name);
    assert(handle != nullptr);
    LibXR::Topic topic(handle);
    assert(topic.PayloadSize() == (name == POSTURE ? 1U : 2U));
    decision_server.Register(handle);
  }

  DecisionCapture feedback;
  auto feedback_cb = LibXR::Topic::Callback::Create(
      [](bool, DecisionCapture* out, const Referee::SentryRefereePack& value)
      {
        out->latest = value;
        ++out->count;
      },
      &feedback);
  auto* feedback_handle = LibXR::Topic::Find("sentry_ref");
  assert(feedback_handle != nullptr);
  LibXR::Topic feedback_topic(feedback_handle);
  assert(feedback_topic.PayloadSize() == 310);
  feedback_topic.RegisterCallback(feedback_cb);

  // Start (or restart) during a match. Before the first 0x020D no purchase
  // commands can leave, and decision must not see an invented zero confirmation.
  FeedStatus(referee, uart);
  FeedGame(referee, uart, 4);
  FeedGoals(decision_server, 0, 0, 0, 3);
  Step(sentry, 0);
  Advance(50);
  assert(feedback.count == 0);
  FeedFeedback(referee, uart, 100, 3, 2, 3);
  Advance(50);
  AssertFeedback(feedback, 100, 3, 2);
  Step(sentry, 0);

  std::puts("Restored confirmed counters from the referee without issuing a request");

  // One round of four host frames generates one combined referee frame.
  FeedGoals(decision_server, 110, 4, 3, 2);
  Step(sentry, 1);
  AssertCommand(110, 4, 3, 2);
  FeedGoals(decision_server, 110, 4, 3, 2);
  Step(sentry, 1);
  AssertCommand(110, 4, 3, 2);
  AssertFeedback(feedback, 100, 3, 2);

  // Same goals become inert once confirmed; success is not inferred from UART TX.
  FeedFeedback(referee, uart, 110, 4, 3, 2);
  FeedGoals(decision_server, 110, 4, 3, 2);
  Step(sentry, 0);
  Advance(50);
  AssertFeedback(feedback, 110, 4, 3);

  // Operator purchases may jump the confirmed counts. Stale host goals cannot
  // add to them or reduce the already issued values.
  FeedFeedback(referee, uart, 130, 6, 5, 2);
  FeedGoals(decision_server, 110, 4, 3, 2);
  Step(sentry, 0);
  Advance(50);
  AssertFeedback(feedback, 130, 6, 5);

  // 16-bit goals cannot be truncated to 4/8 bits to become legal requests.
  FeedGoals(decision_server, 2060, 301, 514, 2);
  Step(sentry, 0);
  FeedGoals(decision_server, 131, 263, 262, 2);
  Step(sentry, 0);
  // A remote target within the physical capacity still may not skip a count.
  FeedGoals(decision_server, 130, 8, 7, 2);
  Step(sentry, 0);
  AssertFeedback(feedback, 130, 6, 5);

  std::puts("Duplicates, stale goals and out-of-range uint16 targets passed");

  // A withdrawn, already transmitted request cannot be undone on the referee
  // wire. It stops causing active retries. Later necessary commands preserve
  // its highest possibly transmitted values until real feedback arrives.
  FeedGoals(decision_server, 140, 7, 6, 2);
  Step(sentry, 1);
  AssertCommand(140, 7, 6, 2);
  FeedGoals(decision_server, 130, 6, 5, 2);
  Step(sentry, 0);
  FeedGoals(decision_server, 130, 6, 5, 3);
  Step(sentry, 1);
  AssertCommand(140, 7, 6, 3);
  AssertFeedback(feedback, 130, 6, 5);
  FeedFeedback(referee, uart, 140, 7, 6, 3);
  Step(sentry, 0);
  Advance(50);
  AssertFeedback(feedback, 140, 7, 6);

  // One invalid target does not prevent independent valid goals and posture.
  FeedGoals(decision_server, 150, 301, 7, 1);
  Step(sentry, 1);
  AssertCommand(150, 7, 7, 1);
  FeedFeedback(referee, uart, 150, 7, 7, 1);
  Step(sentry, 0);
  Advance(50);
  AssertFeedback(feedback, 150, 7, 7);

  // Loss of repeated host frames stops retries (the accepted goals remain
  // absolute, but the cache must not continue driving an abandoned purchase).
  FeedGoals(decision_server, 160, 8, 8, 1);
  Step(sentry, 1);
  AssertCommand(160, 8, 8, 1);
  Advance(210);
  Step(sentry, 0);
  FeedFeedback(referee, uart, 160, 8, 8, 1);
  Advance(50);
  AssertFeedback(feedback, 160, 8, 8);

  std::puts("Withdrawal, late success, independent fields, and host expiry passed");

  // A new match discards cached requests, including those that had not yet
  // reached the worker. Both match phases must be observed from the referee.
  FeedGoals(decision_server, 170, 9, 9, 1);
  FeedGame(referee, uart, 0);
  Step(sentry, 0);
  FeedGame(referee, uart, 4);
  Step(sentry, 0);
  FeedFeedback(referee, uart, 0, 0, 0, 3);
  Advance(50);
  Step(sentry, 0);
  AssertFeedback(feedback, 0, 0, 0);
  FeedGoals(decision_server, 10, 1, 1, 2);
  Step(sentry, 1);
  AssertCommand(10, 1, 1, 2);
  FeedFeedback(referee, uart, 10, 1, 1, 2);
  Step(sentry, 0);

  std::puts("Match boundary, current epoch goals and new-match zero counters passed");

  // Automatic revival remains part of the combined command, with no purchase
  // increment created by the worker.
  FeedStatus(referee, uart, 0);
  Step(sentry, 1);
  AssertCommand(10, 1, 1, 2, true);
  FeedStatus(referee, uart, 100);
  FeedGoals(decision_server, 10, 1, 1, 3);
  Step(sentry, 1);
  AssertCommand(10, 1, 1, 3);
  FeedFeedback(referee, uart, 10, 1, 1, 3);
  Step(sentry, 0);

  FeedFeedback(referee, uart, 2040, 15, 15, 3);
  FeedGoals(decision_server, 2050, 16, 16, 3);
  Step(sentry, 0);
  Advance(50);
  AssertFeedback(feedback, 2040, 15, 15);
  std::puts("Automatic revival and physical limits passed");

  // UART/feedback loss must block sending even with repeated fresh host commands.
  // Reconnecting game status alone does not make the old 0x020D fresh again.
  Advance(3100);
  FeedGoals(decision_server, 2040, 15, 15, 1);
  Step(sentry, 0);
  FeedGame(referee, uart, 4);
  Step(sentry, 0);
  FeedFeedback(referee, uart, 2040, 15, 15, 3);
  FeedGoals(decision_server, 2040, 15, 15, 1);
  Step(sentry, 1);
  AssertCommand(2040, 15, 15, 1);
  std::puts("Stale referee feedback and fresh confirmed recovery passed");

  std::puts("SentryProtocol HS2 purchase host integration passed");
  return 0;
}
