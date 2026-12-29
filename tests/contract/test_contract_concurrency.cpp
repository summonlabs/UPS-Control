// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Summon Software Labs.

// Several threads on one engine, and a device that calls back, blocks or loses its engine.

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "contract/scratch.hpp"
#include "fixture.hpp"
#include "test_harness.hpp"
#include "ups_control/engine.hpp"

using namespace ups_control;

namespace {

constexpr ControlContext kAuthority{ControlEpoch{1}, Incarnation{1}};

UpsId unit_id(int index) { return UpsId::parse("ups-" + std::to_string(index)).value(); }

// A device whose answer is a function; it accepts when none is given.
class Device final : public UpsAdapter {
 public:
  std::function<AckOutcome(const AdapterPlan&)> answer;
  std::shared_ptr<std::atomic<bool>> gone = std::make_shared<std::atomic<bool>>(false);

  ~Device() override { gone->store(true); }
  AdapterCapabilities capabilities() const override {
    AdapterCapabilities result;
    result.id = AdapterId::parse("test-device").value();
    result.supported_commands = all_command_kinds_mask();
    result.evidence = EvidenceClass::Synthetic;
    return result;
  }
  AdapterIssueResult issue(const AdapterPlan& plan) override {
    return AdapterIssueResult{answer ? answer(plan) : AckOutcome::Accepted, "answer"};
  }
};

struct Place {
  uc_test::Scratch scratch;
  EngineOpenOptions options;
  std::shared_ptr<UpsControlEngine> engine;

  // Every unit is online, observed at 1000 and may run a self test.
  Place(std::shared_ptr<Device> device, int units) {
    options.store.path = uc_test::from_utf8(scratch.file("shared.upsstore"));
    options.store.create_if_missing = true;
    options.store.created_at = Tick{1000};
    options.store.epoch = kAuthority.epoch;
    options.store.incarnation = kAuthority.incarnation;
    EngineOpenOptions with_device = options;
    with_device.adapter = std::move(device);
    engine = UpsControlEngine::open(with_device).value();
    (void)engine->revalidate(RevalidateRequest{kAuthority, Tick{1000}}).value();
    for (int index = 0; index < units; ++index) {
      RegisterUpsRequest request;
      request.authority = kAuthority;
      request.now = Tick{1000};
      request.id = unit_id(index);
      request.hardware = HardwareGeneration{1};
      request.lifecycle = LifecycleState::InService;
      request.operating = OperatingState::OnlineNormal;
      request.policy.max_evidence_age = TickSpan{100000};
      request.policy.discharge_floor = ReserveQuantity{ReserveUnit::Seconds, 600};
      (void)engine->register_ups(request).value();
      (void)observe(index, Tick{1000}).value();
      IssueGrantRequest grant;
      grant.authority = kAuthority;
      grant.ref = ref(index);
      grant.now = Tick{1000};
      grant.grant.ref = AuthorityRef::parse("tests").value();
      grant.grant.scope = GrantScope::TestExecution;
      grant.grant.granted_by = AuthorityRef::parse("facility").value();
      grant.grant.issued_at = Tick{1000};
      (void)engine->issue_grant(grant).value();
    }
  }

  UpsRef ref(int index) const {
    const StatusReport status = engine->status(UpsQuery{unit_id(index), Tick{1000}}).value();
    return UpsRef{status.ups, status.hardware, status.revision};
  }

  Result<ObservationRecord> observe(int index, Tick at) const {
    static std::atomic<std::uint64_t> serial{0};
    const std::uint64_t number = ++serial;
    const UpsRef target = ref(index);
    return engine->record_telemetry(RecordTelemetryRequest{
        kAuthority, target, at,
        uc_test::healthy_report(target.ups, target.hardware, at, SourceRevision{number},
                                "ev-" + std::to_string(number))});
  }

  ControlCommand self_test(int index, const std::string& key, Tick at) const {
    ControlCommand command;
    command.authority = kAuthority;
    command.ref = ref(index);
    command.now = at;
    command.key = IdempotencyKey::parse(key).value();
    command.kind = CommandKind::StartSelfTest;
    command.authority_ref = AuthorityRef::parse("tests").value();
    return command;
  }
};

// A reader that never pauses keeps the writers away from the mutex.
void breathe() { std::this_thread::sleep_for(std::chrono::milliseconds(1)); }

void wait_for(const std::atomic<bool>& flag) {
  while (!flag.load()) std::this_thread::yield();
}

}  // namespace

// "The acknowledgement is committed after it": also when somebody else committed a later
// instant while the device was answering.
UC_TEST(contract_concurrency, an_answer_is_recorded_although_another_unit_moved_on_meanwhile) {
  auto device = std::make_shared<Device>();
  Place place(device, 2);
  device->answer = [&place](const AdapterPlan&) {
    std::thread other([&place] { (void)place.observe(1, Tick{1050}).value(); });
    other.join();
    return AckOutcome::Accepted;
  };
  const Result<AttemptRecord> answered = place.engine->submit(place.self_test(0, "later", Tick{1010}));
  UC_REQUIRE_STATUS(answered, StatusCode::Ok);
  const AttemptRecord stored = UC_REQUIRE_OK(place.engine->replay(IdempotencyKey::parse("later").value()));
  UC_CHECK_EQ(stored.phase, AttemptPhase::Acknowledged);
  UC_CHECK_EQ(stored.ack, AckOutcome::Accepted);
}

// The engine may be the only owner of its adapter; closing it must not pull the device away
// under a call that is still running.
UC_TEST(contract_concurrency, a_device_outlives_the_call_during_which_its_engine_is_closed) {
  auto device = std::make_shared<Device>();
  const std::shared_ptr<std::atomic<bool>> gone = device->gone;
  Device* raw = device.get();
  Place place(std::move(device), 1);
  std::atomic<bool> gone_during_call{false};
  // The answer must not live in the device it judges.
  const auto shared = std::make_shared<std::function<void()>>([&] {
    std::thread closer([&place] { (void)place.engine->close(); });
    closer.join();
    gone_during_call.store(gone->load());
  });
  raw->answer = [shared](const AdapterPlan&) {
    const std::shared_ptr<std::function<void()>> kept = shared;
    (*kept)();
    return AckOutcome::Accepted;
  };
  const ControlCommand command = place.self_test(0, "closing", Tick{1010});
  UC_REQUIRE_STATUS(place.engine->submit(command), StatusCode::Closed);
  UC_CHECK_MSG(!gone_during_call.load(), "the adapter was destroyed while its issue() was running");
  // The device may have acted: the attempt is recovered unresolved and holds the gate.
  const std::shared_ptr<UpsControlEngine> again = UC_REQUIRE_OK(UpsControlEngine::open(place.options));
  const AttemptRecord stored = UC_REQUIRE_OK(again->replay(command.key));
  UC_CHECK(is_unresolved(stored.phase));
  UC_CHECK_EQ(again->info().unresolved_attempt_count, std::size_t{1});
}

// "No callback runs under the mutex" (control).
UC_TEST(contract_concurrency, a_device_may_call_the_engine_it_works_for) {
  auto device = std::make_shared<Device>();
  Place place(device, 2);
  std::atomic<int> depth{0};
  Status inner_read = Status::error(StatusCode::Unknown, "not called");
  Status inner_submit = inner_read;
  Status inner_same = inner_read;
  RefusalCode inner_refusal = RefusalCode::None;
  device->answer = [&](const AdapterPlan& plan) {
    if (++depth == 1) {
      inner_read = place.engine->status(UpsQuery{plan.ups, Tick{1010}}).status();
      (void)place.engine->store_audit();
      inner_submit = place.engine->submit(place.self_test(1, "inner", Tick{1010})).status();
      const Result<AttemptRecord> same = place.engine->submit(place.self_test(0, "second", Tick{1010}));
      inner_same = same.status();
      if (same.ok() && same.value().refusal.has_value()) inner_refusal = same.value().refusal->code;
    }
    return AckOutcome::Accepted;
  };
  const AttemptRecord outer = UC_REQUIRE_OK(place.engine->submit(place.self_test(0, "outer", Tick{1010})));
  UC_CHECK_EQ(outer.phase, AttemptPhase::Acknowledged);
  UC_REQUIRE_STATUS(inner_read, StatusCode::Ok);
  UC_REQUIRE_STATUS(inner_submit, StatusCode::Ok);
  UC_REQUIRE_STATUS(inner_same, StatusCode::Ok);
  UC_CHECK_EQ(inner_refusal, RefusalCode::TransitionInProgress);
  UC_CHECK_EQ(depth.load(), 2);
}

// A device that takes its time holds up nobody but its own caller (control).
UC_TEST(contract_concurrency, a_slow_device_lets_readers_and_other_units_go_on) {
  auto device = std::make_shared<Device>();
  Place place(device, 2);
  std::atomic<bool> inside{false};
  std::atomic<bool> leave{false};
  device->answer = [&](const AdapterPlan& plan) {
    if (plan.ups == unit_id(0)) {
      inside.store(true);
      wait_for(leave);
    }
    return AckOutcome::Accepted;
  };
  const ControlCommand slow = place.self_test(0, "slow", Tick{1010});
  std::atomic<bool> slow_ok{false};
  std::thread caller([&] { slow_ok.store(place.engine->submit(slow).ok()); });
  wait_for(inside);
  UC_REQUIRE_STATUS(place.engine->units(), StatusCode::Ok);
  // The plan is durable before the device hears of it.
  const Result<std::shared_ptr<const UpsState>> durable =
      UpsStore::read_file(place.options.store.path, StoreReadOptions{});
  UC_REQUIRE_STATUS(durable, StatusCode::Ok);
  UC_CHECK_EQ(durable.value()->attempts.back().phase, AttemptPhase::Planned);
  // The same key again is the same attempt, not a second call.
  UC_CHECK_EQ(UC_REQUIRE_OK(place.engine->submit(slow)).phase, AttemptPhase::Planned);
  UC_CHECK_EQ(UC_REQUIRE_OK(place.engine->submit(place.self_test(1, "quick", Tick{1010}))).phase,
              AttemptPhase::Acknowledged);
  leave.store(true);
  caller.join();
  UC_CHECK(slow_ok.load());
  UC_CHECK_EQ(UC_REQUIRE_OK(place.engine->replay(slow.key)).phase, AttemptPhase::Acknowledged);
}

// Two threads and one unit, with two keys and with one: the device is called once (control).
UC_TEST(contract_concurrency, two_submits_for_one_unit_reach_the_device_once) {
  auto device = std::make_shared<Device>();
  Place place(device, 1);
  std::atomic<int> calls{0};
  std::atomic<int> together{0};
  std::atomic<bool> overlapped{false};
  device->answer = [&](const AdapterPlan&) {
    ++calls;
    if (++together > 1) overlapped.store(true);
    std::this_thread::yield();
    --together;
    return AckOutcome::Rejected;  // the gate is free again for the next round
  };
  std::int64_t now = 1010;
  for (int round = 0; round < 12; ++round) {
    (void)UC_REQUIRE_OK(place.observe(0, Tick{++now}));
    const bool one_key = round % 2 == 0;
    ++now;
    const ControlCommand first = place.self_test(0, "r" + std::to_string(round), Tick{now});
    const ControlCommand second =
        place.self_test(0, "r" + std::to_string(round) + (one_key ? "" : "b"), Tick{now});
    calls.store(0);
    std::atomic<int> parked{0};
    std::atomic<std::uint64_t> ids[2] = {0, 0};
    std::atomic<int> refused{0};
    const auto race = [&](const ControlCommand& command, int slot) {
      ++parked;
      while (parked.load() < 2) std::this_thread::yield();
      const Result<AttemptRecord> got = place.engine->submit(command);
      if (!got.ok()) return;
      ids[slot].store(got.value().id.value());
      if (got.value().phase == AttemptPhase::Refused) ++refused;
    };
    std::thread other([&] { race(second, 1); });
    race(first, 0);
    other.join();
    UC_CHECK_EQ(calls.load(), 1);
    UC_CHECK_NE(ids[0].load(), std::uint64_t{0});
    UC_CHECK_NE(ids[1].load(), std::uint64_t{0});
    UC_CHECK_EQ(ids[0].load() == ids[1].load(), one_key);
    UC_CHECK_EQ(refused.load(), one_key ? 0 : 1);
  }
  UC_CHECK(!overlapped.load());
}

// Readers beside writers see one generation at a time, and no generation is lost or used
// twice (control).
UC_TEST(contract_concurrency, readers_see_whole_generations_and_every_commit_counts_once) {
  auto device = std::make_shared<Device>();
  constexpr int kUnits = 3;
  Place place(device, kUnits);
  const std::uint64_t before = place.engine->info().generation.value();
  std::atomic<bool> stop{false};
  std::atomic<int> torn{0};
  std::atomic<int> failed{0};
  std::vector<std::thread> readers;
  for (int index = 0; index < 4; ++index) {
    readers.emplace_back([&] {
      std::uint64_t last = 0;
      while (!stop.load()) {
        const Result<StoreAuditReport> audit = place.engine->store_audit();
        if (!audit.ok() || audit.value().commit_log.empty() ||
            audit.value().commit_log.back().generation != audit.value().generation ||
            audit.value().generation.value() < last) {
          ++torn;
        } else {
          last = audit.value().generation.value();
        }
        const Result<StatusReport> status = place.engine->status(UpsQuery{unit_id(0), Tick{2000}});
        // The writer of a unit moves its label-free revision and its evidence together.
        if (!status.ok() || !status.value().observation.has_value() ||
            status.value().readiness.revision != status.value().revision) {
          ++torn;
        }
        breathe();
      }
    });
  }
  std::vector<std::thread> writers;
  constexpr int kRounds = 15;
  for (int unit = 0; unit < kUnits; ++unit) {
    writers.emplace_back([&, unit] {
      for (int round = 0; round < kRounds; ++round) {
        // One instant for all: the store never takes an earlier one than the last.
        const UpsRef target = place.ref(unit);
        SetReservePolicyRequest request;
        request.authority = kAuthority;
        request.ref = target;
        request.now = Tick{1500};
        request.policy.max_evidence_age = TickSpan{1000 + round};
        if (!place.engine->set_reserve_policy(request).ok()) ++failed;
      }
    });
  }
  for (std::thread& writer : writers) writer.join();
  stop.store(true);
  for (std::thread& reader : readers) reader.join();
  UC_CHECK_EQ(torn.load(), 0);
  UC_CHECK_EQ(failed.load(), 0);
  const StoreAuditReport audit = UC_REQUIRE_OK(place.engine->store_audit());
  UC_CHECK_EQ(audit.generation.value(), before + static_cast<std::uint64_t>(kUnits * kRounds));
  for (std::size_t index = 1; index < audit.commit_log.size(); ++index) {
    UC_CHECK_EQ(audit.commit_log[index].generation.value(),
                audit.commit_log[index - 1].generation.value() + 1);
  }
  for (int unit = 0; unit < kUnits; ++unit) {
    UC_CHECK_EQ(place.ref(unit).revision.value(), std::uint64_t{3 + kRounds});
  }
}

// Closing while others read, write and command: everybody gets an answer, and what was
// answered with success is in the store (control).
UC_TEST(contract_concurrency, closing_answers_everybody_and_loses_nothing) {
  for (int round = 0; round < 4; ++round) {
    auto device = std::make_shared<Device>();
    Place place(device, 2);
    std::atomic<int> strange{0};
    std::atomic<std::uint64_t> done{0};
    std::atomic<int> started{0};
    const std::uint64_t before = place.engine->info().generation.value();
    const UpsRef first = place.ref(0);
    const auto expected = [](const Status& status) {
      return status.ok() || status.code() == StatusCode::Closed;
    };
    std::vector<std::thread> threads;
    threads.emplace_back([&] {
      UpsRef target = first;
      ++started;
      for (;;) {
        SetReservePolicyRequest request;
        request.authority = kAuthority;
        request.ref = target;
        request.now = Tick{1100};
        const Result<UpsRecord> got = place.engine->set_reserve_policy(request);
        if (!expected(got.status())) ++strange;
        if (!got.ok()) return;
        target.revision = got.value().revision;
        ++done;
        breathe();
      }
    });
    for (int index = 0; index < 3; ++index) {
      threads.emplace_back([&] {
        ++started;
        for (;;) {
          const Result<std::vector<UpsRecord>> got = place.engine->units();
          (void)place.engine->info();
          (void)place.engine->is_open();
          if (!expected(got.status())) ++strange;
          if (!got.ok()) return;
          breathe();
        }
      });
    }
    while (started.load() < 4 || done.load() < 2) std::this_thread::yield();
    UC_REQUIRE_STATUS(place.engine->close(), StatusCode::Ok);
    for (std::thread& thread : threads) thread.join();
    UC_REQUIRE_STATUS(place.engine->close(), StatusCode::Ok);
    UC_CHECK_EQ(strange.load(), 0);
    UC_CHECK(!place.engine->is_open());
    const std::shared_ptr<UpsControlEngine> again =
        UC_REQUIRE_OK(UpsControlEngine::open(place.options));
    UC_CHECK_EQ(again->info().generation.value(), before + done.load());
  }
}
