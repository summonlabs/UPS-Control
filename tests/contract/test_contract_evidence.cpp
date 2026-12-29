// Freshness, contradictions, and the comparison of reserves.

#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <vector>

#include "contract/verdict.hpp"

using namespace ups_control;
using namespace uc_test;

namespace {

constexpr std::int64_t kLargest = (std::numeric_limits<std::int64_t>::max)();
constexpr std::int64_t kSmallest = (std::numeric_limits<std::int64_t>::min)();

FreshnessVerdict fresh(std::int64_t observed, std::int64_t now, std::int64_t age, std::int64_t skew) {
  return evaluate_freshness(Tick{observed}, Tick{now}, FreshnessPolicy{TickSpan{age}, TickSpan{skew}});
}

/// One phrase per rule, in the order of the document.
const std::vector<std::string>& rules() {
  static const std::vector<std::string> phrases = {
      "a fault is asserted while",
      "faulted while no fault is asserted",
      "on battery while the battery reports charging",
      "recharging while the battery reports discharging",
      "on maintenance bypass while no bypass path is reported",
      "reserve is exactly zero",
      "known with an unknown evidence quality",
      "charging is reported while charging is reported inhibited",
      "discharging is reported while discharging is reported inhibited",
      "discharging while the discharge path is reported disabled",
      "recharging while the recharge path is reported disabled"};
  return phrases;
}

std::vector<int> expected_rules(const TelemetryReport& report) {
  using S = OperatingState;
  using A = BatteryActivity;
  std::vector<int> fired;
  const S state = report.operating;
  if (state == S::Unknown) {
    return fired;
  }
  const auto rule = [&fired](int number, bool holds) {
    if (holds) {
      fired.push_back(number);
    }
  };
  const BatteryReading& battery = report.battery;
  const bool known = battery.reserve.state == ReserveState::Known;
  rule(1, report.fault_present == Bool3::True && (state == S::OnlineNormal || state == S::Recharge ||
                                                  state == S::SelfTest || state == S::BatteryTest));
  rule(2, state == S::Faulted && report.fault_present == Bool3::False);
  rule(3, state == S::OnlineBattery && battery.activity == A::Charging);
  rule(4, state == S::Recharge && battery.activity == A::Discharging);
  rule(5, state == S::MaintenanceBypass && report.transfer.bypass_kind == BypassKind::None);
  rule(6, state == S::OnlineBattery && known && battery.reserve.quantity.value == 0);
  rule(7, known && battery.reserve.quality == EvidenceQuality::Unknown);
  rule(8, battery.activity == A::Charging && battery.charge_inhibited == Bool3::True);
  rule(9, battery.activity == A::Discharging && battery.discharge_inhibited == Bool3::True);
  rule(10, (state == S::OnlineBattery || state == S::BatteryTest) &&
               report.capability.discharge_enabled == Bool3::False);
  rule(11, state == S::Recharge && report.capability.recharge_enabled == Bool3::False);
  return fired;
}

std::vector<ReserveObservation> reserves() {
  ReserveObservation unqualified =
      known_reserve(ReserveQuantity{ReserveUnit::Seconds, 5}, EvidenceQuality::Measured);
  unqualified.quality = EvidenceQuality::Unknown;
  return {unknown_reserve(UnknownReason::NotReported),
          known_reserve(ReserveQuantity{ReserveUnit::Seconds, 0}, EvidenceQuality::Measured),
          known_reserve(ReserveQuantity{ReserveUnit::WattHours, 5}, EvidenceQuality::Estimated), unqualified};
}

/// Every combination of what the rules look at, for one operating state.
template <typename Check>
void each_report(OperatingState state, Check check) {
  TelemetryReport report;
  report.operating = state;
  for (const Bool3 fault : all_bool3()) {
    for (int activity = 0; activity < 5; ++activity) {
      for (const Bool3 charge : all_bool3()) {
        for (const Bool3 discharge : all_bool3()) {
          for (int kind = 0; kind < 4; ++kind) {
            for (const Bool3 recharge_enabled : all_bool3()) {
              for (const Bool3 discharge_enabled : all_bool3()) {
                for (const ReserveObservation& reserve : reserves()) {
                  report.fault_present = fault;
                  report.battery.activity = static_cast<BatteryActivity>(activity);
                  report.battery.charge_inhibited = charge;
                  report.battery.discharge_inhibited = discharge;
                  report.transfer.bypass_kind = static_cast<BypassKind>(kind);
                  report.capability.recharge_enabled = recharge_enabled;
                  report.capability.discharge_enabled = discharge_enabled;
                  report.battery.reserve = reserve;
                  check(report);
                }
              }
            }
          }
        }
      }
    }
  }
}

ReserveAssessment assess(const Unit& unit, std::optional<ReserveQuantity> floor, bool revalidated = true) {
  std::optional<ReserveRequirement> requirement;
  if (floor.has_value()) {
    requirement = ReserveRequirement{floor.value()};
  }
  return evaluate_reserve(requirement, unit.record.reserve_policy,
                          unit.record.observation.has_value() ? &unit.record.observation.value() : nullptr,
                          std::nullopt, unit.now, revalidated);
}

}  // namespace

UC_TEST(contract_evidence, freshness_changes_exactly_at_its_edges) {
  UC_CHECK_EQ(fresh(700, 1000, 300, 10), FreshnessVerdict::Fresh);
  UC_CHECK_EQ(fresh(699, 1000, 300, 10), FreshnessVerdict::Stale);
  UC_CHECK_EQ(fresh(1000, 1000, 0, 0), FreshnessVerdict::Fresh);
  UC_CHECK_EQ(fresh(999, 1000, 0, 0), FreshnessVerdict::Stale);
  UC_CHECK_EQ(fresh(1001, 1000, 300, 0), FreshnessVerdict::FutureObservation);
  UC_CHECK_EQ(fresh(1010, 1000, 300, 10), FreshnessVerdict::Fresh);
  UC_CHECK_EQ(fresh(1011, 1000, 300, 10), FreshnessVerdict::FutureObservation);
  UC_CHECK_EQ(fresh(1, kLargest, kLargest - 1, 0), FreshnessVerdict::Fresh);
  UC_CHECK_EQ(fresh(1, kLargest, kLargest - 2, 0), FreshnessVerdict::Stale);
  UC_CHECK_EQ(fresh(kLargest, 1, 0, kLargest - 1), FreshnessVerdict::Fresh);
  UC_CHECK_EQ(fresh(kLargest, 1, 0, kLargest - 2), FreshnessVerdict::FutureObservation);
  UC_CHECK_EQ(fresh(1000, 1000, kSmallest, kLargest), FreshnessVerdict::Stale);
  UC_CHECK_EQ(fresh(1001, 1000, 300, kSmallest), FreshnessVerdict::FutureObservation);
  for (const std::int64_t never : {std::int64_t{0}, std::int64_t{-1}, kSmallest}) {
    UC_CHECK_EQ(fresh(never, 1000, kLargest, kLargest), FreshnessVerdict::NeverObserved);
    UC_CHECK_EQ(fresh(1000, never, kLargest, kLargest), FreshnessVerdict::NeverObserved);
  }
}

UC_TEST(contract_evidence, the_eleven_rules_fire_alone_together_and_in_order) {
  std::size_t failures = 0;
  std::set<int> seen;
  for (const OperatingState state : all_operating()) {
    if (state == OperatingState::Unknown) {
      continue;
    }
    each_report(state, [&](const TelemetryReport& report) {
      const std::vector<int> expected = expected_rules(report);
      const std::vector<std::string> found = find_contradictions(report);
      bool same = found.size() == expected.size();
      for (std::size_t index = 0; same && index < found.size(); ++index) {
        same = found[index].find(rules()[static_cast<std::size_t>(expected[index] - 1)]) != std::string::npos;
      }
      seen.insert(expected.begin(), expected.end());
      if (!same && ++failures <= 5) {
        UC_CHECK_MSG(same, std::string("in ") + to_string(state) + ": " + std::to_string(found.size()) +
                               " found, " + std::to_string(expected.size()) + " expected, first found: " +
                               (found.empty() ? std::string("none") : found.front()));
      }
    });
  }
  UC_CHECK_EQ(failures, std::size_t{0});
  UC_CHECK_EQ(seen.size(), std::size_t{11});
}

UC_TEST(contract_evidence, no_rule_fires_for_the_unknown_operating_state) {
  std::size_t fired = 0;
  std::string first;
  each_report(OperatingState::Unknown, [&](const TelemetryReport& report) {
    const std::vector<std::string> found = find_contradictions(report);
    if (!found.empty() && ++fired == 1) {
      first = found.front();
    }
  });
  UC_CHECK_MSG(fired == 0, std::to_string(fired) + " reports, first: " + first);
}

UC_TEST(contract_evidence, reserves_compare_exactly_within_a_class_and_never_across) {
  const std::vector<ReserveQuantity> equal = {ReserveQuantity{ReserveUnit::MilliwattHours, 2000000},
                                              ReserveQuantity{ReserveUnit::WattHours, 2000},
                                              ReserveQuantity{ReserveUnit::KilowattHours, 2}};
  const std::vector<ReserveQuantity> others = {ReserveQuantity{ReserveUnit::Seconds, 2000000},
                                               ReserveQuantity{ReserveUnit::BasisPoints, 10000}};
  const auto outcome = [](const ReserveQuantity& have, const ReserveQuantity& floor) {
    Unit unit;
    unit.record.reserve_policy.discharge_floor.reset();
    unit.record.observation->battery.reserve = known_reserve(have, EvidenceQuality::Measured);
    return assess(unit, floor);
  };
  for (const ReserveQuantity& have : equal) {
    for (const ReserveQuantity& floor : equal) {
      UC_CHECK_EQ(outcome(have, floor).outcome, ReserveOutcome::Sufficient);
      UC_CHECK_EQ(outcome(have, ReserveQuantity{floor.unit, floor.value + 1}).outcome,
                  ReserveOutcome::Insufficient);
      UC_CHECK_EQ(outcome(ReserveQuantity{have.unit, have.value - 1}, floor).outcome,
                  ReserveOutcome::Insufficient);
    }
    for (const ReserveQuantity& other : others) {
      UC_CHECK_EQ(outcome(have, other).reason, ReserveIndeterminacy::UnitMismatch);
      UC_CHECK_EQ(outcome(other, have).reason, ReserveIndeterminacy::UnitMismatch);
      UC_CHECK_EQ(outcome(other, ReserveQuantity{have.unit, 0}).outcome, ReserveOutcome::Indeterminate);
    }
  }
  UC_CHECK_EQ(outcome(others[0], others[1]).reason, ReserveIndeterminacy::UnitMismatch);
  UC_CHECK_EQ(outcome(others[1], others[1]).outcome, ReserveOutcome::Sufficient);
}

UC_TEST(contract_evidence, a_reserve_in_no_documented_state_satisfies_nothing) {
  for (const int state : {0, 3, 255}) {
    Unit unit;
    unit.record.observation->battery.reserve.state = static_cast<ReserveState>(state);
    const ReserveAssessment assessment = assess(unit, std::nullopt);
    UC_CHECK_EQ(assessment.outcome, ReserveOutcome::Indeterminate);
    UC_CHECK_EQ(assessment.reason, ReserveIndeterminacy::EvidenceUnknown);
  }
}

UC_TEST(contract_evidence, recorded_evidence_is_never_reported_as_never_observed) {
  const auto check = [](const ReserveAssessment& assessment, FreshnessVerdict freshness, const char* what) {
    UC_CHECK_MSG(assessment.freshness == freshness,
                 std::string(what) + ": " + to_string(assessment.freshness));
    UC_CHECK_MSG(assessment.evidence.has_value(), std::string(what) + ": no evidence is named");
    UC_CHECK_EQ(assessment.observed_at, Tick{990});
  };
  Unit unknown;
  unknown.record.observation->battery.reserve = unknown_reserve(UnknownReason::SensorFault);
  check(assess(unknown, std::nullopt), FreshnessVerdict::Fresh, "an unknown reserve");
  Unit free;
  free.record.reserve_policy.discharge_floor.reset();
  check(assess(free, std::nullopt), FreshnessVerdict::Fresh, "no floor");
  Unit contradictory;
  contradictory.record.observation->contradictory = true;
  check(assess(contradictory, std::nullopt), FreshnessVerdict::Fresh, "a contradiction");
  check(assess(Unit{}, std::nullopt, false), FreshnessVerdict::NotRevalidated, "a recovered store");
  UC_CHECK_EQ(contradictory.readiness().reserve_freshness, FreshnessVerdict::Fresh);

  Unit never;
  never.record.observation.reset();
  UC_CHECK_EQ(assess(never, std::nullopt).freshness, FreshnessVerdict::NeverObserved);
}
