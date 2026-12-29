// All refusals: raised where the table says, every one listed, the lowest number first.

#include <functional>
#include <random>
#include <string>
#include <vector>

#include "contract/verdict.hpp"

using namespace ups_control;
using namespace uc_test;

namespace {

struct Defect {
  const char* name;
  std::function<void(Unit&, ControlCommand&)> make;
};

const std::vector<Defect>& defects() {
  static const std::vector<Defect> all = {
      {"unknown unit", [](Unit& unit, ControlCommand&) { unit.present = false; }},
      {"hardware", [](Unit&, ControlCommand& request) { request.ref.hardware = HardwareGeneration{1}; }},
      {"epoch behind", [](Unit&, ControlCommand& request) { request.authority.epoch = ControlEpoch{2}; }},
      {"epoch ahead", [](Unit&, ControlCommand& request) { request.authority.epoch = ControlEpoch{4}; }},
      {"incarnation", [](Unit&, ControlCommand& request) { request.authority.incarnation = Incarnation{4}; }},
      {"revision", [](Unit&, ControlCommand& request) { request.ref.revision = StateRevision{8}; }},
      {"no adapter", [](Unit& unit, ControlCommand&) { unit.adapter = false; }},
      {"no capability", [](Unit& unit, ControlCommand&) { unit.mask = 0; }},
      {"not revalidated", [](Unit& unit, ControlCommand&) { unit.revalidated = false; }},
      {"unknown state", [](Unit& unit, ControlCommand&) { unit.record.operating = OperatingState::Unknown; }},
      {"offline", [](Unit& unit, ControlCommand&) { unit.record.operating = OperatingState::Offline; }},
      {"maintenance", [](Unit& unit, ControlCommand&) { unit.record.lifecycle = LifecycleState::Maintenance; }},
      {"unverified", [](Unit& unit, ControlCommand&) { unit.record.basis = StateBasis::CommandedUnverified; }},
      {"obligation",
       [](Unit& unit, ControlCommand&) {
         unit.bind(obligation_of("o-1", ProtectionRequirement::MustRemainProtected));
       }},
      {"lapsed obligation",
       [](Unit& unit, ControlCommand&) {
         unit.bind(obligation_of("o-2", ProtectionRequirement::MayBeInterruptedWithAuthority, "asserter-a",
                                 Tick{1000}));
       }},
      {"no bypass",
       [](Unit& unit, ControlCommand&) {
         if (unit.record.observation) unit.record.observation->transfer.bypass_available = Bool3::False;
       }},
      {"not qualified",
       [](Unit& unit, ControlCommand&) {
         if (unit.record.observation) unit.record.observation->transfer.bypass_qualified = Bool3::Unknown;
       }},
      {"not synchronized",
       [](Unit& unit, ControlCommand&) {
         if (unit.record.observation) unit.record.observation->transfer.output_synchronized = Bool3::Unknown;
       }},
      {"not ready",
       [](Unit& unit, ControlCommand&) {
         if (unit.record.observation) unit.record.observation->transfer.transfer_ready = Bool3::False;
       }},
      {"no battery",
       [](Unit& unit, ControlCommand&) {
         if (unit.record.observation) unit.record.observation->transfer.battery_ready = Bool3::Unknown;
       }},
      {"no floor", [](Unit& unit, ControlCommand&) { unit.record.reserve_policy.discharge_floor.reset(); }},
      {"never observed", [](Unit& unit, ControlCommand&) { unit.record.observation.reset(); }},
      {"stale",
       [](Unit& unit, ControlCommand&) {
         if (unit.record.observation) unit.record.observation->observed_at = Tick{699};
       }},
      {"future",
       [](Unit& unit, ControlCommand&) {
         if (unit.record.observation) unit.record.observation->observed_at = Tick{1011};
       }},
      {"unknown reserve",
       [](Unit& unit, ControlCommand&) {
         if (unit.record.observation) {
           unit.record.observation->battery.reserve = unknown_reserve(UnknownReason::NotReported);
         }
       }},
      {"other unit class",
       [](Unit&, ControlCommand& request) {
         request.parameters.reserve_requirement =
             ReserveRequirement{ReserveQuantity{ReserveUnit::WattHours, 1}};
       }},
      {"weak quality",
       [](Unit& unit, ControlCommand&) {
         if (unit.record.observation && unit.record.observation->battery.reserve.state == ReserveState::Known) {
           unit.record.observation->battery.reserve.quality = EvidenceQuality::Derived;
         }
       }},
      {"below the floor",
       [](Unit&, ControlCommand& request) {
         request.parameters.reserve_requirement =
             ReserveRequirement{ReserveQuantity{ReserveUnit::Seconds, 901}};
       }},
      {"nothing cited", [](Unit&, ControlCommand& request) { request.authority_ref.reset(); }},
      {"grant of nobody", [](Unit&, ControlCommand& request) { request.authority_ref = authority("nobody"); }},
      {"grant of another scope",
       [](Unit&, ControlCommand& request) {
         request.authority_ref = authority(Unit::grant_name(GrantScope::PolicyChange));
       }},
      {"grant denies",
       [](Unit& unit, ControlCommand& request) { unit.grant(operation(request.kind).scope).allowed = false; }},
      {"another grant denies",
       [](Unit& unit, ControlCommand& request) {
         unit.bind(grant_of("z-denial", operation(request.kind).scope, false));
       }},
      {"grant lapses now",
       [](Unit& unit, ControlCommand& request) {
         unit.grant(operation(request.kind).scope).expires_at = Tick{1000};
       }},
      {"grant revoked",
       [](Unit& unit, ControlCommand& request) {
         AuthorityGrant& grant = unit.grant(operation(request.kind).scope);
         grant.revoked_by = authority("revoker");
         grant.revoked_at = Tick{800};
       }},
      {"grant of an older epoch",
       [](Unit& unit, ControlCommand& request) {
         unit.grant(operation(request.kind).scope).epoch = ControlEpoch{2};
       }},
      {"grant of another incarnation",
       [](Unit& unit, ControlCommand& request) {
         unit.grant(operation(request.kind).scope).incarnation = Incarnation{4};
       }},
      {"grant with a floor above the reserve",
       [](Unit& unit, ControlCommand& request) {
         unit.grant(operation(request.kind).scope).reserve_floor = ReserveQuantity{ReserveUnit::Seconds, 901};
       }},
      {"in flight", [](Unit& unit, ControlCommand&) { unit.record.in_flight = AttemptId{9}; }},
      {"contradictory",
       [](Unit& unit, ControlCommand&) {
         if (unit.record.observation) {
           unit.record.observation->contradictory = true;
           unit.record.observation->contradiction_detail = "test";
         }
       }},
      {"inconsistent record", [](Unit& unit, ControlCommand&) { unit.record.operating = OperatingState::Retired; }}};
  return all;
}

}  // namespace

UC_TEST(contract_precedence, a_request_without_a_defect_is_allowed_from_a_state_with_the_edge) {
  for (const Operation& row : operations()) {
    Unit unit;
    if (row.target == OperatingState::OnlineNormal) {
      unit.record.operating = row.kind == CommandKind::AbortTest ? OperatingState::SelfTest
                                                                 : OperatingState::MaintenanceBypass;
    }
    if (row.kind == CommandKind::ReturnFromIsolation) {
      unit.record.operating = OperatingState::Isolated;
    }
    const EvaluationReport report = unit.ask(row.kind);
    UC_CHECK_MSG(report.allowed && report.findings.empty() && report.primary == RefusalCode::None,
                 std::string(to_string(row.kind)) + ": " + to_string(report.primary));
  }
}

UC_TEST(contract_precedence, every_pair_of_defects_lists_both_and_names_the_lowest) {
  std::size_t failures = 0;
  Codes seen;
  for (const Operation& row : operations()) {
    for (const Defect& first : defects()) {
      for (const Defect& second : defects()) {
        Unit unit;
        ControlCommand request = unit.command(row.kind);
        first.make(unit, request);
        second.make(unit, request);
        const Codes expected = lawful(unit, request);
        const EvaluationReport report = unit.ask(request);
        seen.insert(expected.begin(), expected.end());
        const bool wrong = codes_of(report.findings) != expected || report.allowed != expected.empty() ||
                           report.primary != (expected.empty() ? RefusalCode::None : *expected.begin());
        if (wrong && ++failures <= 8) {
          check_report(report, expected,
                       std::string(to_string(row.kind)) + " with " + first.name + " and " + second.name);
        }
      }
    }
  }
  UC_CHECK_EQ(failures, std::size_t{0});
  // Codes 2, 7, 14 and 34 belong to the request shape, the lifecycle change and the key.
  UC_CHECK_EQ(seen.size(), std::size_t{32});
}

UC_TEST(contract_precedence, random_requests_are_judged_as_the_document_says) {
  std::mt19937_64 random(235);
  std::size_t failures = 0;
  std::size_t allowed = 0;
  for (int round = 0; round < kRounds; ++round) {
    const Unit unit = random_unit(random);
    const ControlCommand request = random_request(unit, random);
    const Codes expected = lawful(unit, request);
    const EvaluationReport report = unit.ask(request);
    allowed += report.allowed ? 1U : 0U;
    if ((codes_of(report.findings) != expected || report.allowed != expected.empty()) && ++failures <= 8) {
      check_report(report, expected, "round " + std::to_string(round) + " " + to_string(request.kind));
    }
  }
  UC_CHECK_EQ(failures, std::size_t{0});
  UC_CHECK(allowed > 0);
}

UC_TEST(contract_precedence, a_bound_on_the_findings_never_permits_anything) {
  for (const std::size_t bound : {std::size_t{0}, std::size_t{1}, std::size_t{2}}) {
    Unit unit;
    unit.limits.max_findings = bound;
    ControlCommand request = unit.command(CommandKind::EnterStaticBypass);
    UC_CHECK(unit.ask(request).allowed);
    request.ref.revision = StateRevision{6};
    request.authority_ref.reset();
    unit.record.in_flight = AttemptId{9};
    const EvaluationReport report = unit.ask(request);
    UC_CHECK_MSG(!report.allowed, "allowed with a bound of " + std::to_string(bound));
    UC_CHECK_EQ(report.primary, RefusalCode::StaleRevision);
    UC_CHECK(!report.primary_detail.empty());
    UC_CHECK_EQ(report.findings.size(), bound);

    unit.present = false;
    const EvaluationReport missing = unit.ask(request);
    UC_CHECK(!missing.allowed);
    UC_CHECK_EQ(missing.primary, RefusalCode::UnknownUps);
  }
}

UC_TEST(contract_precedence, a_bound_on_the_obligations_never_permits_anything) {
  for (const std::size_t bound : {std::size_t{0}, std::size_t{1}, std::size_t{2}}) {
    Unit unit;
    unit.limits.max_obligations_at_risk = bound;
    unit.bind(obligation_of("o-1", ProtectionRequirement::MustRemainProtected, "asserter-a", Tick{900}));
    unit.bind(obligation_of("o-2", ProtectionRequirement::MustRemainProtected, "asserter-a", Tick{900}));
    unit.bind(obligation_of("o-3", ProtectionRequirement::MustRemainProtected));
    for (const CommandKind kind : {CommandKind::EnterMaintenanceBypass, CommandKind::IsolateOutput}) {
      const EvaluationReport report = unit.ask(kind);
      check_report(report, {RefusalCode::ObligationUnreleased, RefusalCode::ObligationExpired},
                   std::string(to_string(kind)) + " with a bound of " + std::to_string(bound));
      UC_CHECK_EQ(report.protection.impact, ProtectionImpact::DropsUndeclared);
      UC_CHECK(report.protection.unreleased.size() <= bound);
    }
  }
}

UC_TEST(contract_precedence, warnings_never_block_and_name_what_they_mean) {
  Unit unit;
  unit.record.observation->observed_at = Tick{699};
  unit.record.observation->provenance = Provenance::SyntheticAdapter;
  unit.grant(GrantScope::TestExecution).expires_at.reset();
  const EvaluationReport report = unit.ask(CommandKind::StartSelfTest);
  UC_CHECK(report.allowed);
  UC_CHECK(report.findings.empty());
  UC_CHECK_MSG(codes_of(report.warnings) == (Codes{RefusalCode::ReserveEvidenceStale, RefusalCode::AuthorityExpired,
                                                   RefusalCode::ContradictoryObservation}),
               text_of(codes_of(report.warnings)));
}
