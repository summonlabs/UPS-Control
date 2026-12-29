// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Summon Software Labs.
//
// The way of one command: plan, call of the adapter, acknowledgement, and the gate that keeps a
// second command away until the first one is explained.

#include <atomic>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "contract/engine_tools.hpp"

using namespace ups_control;
using uc_test::answer;
using uc_test::refusal_of;
using uc_test::Site;

namespace {

const std::vector<GrantScope> kBypass{GrantScope::BypassTransfer};

// A device that notes when it is destroyed and closes the engine from inside its call.
struct Trace {
  std::weak_ptr<UpsControlEngine> engine;
  bool destroyed = false;
  bool destroyed_in_call = false;
};

class ClosingDevice final : public UpsAdapter {
 public:
  explicit ClosingDevice(std::shared_ptr<Trace> trace) : trace_(std::move(trace)) {}
  ~ClosingDevice() override { trace_->destroyed = true; }
  AdapterCapabilities capabilities() const override {
    AdapterCapabilities capabilities;
    capabilities.id = AdapterId::parse("closing").value();
    capabilities.supported_commands = all_command_kinds_mask();
    capabilities.evidence = EvidenceClass::Synthetic;
    return capabilities;
  }
  AdapterIssueResult issue(const AdapterPlan&) override {
    const std::shared_ptr<Trace> trace = trace_;
    if (const std::shared_ptr<UpsControlEngine> engine = trace->engine.lock()) {
      (void)engine->close();
    }
    trace->destroyed_in_call = trace->destroyed;
    return answer(AckOutcome::Accepted);
  }

 private:
  std::shared_ptr<Trace> trace_;
};

}  // namespace

UC_TEST(contract_attempts, an_adapter_that_throws_leaves_the_command_issued_and_the_gate_closed) {
  for (const bool standard : {true, false}) {
    Site site([standard](const AdapterPlan&) -> AdapterIssueResult {
      if (standard) {
        throw std::runtime_error("the line went dead");
      }
      throw 7;
    });
    site.add("a", 1000, kBypass);
    const AttemptRecord attempt =
        UC_REQUIRE_OK(site.submit("a", CommandKind::EnterStaticBypass, "first", 1001));
    UC_CHECK_EQ(attempt.phase, AttemptPhase::Issued);
    UC_CHECK_EQ(attempt.ack, AckOutcome::NoResponse);
    UC_CHECK(!standard || attempt.ack_detail.find("the line went dead") != std::string::npos);

    const AttemptRecord second =
        UC_REQUIRE_OK(site.submit("a", CommandKind::EnterStaticBypass, "second", 1002));
    UC_CHECK_EQ(refusal_of(second), RefusalCode::TransitionInProgress);
    UC_CHECK_EQ(site.device->calls, 1);

    site.reopen(1003);
    UC_CHECK_EQ(UC_REQUIRE_OK(site.engine->attempt(attempt.id)), attempt);
    UC_CHECK(site.unit("a").in_flight == std::optional<AttemptId>(attempt.id));
  }
}

UC_TEST(contract_attempts, an_answer_outside_the_enumeration_is_a_malformed_one) {
  Site site(static_cast<AckOutcome>(99));
  site.add("a", 1000, kBypass);
  const AttemptRecord attempt =
      UC_REQUIRE_OK(site.submit("a", CommandKind::EnterStaticBypass, "first", 1001));
  UC_CHECK_EQ(attempt.phase, AttemptPhase::Failed);
  UC_CHECK_EQ(attempt.ack, AckOutcome::Malformed);

  // The device may have acted, so nothing is commanded before it is observed again.
  const AttemptRecord second =
      UC_REQUIRE_OK(site.submit("a", CommandKind::EnterStaticBypass, "second", 1002));
  UC_CHECK_EQ(refusal_of(second), RefusalCode::StateBasisUnverified);
  site.reopen(1003);
  UC_CHECK_EQ(UC_REQUIRE_OK(site.engine->attempt(attempt.id)).ack, AckOutcome::Malformed);
}

UC_TEST(contract_attempts, an_adapter_that_answers_nothing_has_lost_the_acknowledgement) {
  Site site(AckOutcome::None);
  site.add("a", 1000, kBypass);
  const AttemptRecord attempt =
      UC_REQUIRE_OK(site.submit("a", CommandKind::EnterStaticBypass, "first", 1001));
  UC_CHECK_EQ(attempt.phase, AttemptPhase::Issued);
  UC_CHECK_EQ(attempt.ack, AckOutcome::NoResponse);
  (void)UC_REQUIRE_OK(site.observe("a", OperatingState::StaticBypass, 1002));
  UC_CHECK_EQ(UC_REQUIRE_OK(site.verify(attempt.id, 1002)).phase, AttemptPhase::Verified);
}

UC_TEST(contract_attempts, an_acknowledgement_is_not_lost_to_a_commit_made_during_the_call) {
  Site* place = nullptr;
  Site site([&place](const AdapterPlan&) {
    (void)UC_REQUIRE_OK(place->observe("b", OperatingState::OnlineNormal, 1050));
    return answer(AckOutcome::Accepted);
  });
  place = &site;
  site.add("a", 1000, kBypass);
  site.add("b", 1000, {});
  const AttemptRecord attempt =
      UC_REQUIRE_OK(site.submit("a", CommandKind::EnterStaticBypass, "first", 1001));
  UC_CHECK_EQ(attempt.phase, AttemptPhase::Acknowledged);
  UC_CHECK_EQ(attempt.ack, AckOutcome::Accepted);
  UC_CHECK_EQ(attempt.submitted_at, Tick{1001});
  site.reopen(1051);
  UC_CHECK_EQ(UC_REQUIRE_OK(site.engine->attempt(attempt.id)), attempt);
}

UC_TEST(contract_attempts, telemetry_of_the_call_is_not_newer_than_the_acknowledgement) {
  Site* place = nullptr;
  Site site([&place](const AdapterPlan&) {
    (void)UC_REQUIRE_OK(place->observe("a", OperatingState::StaticBypass, 1005));
    return answer(AckOutcome::Accepted);
  });
  place = &site;
  site.add("a", 1000, kBypass);
  const AttemptRecord attempt =
      UC_REQUIRE_OK(site.submit("a", CommandKind::EnterStaticBypass, "first", 1001));
  UC_CHECK_EQ(attempt.phase, AttemptPhase::Acknowledged);
  UC_CHECK_EQ(attempt.observed, ObservedOutcome::None);
  const AttemptRecord early = UC_REQUIRE_OK(site.verify(attempt.id, 1005));
  UC_CHECK_EQ(early.verification, VerificationVerdict::Indeterminate);
  UC_CHECK(site.unit("a").in_flight.has_value());
  (void)UC_REQUIRE_OK(site.observe("a", OperatingState::StaticBypass, 1006));
  UC_CHECK_EQ(UC_REQUIRE_OK(site.verify(attempt.id, 1006)).phase, AttemptPhase::Verified);
}

UC_TEST(contract_attempts, a_lost_answer_takes_no_observation_back) {
  Site* place = nullptr;
  Site site([&place](const AdapterPlan&) {
    (void)UC_REQUIRE_OK(place->observe("a", OperatingState::StaticBypass, 1005));
    return answer(AckOutcome::NoResponse);
  });
  place = &site;
  site.add("a", 1000, kBypass);
  const AttemptRecord attempt =
      UC_REQUIRE_OK(site.submit("a", CommandKind::EnterStaticBypass, "first", 1001));
  UC_CHECK_EQ(attempt.phase, AttemptPhase::Observed);
  UC_CHECK_EQ(attempt.ack, AckOutcome::NoResponse);
  UC_CHECK_EQ(UC_REQUIRE_OK(site.verify(attempt.id, 1005)).phase, AttemptPhase::Verified);
}

UC_TEST(contract_attempts, closing_the_engine_does_not_destroy_the_adapter_in_its_call) {
  uc_test::Scratch scratch;
  Site site;
  site.add("a", 1000, kBypass);
  (void)site.engine->close();

  const auto trace = std::make_shared<Trace>();
  site.options.adapter = std::make_shared<ClosingDevice>(trace);
  site.open();
  site.options.adapter.reset();
  site.revalidate(1001);
  trace->engine = site.engine;
  UC_REQUIRE_STATUS(site.submit("a", CommandKind::EnterStaticBypass, "first", 1002),
                    StatusCode::Closed);
  UC_CHECK(!trace->destroyed_in_call);
  UC_CHECK(trace->destroyed);

  // The plan was durable before the call; the command stays unexplained.
  site.options.adapter = site.device;
  site.open();
  site.revalidate(1003);
  const AttemptRecord attempt = UC_REQUIRE_OK(site.engine->attempt(AttemptId{1}));
  UC_CHECK_EQ(attempt.phase, AttemptPhase::Planned);
  UC_CHECK_EQ(refusal_of(UC_REQUIRE_OK(
                  site.submit("a", CommandKind::EnterStaticBypass, "second", 1004))),
              RefusalCode::TransitionInProgress);
  UC_CHECK_EQ(site.device->calls, 0);
}

UC_TEST(contract_attempts, a_command_for_a_unit_nobody_registered_is_not_found) {
  Site site;
  site.add("a", 1000, kBypass);
  ControlCommand command = site.command("a", CommandKind::EnterStaticBypass, "first", 1001);
  command.ref.ups = UpsId::parse("nobody").value();
  const std::string before = site.mark();
  UC_REQUIRE_STATUS(site.engine->submit(command), StatusCode::NotFound);
  UC_CHECK_EQ(site.mark(), before);
  UC_CHECK_EQ(site.device->calls, 0);
}

UC_TEST(contract_attempts, a_refusal_with_a_long_reason_is_journaled) {
  Site site;
  site.add("a", 1000, {GrantScope::MaintenanceEntry});
  for (int index = 0; index < 8; ++index) {
    BindObligationRequest request;
    request.authority = site.context;
    request.ref = site.ref("a");
    request.now = Tick{1000};
    request.obligation.ref =
        ObligationRef::parse(std::string(120, 'o') + std::to_string(index)).value();
    request.obligation.load = LoadId::parse("load").value();
    request.obligation.asserted_by = AuthorityRef::parse("safety").value();
    request.obligation.asserted_at = Tick{1000};
    (void)UC_REQUIRE_OK(site.engine->bind_obligation(request));
  }
  const AttemptRecord attempt =
      UC_REQUIRE_OK(site.submit("a", CommandKind::EnterMaintenanceBypass, "first", 1001));
  UC_CHECK_EQ(attempt.phase, AttemptPhase::Refused);
  UC_CHECK_EQ(refusal_of(attempt), RefusalCode::ObligationUnreleased);
  UC_CHECK(attempt.refusal.has_value() && attempt.refusal->detail.size() <= 512 &&
           attempt.refusal->detail.size() > 400);
  site.reopen(1002);
  UC_CHECK_EQ(UC_REQUIRE_OK(site.engine->attempt(attempt.id)), attempt);
}

UC_TEST(contract_attempts, what_an_adapter_says_is_stored_as_text) {
  std::string said;
  Site site([&said](const AdapterPlan&) { return answer(AckOutcome::Unsupported, said); });
  site.add("a", 1000, kBypass);

  said = std::string("bad \xff byte\nand \x01", 16);
  const AttemptRecord foreign =
      UC_REQUIRE_OK(site.submit("a", CommandKind::EnterStaticBypass, "first", 1001));
  UC_CHECK_EQ(foreign.ack_detail, std::string("bad ? byte?and ?"));

  // Two bytes a character, one byte in front: the bound falls into the middle of one.
  said = "x";
  for (int index = 0; index < 400; ++index) {
    said += "\xc3\xa9";
  }
  const AttemptRecord cut =
      UC_REQUIRE_OK(site.submit("a", CommandKind::EnterStaticBypass, "second", 1002));
  UC_CHECK_EQ(cut.ack_detail, said.substr(0, 511));
  UC_CHECK(validate_label(cut.ack_detail, 512).ok());
}

UC_TEST(contract_attempts, a_full_journal_drops_resolved_attempts_only) {
  ResourceLimits limits;
  limits.max_attempt_journal = 3;
  Site site(AckOutcome::Accepted, limits);
  site.add("a", 1000, kBypass);
  site.add("b", 1000, {});
  const AttemptRecord open =
      UC_REQUIRE_OK(site.submit("a", CommandKind::EnterStaticBypass, "open", 1001));
  for (int index = 0; index < 4; ++index) {
    const AttemptRecord refused = UC_REQUIRE_OK(site.submit(
        "b", CommandKind::EnterStaticBypass, "refused-" + std::to_string(index), 1002));
    UC_CHECK_EQ(refusal_of(refused), RefusalCode::AuthorityMissing);
  }
  UC_CHECK_EQ(UC_REQUIRE_OK(site.engine->history(HistoryQuery{})).size(), std::size_t{3});
  UC_CHECK_EQ(UC_REQUIRE_OK(site.engine->attempt(open.id)), open);
  UC_REQUIRE_STATUS(site.engine->attempt(AttemptId{2}), StatusCode::AttemptNotFound);
  UC_REQUIRE_STATUS(site.engine->attempt(AttemptId{3}), StatusCode::AttemptNotFound);
  UC_CHECK_EQ(refusal_of(UC_REQUIRE_OK(
                  site.submit("a", CommandKind::EnterStaticBypass, "other", 1003))),
              RefusalCode::TransitionInProgress);
  UC_CHECK_EQ(site.device->calls, 1);
}

UC_TEST(contract_attempts, a_journal_full_of_open_attempts_takes_no_other_one) {
  ResourceLimits limits;
  limits.max_attempt_journal = 1;
  Site site(AckOutcome::Accepted, limits);
  site.add("a", 1000, kBypass);
  site.add("b", 1000, kBypass);
  const AttemptRecord open =
      UC_REQUIRE_OK(site.submit("a", CommandKind::EnterStaticBypass, "open", 1001));
  const std::string before = site.mark();
  UC_REQUIRE_STATUS(site.submit("b", CommandKind::EnterStaticBypass, "allowed", 1002),
                    StatusCode::LimitExceeded);
  UC_REQUIRE_STATUS(site.submit("a", CommandKind::EnterStaticBypass, "refused", 1002),
                    StatusCode::LimitExceeded);
  UC_CHECK_EQ(site.mark(), before);
  UC_CHECK_EQ(site.device->calls, 1);

  (void)UC_REQUIRE_OK(site.abandon(open.id, 1003));
  UC_CHECK_EQ(UC_REQUIRE_OK(site.submit("b", CommandKind::EnterStaticBypass, "allowed", 1004)).phase,
              AttemptPhase::Acknowledged);
}

UC_TEST(contract_attempts, a_missing_response_takes_no_acknowledgement_back) {
  Site site;
  site.add("a", 1000, kBypass);
  const AttemptRecord attempt =
      UC_REQUIRE_OK(site.submit("a", CommandKind::EnterStaticBypass, "first", 1001));
  UC_REQUIRE_STATUS(site.acknowledge(attempt.id, AckOutcome::NoResponse, 1002),
                    StatusCode::AttemptStateConflict);
  UC_CHECK_EQ(UC_REQUIRE_OK(site.engine->attempt(attempt.id)), attempt);
}

UC_TEST(contract_attempts, an_acknowledgement_states_a_documented_outcome) {
  Site site(AckOutcome::NoResponse);
  site.add("a", 1000, kBypass);
  const AttemptRecord attempt =
      UC_REQUIRE_OK(site.submit("a", CommandKind::EnterStaticBypass, "first", 1001));
  const std::string before = site.mark();
  UC_REQUIRE_STATUS(site.acknowledge(attempt.id, AckOutcome::None, 1002),
                    StatusCode::InvalidArgument);
  UC_REQUIRE_STATUS(site.acknowledge(attempt.id, static_cast<AckOutcome>(77), 1002),
                    StatusCode::InvalidArgument);
  UC_CHECK_EQ(site.mark(), before);
  UC_CHECK_EQ(UC_REQUIRE_OK(site.acknowledge(attempt.id, AckOutcome::Accepted, 1002)).phase,
              AttemptPhase::Acknowledged);
}

UC_TEST(contract_attempts, a_late_rejection_is_logged_as_the_failure_it_is) {
  Site site(AckOutcome::NoResponse);
  site.add("a", 1000, kBypass);
  const AttemptRecord attempt =
      UC_REQUIRE_OK(site.submit("a", CommandKind::EnterStaticBypass, "first", 1001));
  UC_CHECK_EQ(UC_REQUIRE_OK(site.acknowledge(attempt.id, AckOutcome::Rejected, 1002)).phase,
              AttemptPhase::Failed);
  UC_CHECK_EQ(UC_REQUIRE_OK(site.engine->store_audit()).commit_log.back().operation,
              OperationKind::AttemptFailed);
  UC_CHECK(!site.unit("a").in_flight.has_value());
}

UC_TEST(contract_attempts, only_newer_telemetry_explains_a_command_without_effect) {
  AckOutcome outcome = AckOutcome::Rejected;
  Site site([&outcome](const AdapterPlan&) { return answer(outcome); });
  site.add("a", 1000, kBypass);
  (void)UC_REQUIRE_OK(site.submit("a", CommandKind::EnterStaticBypass, "rejected", 1010));

  // Observed before the command, recorded after it: it cannot show what the command did.
  RecordTelemetryRequest late = site.telemetry("a", OperatingState::OnlineNormal, 1005);
  late.now = Tick{1011};
  (void)UC_REQUIRE_OK(site.engine->record_telemetry(late));
  UC_CHECK_EQ(site.unit("a").basis, StateBasis::CommandedUnverified);
  UC_CHECK_EQ(refusal_of(UC_REQUIRE_OK(
                  site.submit("a", CommandKind::EnterStaticBypass, "too-early", 1011))),
              RefusalCode::StateBasisUnverified);
  UC_CHECK_EQ(site.device->calls, 1);

  (void)UC_REQUIRE_OK(site.observe("a", OperatingState::OnlineNormal, 1012));
  outcome = AckOutcome::NoResponse;
  const AttemptRecord lost =
      UC_REQUIRE_OK(site.submit("a", CommandKind::EnterStaticBypass, "lost", 1020));
  UC_CHECK_EQ(lost.phase, AttemptPhase::Issued);
  (void)UC_REQUIRE_OK(site.abandon(lost.id, 1021));
  late = site.telemetry("a", OperatingState::OnlineNormal, 1015);
  late.now = Tick{1022};
  (void)UC_REQUIRE_OK(site.engine->record_telemetry(late));
  UC_CHECK_EQ(refusal_of(UC_REQUIRE_OK(
                  site.submit("a", CommandKind::EnterStaticBypass, "still-early", 1022))),
              RefusalCode::StateBasisUnverified);
  (void)UC_REQUIRE_OK(site.observe("a", OperatingState::OnlineNormal, 1023));
  UC_CHECK_EQ(UC_REQUIRE_OK(site.submit("a", CommandKind::EnterStaticBypass, "again", 1024)).phase,
              AttemptPhase::Issued);
  UC_CHECK_EQ(site.device->calls, 3);
}

UC_TEST(contract_attempts, the_observed_stage_of_a_capability_command_shows_the_capability) {
  Site site;
  site.add("a", 1000, {GrantScope::RechargeEnable});
  const AttemptRecord attempt =
      UC_REQUIRE_OK(site.submit("a", CommandKind::EnableRecharge, "first", 1001));
  struct Shown {
    Bool3 recharge;
    ObservedOutcome outcome;
  };
  std::int64_t at = 1002;
  for (const Shown shown : {Shown{Bool3::Unknown, ObservedOutcome::Unavailable},
                            Shown{Bool3::False, ObservedOutcome::DifferentState},
                            Shown{Bool3::True, ObservedOutcome::MatchesTarget}}) {
    RecordTelemetryRequest request = site.telemetry("a", OperatingState::OnlineNormal, at++);
    request.report.capability.recharge_enabled = shown.recharge;
    (void)UC_REQUIRE_OK(site.engine->record_telemetry(request));
    UC_CHECK_EQ(UC_REQUIRE_OK(site.engine->attempt(attempt.id)).observed, shown.outcome);
  }
}

UC_TEST(contract_attempts, the_simulator_acknowledges_nothing_it_could_not_log) {
  uc_test::Scratch scratch;
  SyntheticAdapter::Script script;
  script.effects_log = uc_test::from_utf8(scratch.file("missing")) / "effects.log";
  SyntheticAdapter adapter(script);
  AdapterPlan plan;
  plan.ups = UpsId::parse("a").value();
  plan.hardware = HardwareGeneration{1};
  plan.attempt = AttemptId{1};
  plan.issued_at = Tick{1};
  UC_CHECK_EQ(adapter.issue(plan).outcome, AckOutcome::Rejected);
  UC_CHECK_EQ(adapter.issue_count(), std::uint64_t{0});

  script.effects_log = uc_test::from_utf8(scratch.file("effects.log"));
  SyntheticAdapter logged(script);
  UC_CHECK_EQ(logged.issue(plan).outcome, AckOutcome::Accepted);
  UC_CHECK_EQ(logged.issue_count(), std::uint64_t{1});
  UC_CHECK_EQ(uc_test::count_lines(script.effects_log), std::size_t{1});
}

UC_TEST(contract_attempts, the_simulator_counts_the_commands_of_every_thread) {
#if defined(NDEBUG) && !defined(__SANITIZE_ADDRESS__)
  constexpr int kEach = 100000;
#else
  constexpr int kEach = 5000;
#endif
  constexpr int kThreads = 4;
  SyntheticAdapter adapter(SyntheticAdapter::Script{});
  std::atomic<int> ready{0};
  std::vector<std::thread> threads;
  for (int index = 0; index < kThreads; ++index) {
    threads.emplace_back([&adapter, &ready]() {
      AdapterPlan plan;
      plan.ups = UpsId::parse("a").value();
      plan.attempt = AttemptId{1};
      ++ready;
      while (ready.load() < kThreads) {
        std::this_thread::yield();
      }
      for (int round = 0; round < kEach; ++round) {
        (void)adapter.issue(plan);
      }
    });
  }
  for (std::thread& thread : threads) {
    thread.join();
  }
  UC_CHECK_EQ(adapter.issue_count(), static_cast<std::uint64_t>(kThreads) * kEach);
}
