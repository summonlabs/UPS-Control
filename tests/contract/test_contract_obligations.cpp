// Protected loads: what blocks a command that drops protection, and what does not.

#include <optional>
#include <string>
#include <vector>

#include "contract/verdict.hpp"

using namespace ups_control;
using namespace uc_test;

UC_TEST(contract_obligations, every_class_window_state_and_citation_follows_the_document) {
  const std::vector<std::optional<Tick>> ends = {std::nullopt, Tick{999}, Tick{1000}, Tick{1001}};
  for (const Operation& row : operations()) {
    for (int protection = 1; protection <= 3; ++protection) {
      for (const std::optional<Tick>& end : ends) {
        // The last one is asserted from an instant that has not come yet: it binds all the same.
        for (const std::int64_t begins : {400, 998, 1500}) {
          if (end.has_value() && end->value() <= begins) {
            continue;
          }
          for (const ObligationState state :
               {ObligationState::Active, ObligationState::Suspended, ObligationState::Released}) {
            for (int citation = 0; citation < 3; ++citation) {
              Unit unit;
              ProtectedLoadObligation obligation =
                  obligation_of("o-1", static_cast<ProtectionRequirement>(protection), "asserter-a", end);
              obligation.asserted_at = Tick{begins};
              unit.bind(state == ObligationState::Active ? obligation : ended(obligation, state));
              unit.bind(grant_of("asserter-a", row.scope));
              ControlCommand request = unit.command(row.kind);
              if (citation == 1) request.authority_ref = authority("asserter-a");
              if (citation == 2) request.authority_ref.reset();
              const EvaluationReport report = unit.ask(request);
              const Codes expected = lawful(unit, request);
              const std::string what = std::string(to_string(row.kind)) + ", class " +
                                       std::to_string(protection) + ", from " + std::to_string(begins) +
                                       ", until " + (end ? std::to_string(end->value()) : "ever") + ", " +
                                       to_string(state) + ", citation " + std::to_string(citation);
              check_report(report, expected, what);
              const bool blocked = expected.count(RefusalCode::ObligationUnreleased) != 0 ||
                                   expected.count(RefusalCode::ObligationExpired) != 0;
              const bool covered = row.drops && !blocked && state == ObligationState::Active &&
                                   protection != 3;
              UC_CHECK_MSG(report.protection.impact == (blocked   ? ProtectionImpact::DropsUndeclared
                                                        : covered ? ProtectionImpact::ReducedWithAuthority
                                                                  : ProtectionImpact::Preserves),
                           what + ": impact " + to_string(report.protection.impact));
            }
          }
        }
      }
    }
  }
}

UC_TEST(contract_obligations, protection_is_never_dropped_without_an_observation) {
  Unit unit;
  UC_CHECK(unit.ask(CommandKind::IsolateOutput).allowed);
  unit.record.observation.reset();
  check_report(unit.ask(CommandKind::IsolateOutput), {RefusalCode::ReserveEvidenceMissing}, "isolate_output");
  UC_CHECK(unit.ask(CommandKind::EnterMaintenanceBypass)
               .findings.back()
               .detail.find("no telemetry has ever been recorded") != std::string::npos);
}

UC_TEST(contract_obligations, old_and_future_evidence_is_not_called_a_contradiction) {
  Unit unit;
  unit.record.observation->observed_at = Tick{699};
  check_report(unit.ask(CommandKind::IsolateOutput), {RefusalCode::ReserveEvidenceStale}, "one tick too old");
  unit.record.observation->observed_at = Tick{1011};
  check_report(unit.ask(CommandKind::IsolateOutput), {RefusalCode::ReserveIndeterminate}, "beyond the skew");
  unit.record.observation->contradictory = true;
  check_report(unit.ask(CommandKind::IsolateOutput), {RefusalCode::ContradictoryObservation}, "a contradiction");
  unit.record.observation->contradictory = false;
  for (const std::int64_t usable : {700, 1000, 1010}) {
    unit.record.observation->observed_at = Tick{usable};
    UC_CHECK_MSG(unit.ask(CommandKind::IsolateOutput).allowed, "observed at " + std::to_string(usable));
  }
}

UC_TEST(contract_obligations, the_report_lists_references_in_order_and_within_the_bound) {
  Unit unit;
  for (const char* name : {"o-3", "o-1", "o-4", "o-2"}) {
    unit.bind(obligation_of(name, ProtectionRequirement::MustRemainProtected));
  }
  std::vector<ProtectedLoadObligation> shuffled = unit.record.obligations;
  std::swap(shuffled[0], shuffled[3]);
  std::swap(shuffled[1], shuffled[2]);
  for (const std::size_t bound : {std::size_t{4}, std::size_t{2}, std::size_t{0}}) {
    ResourceLimits limits;
    limits.max_obligations_at_risk = bound;
    const ProtectedImpactReport report = assess_protected_impact(shuffled, std::nullopt, Tick{1000}, limits);
    UC_CHECK_EQ(report.impact, ProtectionImpact::DropsUndeclared);
    UC_CHECK_EQ(report.unreleased.size(), bound);
    UC_CHECK(std::is_sorted(report.unreleased.begin(), report.unreleased.end()));
    UC_CHECK_EQ(report, assess_protected_impact(unit.record.obligations, std::nullopt, Tick{1000}, limits));
  }
}
