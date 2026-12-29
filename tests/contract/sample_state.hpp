// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Summon Software Labs.

#ifndef UPS_CONTROL_TESTS_CONTRACT_SAMPLE_STATE_HPP
#define UPS_CONTROL_TESTS_CONTRACT_SAMPLE_STATE_HPP

#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <utility>
#include <vector>

#include "ups_control/state.hpp"

namespace uc_test {

inline constexpr std::int64_t kInstantMax = (std::numeric_limits<std::int64_t>::max)();
inline constexpr std::int64_t kInstantMin = (std::numeric_limits<std::int64_t>::min)();
inline constexpr std::uint64_t kCountMax = (std::numeric_limits<std::uint64_t>::max)();

#if defined(__SANITIZE_ADDRESS__) || !defined(NDEBUG)
inline constexpr bool kFullRounds = false;
#else
inline constexpr bool kFullRounds = true;
#endif

template <typename Id>
Id id_of(const std::string& text) {
  return Id::parse(text, 1000000).value();
}

inline ups_control::ObservationRecord sample_observation() {
  using namespace ups_control;
  ObservationRecord observation;
  observation.evidence = id_of<EvidenceId>("evidence-1");
  observation.source = id_of<SourceId>("source-1");
  observation.provenance = Provenance::ImportedAudit;
  observation.revision = SourceRevision{0x1122334455667788ull};
  observation.observed_at = Tick{4100};
  observation.received_at = Tick{4101};
  observation.operating = OperatingState::OnlineBattery;
  observation.transfer.bypass_kind = BypassKind::Maintenance;
  observation.transfer.bypass_available = Bool3::True;
  observation.transfer.bypass_qualified = Bool3::False;
  observation.transfer.output_synchronized = Bool3::True;
  observation.transfer.transfer_ready = Bool3::False;
  observation.transfer.battery_ready = Bool3::True;
  observation.capability.recharge_enabled = Bool3::False;
  observation.capability.discharge_enabled = Bool3::True;
  observation.battery.reserve =
      known_reserve(ReserveQuantity{ReserveUnit::WattHours, 123456}, EvidenceQuality::Derived);
  observation.battery.state_of_charge = unknown_reserve(UnknownReason::Suppressed);
  observation.battery.activity = BatteryActivity::Testing;
  observation.battery.charge_inhibited = Bool3::False;
  observation.battery.discharge_inhibited = Bool3::True;
  observation.fault_present = Bool3::False;
  observation.contradictory = true;
  observation.contradiction_detail = "two reports disagree";
  return observation;
}

inline ups_control::AttemptRecord sample_attempt(std::uint64_t number, const std::string& ups,
                                                 ups_control::AttemptPhase phase) {
  using namespace ups_control;
  AttemptRecord attempt;
  attempt.id = AttemptId{number};
  attempt.key = id_of<IdempotencyKey>("key-" + std::to_string(number));
  attempt.ups = id_of<UpsId>(ups);
  attempt.hardware = HardwareGeneration{0xA1B2C3D4u};
  attempt.epoch = ControlEpoch{6};
  attempt.incarnation = Incarnation{2};
  attempt.planned_revision = StateRevision{11 + number};
  attempt.command = static_cast<CommandKind>(1 + number % 14);
  attempt.parameters.asserted_target = OperatingState::StaticBypass;
  attempt.parameters.reserve_requirement =
      ReserveRequirement{ReserveQuantity{ReserveUnit::KilowattHours, 77}};
  attempt.parameters.verification_dwell = TickSpan{33};
  attempt.target = OperatingState::StaticBypass;
  attempt.submitted_at = Tick{3000 + static_cast<std::int64_t>(number)};
  attempt.phase = phase;
  attempt.plan_digest = 0x8877665544332211ull + number;
  if (phase == AttemptPhase::Refused) {
    attempt.refusal = RefusalRecord{RefusalCode::StaleEpoch, "planned under an older epoch"};
  }
  attempt.ack = AckOutcome::Accepted;
  attempt.ack_detail = "accepted by the device";
  attempt.acknowledged_at = Tick{3100 + static_cast<std::int64_t>(number)};
  attempt.observed = ObservedOutcome::MatchesTarget;
  attempt.observed_at = Tick{3200 + static_cast<std::int64_t>(number)};
  attempt.observed_state = OperatingState::StaticBypass;
  attempt.observed_capability.recharge_enabled = Bool3::True;
  attempt.observed_capability.discharge_enabled = Bool3::False;
  attempt.verification = phase == AttemptPhase::Verified ? VerificationVerdict::Verified
                                                         : VerificationVerdict::Unverified;
  attempt.verification_detail = "looked at once";
  attempt.verified_at = Tick{3300 + static_cast<std::int64_t>(number)};
  attempt.verification_evidence = id_of<EvidenceId>("evidence-" + std::to_string(number));
  attempt.verification_rounds = 0x01020304u;
  attempt.evidence = EvidenceClass::Real;
  attempt.adapter = id_of<AdapterId>("adapter-1");
  attempt.terminal_detail = "nothing further";
  return attempt;
}

// A state in which every field of every record holds a value of its own.
inline ups_control::UpsState sample_state() {
  using namespace ups_control;
  UpsState state;
  state.generation = StoreGeneration{90};
  state.epoch = ControlEpoch{7};
  state.incarnation = Incarnation{3};
  state.created_at = Tick{1000};
  state.updated_at = Tick{5000};
  state.revalidated_at = Tick{4000};
  state.last_attempt = AttemptId{41};
  state.operation_count = 0x0102030405060708ull;

  UpsRecord first;
  first.id = id_of<UpsId>("ups-a");
  first.label = "Raum 7 \xC3\xBC";
  first.hardware = HardwareGeneration{0xA1B2C3D4u};
  first.lifecycle = LifecycleState::InService;
  first.operating = OperatingState::OnlineBattery;
  first.basis = StateBasis::Verified;
  first.revision = StateRevision{0x0A0B0C0D0E0F1011ull};
  first.state_since = Tick{2001};
  first.registered_at = Tick{1001};
  first.registration_note = "first unit";
  first.observation = sample_observation();
  first.reserve_policy.discharge_floor = ReserveQuantity{ReserveUnit::Seconds, 601};
  first.reserve_policy.max_evidence_age = TickSpan{602};
  first.reserve_policy.max_future_skew = TickSpan{7};
  first.reserve_policy.minimum_quality = EvidenceQuality::Derived;
  first.last_verified_at = Tick{3303};

  ProtectedLoadObligation active;
  active.ref = id_of<ObligationRef>("obligation-a");
  active.load = id_of<LoadId>("load-a");
  active.tier = ObligationTier::LifeSafety;
  active.protection = ProtectionRequirement::MustRemainProtected;
  active.asserted_by = id_of<AuthorityRef>("authority-a");
  active.epoch = ControlEpoch{5};
  active.incarnation = Incarnation{4};
  active.asserted_at = Tick{1500};
  active.expires_at = Tick{9000};
  active.revision = ObligationRevision{3};
  ProtectedLoadObligation released = active;
  released.ref = id_of<ObligationRef>("obligation-b");
  released.tier = ObligationTier::NonEssential;
  released.protection = ProtectionRequirement::Informational;
  released.expires_at.reset();
  released.state = ObligationState::Released;
  released.released_by = id_of<AuthorityRef>("authority-b");
  released.released_at = Tick{1600};
  released.release_reason = "planned window";
  ProtectedLoadObligation suspended = released;
  suspended.ref = id_of<ObligationRef>("obligation-c");
  suspended.state = ObligationState::Suspended;
  first.obligations = {active, released, suspended};

  AuthorityGrant allowed;
  allowed.ref = id_of<AuthorityRef>("grant-a");
  allowed.scope = GrantScope::DischargeEnable;
  allowed.granted_by = id_of<AuthorityRef>("authority-a");
  allowed.epoch = ControlEpoch{7};
  allowed.incarnation = Incarnation{3};
  allowed.issued_at = Tick{1700};
  allowed.expires_at = Tick{9100};
  allowed.reserve_floor = ReserveQuantity{ReserveUnit::BasisPoints, 9999};
  allowed.note = "with a floor";
  allowed.revision = GrantRevision{5};
  AuthorityGrant revoked = allowed;
  revoked.ref = id_of<AuthorityRef>("grant-b");
  revoked.allowed = false;
  revoked.expires_at.reset();
  revoked.reserve_floor.reset();
  revoked.revoked_by = id_of<AuthorityRef>("authority-c");
  revoked.revoked_at = Tick{1800};
  first.grants = {allowed, revoked};

  UpsRecord second;
  second.id = id_of<UpsId>("ups-b");
  second.hardware = HardwareGeneration{1};
  second.lifecycle = LifecycleState::Standby;
  second.operating = OperatingState::Standby;
  second.basis = StateBasis::CommandedUnverified;
  second.revision = StateRevision{1};
  second.state_since = Tick{1001};
  second.registered_at = Tick{1001};
  second.in_flight = AttemptId{41};
  state.units = {first, second};

  state.attempts = {sample_attempt(30, "ups-a", AttemptPhase::Refused),
                    sample_attempt(31, "ups-a", AttemptPhase::Verified),
                    sample_attempt(33, "ups-b", AttemptPhase::Failed),
                    sample_attempt(34, "ups-b", AttemptPhase::Unsupported),
                    sample_attempt(41, "ups-b", AttemptPhase::Acknowledged)};
  AttemptRecord bare;
  bare.id = AttemptId{35};
  bare.key = id_of<IdempotencyKey>("key-35");
  bare.ups = id_of<UpsId>("ups-a");
  bare.planned_revision = StateRevision{1};
  bare.phase = AttemptPhase::Failed;
  bare.submitted_at = Tick{3035};
  state.attempts.insert(state.attempts.end() - 1, bare);

  for (const std::uint64_t number : {30u, 31u, 41u}) {
    IdempotencyEntry entry;
    entry.key = id_of<IdempotencyKey>("key-" + std::to_string(number));
    entry.attempt = AttemptId{number};
    entry.plan_digest = 0x8877665544332211ull + number;
    entry.recorded_at = Tick{3000 + static_cast<std::int64_t>(number)};
    state.idempotency.push_back(entry);
  }

  CommitLogEntry adopted;
  adopted.generation = StoreGeneration{88};
  adopted.operation = OperationKind::AuthorityAdopted;
  adopted.at = Tick{4900};
  CommitLogEntry planned;
  planned.generation = StoreGeneration{90};
  planned.attempt = AttemptId{41};
  planned.key = id_of<IdempotencyKey>("key-41");
  planned.operation = OperationKind::AttemptPlanned;
  planned.ups = id_of<UpsId>("ups-b");
  planned.revision = StateRevision{12};
  planned.at = Tick{5000};
  state.commit_log = {adopted, planned};
  return state;
}

// The same state as the given generation, as a store at the one before takes it.
inline ups_control::UpsState at_generation(ups_control::UpsState state, std::uint64_t generation) {
  state.generation = ups_control::StoreGeneration{generation};
  state.commit_log.erase(state.commit_log.begin(), state.commit_log.end() - 1);
  state.commit_log.back().generation = state.generation;
  return state;
}

}  // namespace uc_test

#endif  // UPS_CONTROL_TESTS_CONTRACT_SAMPLE_STATE_HPP
