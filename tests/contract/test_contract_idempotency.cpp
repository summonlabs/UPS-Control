// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Summon Software Labs.
//
// One key is one intent: what replays, what conflicts, what is forgotten first, and what is refused
// before anything is written.

#include <functional>
#include <string>
#include <vector>

#include "contract/engine_tools.hpp"

using namespace ups_control;
using uc_test::refusal_of;
using uc_test::Site;

namespace {

const std::vector<GrantScope> kBypass{GrantScope::BypassTransfer};

}  // namespace

UC_TEST(contract_idempotency, a_command_without_a_key_is_refused_and_the_store_opens_again) {
  Site site;
  site.add("a", 1000, kBypass);
  ControlCommand command = site.command("a", CommandKind::EnterStaticBypass, "first", 1001);
  command.key = IdempotencyKey{};
  const std::string before = site.mark();
  UC_REQUIRE_STATUS(site.engine->submit(command), StatusCode::InvalidArgument);
  UC_CHECK_EQ(site.mark(), before);
  UC_CHECK_EQ(site.device->calls, 0);
  site.reopen(1002);
  UC_CHECK_EQ(UC_REQUIRE_OK(site.submit("a", CommandKind::EnterStaticBypass, "first", 1003)).phase,
              AttemptPhase::Acknowledged);
}

UC_TEST(contract_idempotency, the_plan_conflicts_and_the_fences_replay) {
  Site site;
  site.add("a", 1000, kBypass);
  site.add("b", 1000, kBypass);
  const ControlCommand first = site.command("a", CommandKind::EnterStaticBypass, "first", 1001);
  const AttemptRecord attempt = UC_REQUIRE_OK(site.engine->submit(first));

  AdoptAuthorityRequest handoff;
  handoff.authority = site.context;
  handoff.now = Tick{1002};
  handoff.epoch = ControlEpoch{2};
  handoff.incarnation = Incarnation{1};
  site.context = UC_REQUIRE_OK(site.engine->adopt_authority(handoff));
  const std::string before = site.mark();

  using Change = std::function<void(ControlCommand&)>;
  const std::vector<Change> plans{
      [](ControlCommand& command) { command.ref.ups = UpsId::parse("b").value(); },
      [](ControlCommand& command) { command.ref.ups = UpsId::parse("nobody").value(); },
      [](ControlCommand& command) { command.ref.hardware = HardwareGeneration{4}; },
      [](ControlCommand& command) { command.kind = CommandKind::LeaveStaticBypass; },
      [](ControlCommand& command) {
        command.parameters.asserted_target = OperatingState::StaticBypass;
      },
      [](ControlCommand& command) {
        ReserveRequirement requirement;
        requirement.minimum = ReserveQuantity{ReserveUnit::Seconds, 1};
        command.parameters.reserve_requirement = requirement;
      },
      [](ControlCommand& command) { command.parameters.verification_dwell = TickSpan{1}; },
      [](ControlCommand& command) { command.authority_ref.reset(); },
      [](ControlCommand& command) {
        command.authority_ref = AuthorityRef::parse("another").value();
      }};
  for (const Change& change : plans) {
    ControlCommand command = first;
    change(command);
    UC_REQUIRE_STATUS(site.engine->submit(command), StatusCode::IdempotencyConflict);
  }
  const std::vector<Change> fences{
      [](ControlCommand&) {},
      [](ControlCommand& command) { command.now = Tick{1}; },
      [](ControlCommand& command) { command.now = Tick{999999}; },
      [](ControlCommand& command) { command.authority.epoch = ControlEpoch{9}; },
      [](ControlCommand& command) { command.authority.incarnation = Incarnation{9}; },
      [](ControlCommand& command) { command.ref.revision = StateRevision{77}; }};
  for (const Change& change : fences) {
    ControlCommand command = first;
    change(command);
    UC_CHECK_EQ(UC_REQUIRE_OK(site.engine->submit(command)), attempt);
  }
  UC_CHECK_EQ(site.mark(), before);
  UC_CHECK_EQ(site.device->calls, 1);
}

UC_TEST(contract_idempotency, the_key_of_an_open_command_outlives_the_keys_of_resolved_ones) {
  ResourceLimits limits;
  limits.max_attempt_journal = 2;
  Site site(AckOutcome::Accepted, limits);
  site.add("a", 1000, kBypass);
  site.add("b", 1000, {});
  const ControlCommand first = site.command("a", CommandKind::EnterStaticBypass, "open", 1001);
  const AttemptRecord open = UC_REQUIRE_OK(site.engine->submit(first));
  for (int index = 0; index < 3; ++index) {
    (void)UC_REQUIRE_OK(site.submit("b", CommandKind::EnterStaticBypass,
                                    "refused-" + std::to_string(index), 1002));
  }
  site.reopen(1003);
  UC_CHECK_EQ(UC_REQUIRE_OK(site.engine->submit(first)), open);
  UC_CHECK_EQ(UC_REQUIRE_OK(site.engine->replay(first.key)), open);
  UC_REQUIRE_STATUS(site.engine->replay(IdempotencyKey::parse("refused-1").value()),
                    StatusCode::NotFound);
  UC_CHECK_EQ(UC_REQUIRE_OK(site.engine->replay(IdempotencyKey::parse("refused-2").value())).id,
              AttemptId{4});
  UC_CHECK_EQ(UC_REQUIRE_OK(site.engine->store_audit()).idempotency_count, std::size_t{2});
  UC_CHECK_EQ(site.device->calls, 1);
}

UC_TEST(contract_idempotency, the_oldest_binding_goes_first_and_its_command_is_not_issued_again) {
  ResourceLimits limits;
  limits.max_idempotency_records = 2;
  Site site(AckOutcome::Accepted, limits);
  site.add("a", 1000, kBypass);
  site.add("b", 1000, {});
  const ControlCommand first = site.command("a", CommandKind::EnterStaticBypass, "open", 1001);
  const AttemptRecord open = UC_REQUIRE_OK(site.engine->submit(first));
  for (int index = 0; index < 2; ++index) {
    (void)UC_REQUIRE_OK(site.submit("b", CommandKind::EnterStaticBypass,
                                    "refused-" + std::to_string(index), 1002));
  }
  UC_REQUIRE_STATUS(site.engine->replay(first.key), StatusCode::NotFound);
  ControlCommand again = first;
  again.now = Tick{1003};
  const AttemptRecord refused = UC_REQUIRE_OK(site.engine->submit(again));
  UC_CHECK_NE(refused.id, open.id);
  UC_CHECK_EQ(refusal_of(refused), RefusalCode::TransitionInProgress);
  UC_CHECK_EQ(site.device->calls, 1);
}

UC_TEST(contract_idempotency, a_duration_above_the_bound_is_refused_where_it_comes_in) {
  ResourceLimits limits;
  limits.max_tick_span = 1000;
  Site site(AckOutcome::Accepted, limits);
  site.add("a", 1000, kBypass);
  const std::string before = site.mark();

  ControlCommand command = site.command("a", CommandKind::EnterStaticBypass, "first", 1001);
  command.parameters.verification_dwell = TickSpan{1001};
  UC_REQUIRE_STATUS(site.engine->submit(command), StatusCode::LimitExceeded);
  UC_REQUIRE_STATUS(site.engine->evaluate(command), StatusCode::LimitExceeded);

  SetReservePolicyRequest policy;
  policy.authority = site.context;
  policy.ref = site.ref("a");
  policy.now = Tick{1001};
  policy.policy.max_evidence_age = TickSpan{1001};
  UC_REQUIRE_STATUS(site.engine->set_reserve_policy(policy), StatusCode::LimitExceeded);
  policy.policy.max_evidence_age = TickSpan{1000};
  policy.policy.max_future_skew = TickSpan{1001};
  UC_REQUIRE_STATUS(site.engine->set_reserve_policy(policy), StatusCode::LimitExceeded);

  RegisterUpsRequest registration;
  registration.authority = site.context;
  registration.now = Tick{1001};
  registration.id = UpsId::parse("b").value();
  registration.hardware = HardwareGeneration{1};
  registration.policy.max_evidence_age = TickSpan{1001};
  UC_REQUIRE_STATUS(site.engine->register_ups(registration), StatusCode::LimitExceeded);
  UC_CHECK_EQ(site.mark(), before);

  policy.policy.max_future_skew = TickSpan{1000};
  (void)UC_REQUIRE_OK(site.engine->set_reserve_policy(policy));
  command.parameters.verification_dwell = TickSpan{1000};
  command.ref = site.ref("a");
  UC_CHECK_EQ(UC_REQUIRE_OK(site.engine->submit(command)).phase, AttemptPhase::Acknowledged);
}
