// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Summon Software Labs.
//
// What makes an effect a verified one: telemetry of its own, newer than the acknowledgement or the
// issuance, held long enough, in a session that was revalidated.

#include <optional>
#include <string>
#include <vector>

#include "contract/engine_tools.hpp"

using namespace ups_control;
using uc_test::answer;
using uc_test::refusal_of;
using uc_test::Site;

namespace {

const std::vector<GrantScope> kBypass{GrantScope::BypassTransfer};

AttemptRecord unanswered(AttemptPhase phase, AckOutcome ack) {
  AttemptRecord attempt;
  attempt.id = AttemptId{1};
  attempt.command = CommandKind::EnterStaticBypass;
  attempt.target = OperatingState::StaticBypass;
  attempt.submitted_at = Tick{1000};
  attempt.phase = phase;
  attempt.ack = ack;
  return attempt;
}

ObservationRecord shows(OperatingState operating, std::int64_t at) {
  ObservationRecord observation;
  observation.observed_at = Tick{at};
  observation.received_at = Tick{at};
  observation.operating = operating;
  return observation;
}

VerificationVerdict verdict_of(const AttemptRecord& attempt, const ObservationRecord& observation,
                               std::int64_t now) {
  std::string detail;
  const VerificationVerdict verdict =
      verify_attempt(attempt, observation, Tick{now}, default_verification_freshness(), detail);
  UC_CHECK(!detail.empty());
  return verdict;
}

}  // namespace

UC_TEST(contract_verification, a_command_whose_process_died_is_verified_by_newer_telemetry) {
  Site* place = nullptr;
  Site site([&place](const AdapterPlan&) {
    (void)place->engine->close();
    return answer(AckOutcome::Accepted);
  });
  place = &site;
  site.add("a", 1000, kBypass);
  UC_REQUIRE_STATUS(site.submit("a", CommandKind::EnterStaticBypass, "first", 1001),
                    StatusCode::Closed);
  site.reopen(1002);
  const AttemptRecord planned = UC_REQUIRE_OK(site.engine->attempt(AttemptId{1}));
  UC_CHECK_EQ(planned.phase, AttemptPhase::Planned);
  UC_REQUIRE_STATUS(site.verify(planned.id, 1002), StatusCode::AttemptStateConflict);

  (void)UC_REQUIRE_OK(site.observe("a", OperatingState::StaticBypass, 1003));
  const AttemptRecord verified = UC_REQUIRE_OK(site.verify(planned.id, 1003));
  UC_CHECK_EQ(verified.phase, AttemptPhase::Verified);
  UC_CHECK_EQ(verified.ack, AckOutcome::NoResponse);
  site.reopen(1004);
  UC_CHECK_EQ(UC_REQUIRE_OK(site.engine->attempt(planned.id)), verified);
  UC_CHECK(!site.unit("a").in_flight.has_value());
}

UC_TEST(contract_verification, without_an_acknowledgement_the_observation_is_newer_than_the_issuance) {
  for (const AckOutcome ack : {AckOutcome::None, AckOutcome::NoResponse}) {
    const AttemptRecord attempt = unanswered(AttemptPhase::Observed, ack);
    UC_CHECK_EQ(verdict_of(attempt, shows(OperatingState::StaticBypass, 999), 1001),
                VerificationVerdict::Indeterminate);
    UC_CHECK_EQ(verdict_of(attempt, shows(OperatingState::StaticBypass, 1000), 1001),
                VerificationVerdict::Indeterminate);
    UC_CHECK_EQ(verdict_of(attempt, shows(OperatingState::StaticBypass, 1001), 1001),
                VerificationVerdict::Verified);
  }
}

UC_TEST(contract_verification, without_an_acknowledgement_the_dwell_counts_from_the_issuance) {
  AttemptRecord attempt = unanswered(AttemptPhase::Observed, AckOutcome::NoResponse);
  attempt.parameters.verification_dwell = TickSpan{50};
  UC_CHECK_EQ(verdict_of(attempt, shows(OperatingState::StaticBypass, 1049), 1049),
              VerificationVerdict::Unverified);
  UC_CHECK_EQ(verdict_of(attempt, shows(OperatingState::StaticBypass, 1050), 1050),
              VerificationVerdict::Verified);

  Site site(AckOutcome::NoResponse);
  site.add("a", 1000, kBypass);
  ControlCommand command = site.command("a", CommandKind::EnterStaticBypass, "first", 1001);
  command.parameters.verification_dwell = TickSpan{50};
  const AttemptRecord issued = UC_REQUIRE_OK(site.engine->submit(command));
  (void)UC_REQUIRE_OK(site.observe("a", OperatingState::StaticBypass, 1002));
  const AttemptRecord early = UC_REQUIRE_OK(site.verify(issued.id, 1002));
  UC_CHECK_EQ(early.verification, VerificationVerdict::Unverified);
  UC_CHECK_EQ(early.phase, AttemptPhase::Observed);
  UC_CHECK(site.unit("a").in_flight.has_value());
  (void)UC_REQUIRE_OK(site.observe("a", OperatingState::StaticBypass, 1051));
  UC_CHECK_EQ(UC_REQUIRE_OK(site.verify(issued.id, 1051)).phase, AttemptPhase::Verified);
}

UC_TEST(contract_verification, an_acknowledged_command_waits_for_telemetry_of_its_own) {
  Site site;
  site.add("a", 1000, kBypass);
  const AttemptRecord attempt =
      UC_REQUIRE_OK(site.submit("a", CommandKind::EnterStaticBypass, "first", 1001));
  const AttemptRecord early = UC_REQUIRE_OK(site.verify(attempt.id, 1002));
  UC_CHECK_EQ(early.verification, VerificationVerdict::Indeterminate);
  UC_CHECK_EQ(early.observed, ObservedOutcome::None);
  UC_CHECK(!early.verification_evidence.has_value());
  UC_CHECK(site.unit("a").in_flight.has_value());
  UC_CHECK_EQ(early.verification_rounds, std::uint32_t{1});

  const ObservationRecord effect =
      UC_REQUIRE_OK(site.observe("a", OperatingState::StaticBypass, 1003));
  const AttemptRecord verified = UC_REQUIRE_OK(site.verify(attempt.id, 1003));
  UC_CHECK_EQ(verified.phase, AttemptPhase::Verified);
  UC_CHECK(verified.verification_evidence == std::optional<EvidenceId>(effect.evidence));
}

UC_TEST(contract_verification, telemetry_recorded_before_the_command_never_verifies_it) {
  Site site;
  site.add("a", 1000, {GrantScope::RechargeEnable});
  // A device with a fast clock: the report claims an instant after the command.
  RecordTelemetryRequest ahead = site.telemetry("a", OperatingState::OnlineNormal, 1100);
  ahead.now = Tick{1001};
  (void)UC_REQUIRE_OK(site.engine->record_telemetry(ahead));
  const AttemptRecord attempt =
      UC_REQUIRE_OK(site.submit("a", CommandKind::EnableRecharge, "first", 1002));
  UC_CHECK_EQ(attempt.phase, AttemptPhase::Acknowledged);

  for (int round = 0; round < 2; ++round) {
    const AttemptRecord early = UC_REQUIRE_OK(site.verify(attempt.id, 1100));
    UC_CHECK_EQ(early.verification, VerificationVerdict::Indeterminate);
    UC_CHECK(!is_terminal(early.phase));
    UC_CHECK(site.unit("a").in_flight.has_value());
  }

  (void)UC_REQUIRE_OK(site.observe("a", OperatingState::OnlineNormal, 1101));
  UC_CHECK_EQ(UC_REQUIRE_OK(site.verify(attempt.id, 1101)).phase, AttemptPhase::Verified);
}

UC_TEST(contract_verification, nothing_is_verified_before_the_store_is_revalidated) {
  Site site;
  site.add("a", 1000, kBypass);
  const AttemptRecord attempt =
      UC_REQUIRE_OK(site.submit("a", CommandKind::EnterStaticBypass, "first", 1001));
  (void)UC_REQUIRE_OK(site.observe("a", OperatingState::StaticBypass, 1002));
  (void)site.engine->close();
  site.open();
  const std::string before = site.mark();
  UC_REQUIRE_STATUS(site.verify(attempt.id, 1003), StatusCode::NotRevalidated);
  UC_CHECK_EQ(site.mark(), before);
  UC_CHECK_EQ(site.unit("a").basis, StateBasis::Recovered);

  site.revalidate(1003);
  UC_CHECK_EQ(UC_REQUIRE_OK(site.verify(attempt.id, 1003)).phase, AttemptPhase::Verified);
  UC_CHECK_EQ(site.unit("a").basis, StateBasis::Verified);
}

UC_TEST(contract_verification, a_state_adopted_after_the_observation_is_not_the_verified_one) {
  // The adoption follows the observation, at a later instant and at the same one.
  for (const std::int64_t adopted_at : {std::int64_t{1003}, std::int64_t{1002}}) {
    Site site;
    site.add("a", 1000, kBypass);
    const AttemptRecord attempt =
        UC_REQUIRE_OK(site.submit("a", CommandKind::EnterStaticBypass, "first", 1001));
    (void)UC_REQUIRE_OK(site.observe("a", OperatingState::StaticBypass, 1002));
    const UpsRecord adopted = UC_REQUIRE_OK(site.adopt("a", OperatingState::OnlineNormal, adopted_at));
    UC_CHECK_EQ(UC_REQUIRE_OK(site.verify(attempt.id, 1003)).phase, AttemptPhase::Verified);
    const UpsRecord unit = site.unit("a");
    UC_CHECK_EQ(unit.operating, OperatingState::OnlineNormal);
    UC_CHECK_EQ(unit.basis, StateBasis::Observed);
    UC_CHECK_EQ(unit.revision, adopted.revision);
    UC_CHECK(!unit.in_flight.has_value());
  }
}

UC_TEST(contract_verification, a_verification_that_moves_the_state_moves_its_revision) {
  Site site;
  site.add("a", 1000, kBypass);
  const AttemptRecord attempt =
      UC_REQUIRE_OK(site.submit("a", CommandKind::EnterStaticBypass, "first", 1001));
  RecordTelemetryRequest ahead = site.telemetry("a", OperatingState::StaticBypass, 1100);
  ahead.now = Tick{1002};
  (void)UC_REQUIRE_OK(site.engine->record_telemetry(ahead));
  (void)UC_REQUIRE_OK(site.adopt("a", OperatingState::OnlineNormal, 1003));
  const ControlCommand planned = site.command("a", CommandKind::LeaveStaticBypass, "second", 1101);

  UC_CHECK_EQ(UC_REQUIRE_OK(site.verify(attempt.id, 1100)).phase, AttemptPhase::Verified);
  UC_CHECK_EQ(site.unit("a").operating, OperatingState::StaticBypass);
  // Planned while the unit was online: the state it was planned against is gone.
  UC_CHECK_EQ(refusal_of(UC_REQUIRE_OK(site.engine->submit(planned))), RefusalCode::StaleRevision);
}

UC_TEST(contract_verification, a_late_answer_does_not_undo_a_verified_effect) {
  Site* place = nullptr;
  Site site([&place](const AdapterPlan& plan) {
    (void)UC_REQUIRE_OK(place->observe("a", OperatingState::StaticBypass, 1002));
    UC_CHECK_EQ(UC_REQUIRE_OK(place->verify(plan.attempt, 1002)).phase, AttemptPhase::Verified);
    return answer(AckOutcome::Rejected, "busy");
  });
  place = &site;
  site.add("a", 1000, kBypass);
  const AttemptRecord attempt =
      UC_REQUIRE_OK(site.submit("a", CommandKind::EnterStaticBypass, "first", 1001));
  UC_CHECK_EQ(attempt.phase, AttemptPhase::Verified);
  UC_CHECK(attempt.ack_detail.find("rejected") != std::string::npos);
  UC_CHECK(attempt.ack_detail.find("busy") != std::string::npos);
  const UpsRecord unit = site.unit("a");
  UC_CHECK_EQ(unit.operating, OperatingState::StaticBypass);
  UC_CHECK_EQ(unit.basis, StateBasis::Verified);
  site.reopen(1003);
  UC_CHECK_EQ(UC_REQUIRE_OK(site.engine->attempt(attempt.id)), attempt);
}

UC_TEST(contract_verification, the_opposite_state_fails_the_command_and_opens_the_gate_only_for_evidence) {
  Site site;
  site.add("a", 1000, kBypass);
  const AttemptRecord attempt =
      UC_REQUIRE_OK(site.submit("a", CommandKind::EnterStaticBypass, "first", 1001));
  (void)UC_REQUIRE_OK(site.observe("a", OperatingState::OnlineNormal, 1002));
  const AttemptRecord failed = UC_REQUIRE_OK(site.verify(attempt.id, 1002));
  UC_CHECK_EQ(failed.phase, AttemptPhase::Failed);
  UC_CHECK_EQ(failed.verification, VerificationVerdict::Contradicted);
  UC_CHECK(!site.unit("a").in_flight.has_value());
  UC_CHECK_EQ(refusal_of(UC_REQUIRE_OK(
                  site.submit("a", CommandKind::EnterStaticBypass, "second", 1003))),
              RefusalCode::StateBasisUnverified);
  site.reopen(1004);
  UC_CHECK_EQ(refusal_of(UC_REQUIRE_OK(
                  site.submit("a", CommandKind::EnterStaticBypass, "third", 1004))),
              RefusalCode::StateBasisUnverified);
  (void)UC_REQUIRE_OK(site.observe("a", OperatingState::OnlineNormal, 1005));
  UC_CHECK_EQ(UC_REQUIRE_OK(site.submit("a", CommandKind::EnterStaticBypass, "fourth", 1006)).phase,
              AttemptPhase::Acknowledged);
}
