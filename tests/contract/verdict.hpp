#pragma once

// One unit in memory with everything a command needs, and what the document says about
// it. The tables below are written by hand from docs/authority-and-transitions.md; none
// of them asks the library.

#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "detail/evaluate.hpp"
#include "test_harness.hpp"
#include "ups_control/adapter.hpp"

namespace uc_test {

using namespace ups_control;
using Codes = std::set<RefusalCode>;
using States = std::set<OperatingState>;

inline const std::vector<OperatingState>& all_operating() {
  static const std::vector<OperatingState> states = {
      OperatingState::Unknown,       OperatingState::Offline,      OperatingState::Standby,
      OperatingState::OnlineNormal,  OperatingState::OnlineBattery, OperatingState::StaticBypass,
      OperatingState::MaintenanceBypass, OperatingState::Recharge, OperatingState::SelfTest,
      OperatingState::BatteryTest,   OperatingState::Faulted,      OperatingState::Isolated,
      OperatingState::Retired};
  return states;
}

inline const std::vector<LifecycleState>& all_lifecycle() {
  static const std::vector<LifecycleState> states = {
      LifecycleState::Commissioning, LifecycleState::Standby,  LifecycleState::InService,
      LifecycleState::Maintenance,   LifecycleState::Degraded, LifecycleState::Faulted,
      LifecycleState::Isolated,      LifecycleState::Decommissioned};
  return states;
}

inline const std::vector<Bool3>& all_bool3() {
  static const std::vector<Bool3> values = {Bool3::Unknown, Bool3::True, Bool3::False};
  return values;
}

/// "Legal control successors".
inline States operating_row(OperatingState from) {
  using S = OperatingState;
  switch (from) {
    case S::Unknown: return {};
    case S::Offline: return {S::Standby, S::Isolated, S::Retired};
    case S::Standby: return {S::OnlineNormal, S::Offline, S::Faulted, S::Isolated, S::Retired};
    case S::OnlineNormal:
      return {S::OnlineBattery, S::StaticBypass, S::MaintenanceBypass, S::SelfTest, S::BatteryTest,
              S::Recharge, S::Standby, S::Faulted, S::Isolated};
    case S::OnlineBattery:
      return {S::OnlineNormal, S::Recharge, S::StaticBypass, S::Standby, S::Faulted, S::Isolated};
    case S::StaticBypass:
      return {S::OnlineNormal, S::MaintenanceBypass, S::Standby, S::Faulted, S::Isolated};
    case S::MaintenanceBypass:
      return {S::StaticBypass, S::OnlineNormal, S::Standby, S::Isolated, S::Retired};
    case S::Recharge:
      return {S::OnlineNormal, S::OnlineBattery, S::Standby, S::Faulted, S::Isolated};
    case S::SelfTest: return {S::OnlineNormal, S::OnlineBattery, S::StaticBypass, S::Faulted};
    case S::BatteryTest:
      return {S::OnlineNormal, S::Recharge, S::OnlineBattery, S::StaticBypass, S::Faulted};
    case S::Faulted: return {S::Isolated, S::Offline, S::Retired};
    case S::Isolated: return {S::Standby, S::Offline, S::Retired};
    case S::Retired: return {};
  }
  return {};
}

/// "Operating states that are consistent with it".
inline bool pair_is_consistent(LifecycleState lifecycle, OperatingState operating) {
  using S = OperatingState;
  switch (lifecycle) {
    case LifecycleState::Commissioning:
      return States{S::Unknown, S::Offline, S::Standby, S::Isolated}.count(operating) != 0;
    case LifecycleState::Isolated: return States{S::Isolated, S::Offline, S::Retired}.count(operating) != 0;
    case LifecycleState::Decommissioned: return States{S::Retired, S::Offline}.count(operating) != 0;
    default: return operating != S::Retired;
  }
}

inline bool lifecycle_lets_control(LifecycleState state) {
  return state == LifecycleState::Standby || state == LifecycleState::InService ||
         state == LifecycleState::Degraded;
}

/// One operation: its effect, its scope, and what it depends on.
struct Operation {
  CommandKind kind;
  std::optional<OperatingState> target;
  GrantScope scope;
  bool availability, qualification, synchronisation, transfer, battery;
  bool reserve;
  bool drops;
};

inline const std::vector<Operation>& operations() {
  using K = CommandKind;
  using S = OperatingState;
  using G = GrantScope;
  static const std::vector<Operation> rows = {
      {K::EnterStaticBypass, S::StaticBypass, G::BypassTransfer, true, true, true, true, true, false, false},
      {K::LeaveStaticBypass, S::OnlineNormal, G::BypassTransfer, false, false, false, true, false, false, false},
      {K::EnterMaintenanceBypass, S::MaintenanceBypass, G::MaintenanceEntry, true, true, false, false, false, false, true},
      {K::LeaveMaintenanceBypass, S::OnlineNormal, G::MaintenanceEntry, false, false, false, true, false, false, false},
      {K::StartSelfTest, S::SelfTest, G::TestExecution, false, false, false, false, false, false, false},
      {K::StartBatteryTest, S::BatteryTest, G::TestExecution, false, false, false, false, false, true, false},
      {K::AbortTest, S::OnlineNormal, G::TestExecution, false, false, false, false, false, false, false},
      {K::EnableRecharge, std::nullopt, G::RechargeEnable, false, false, false, false, false, false, false},
      {K::DisableRecharge, std::nullopt, G::RechargeEnable, false, false, false, false, false, false, false},
      {K::EnableDischarge, std::nullopt, G::DischargeEnable, false, false, false, false, false, true, false},
      {K::DisableDischarge, std::nullopt, G::DischargeEnable, false, false, false, false, false, false, false},
      {K::IsolateOutput, S::Isolated, G::IsolationControl, false, false, false, false, false, false, true},
      {K::ReturnFromIsolation, S::Standby, G::IsolationControl, false, false, false, false, false, false, false},
      {K::ClearFaults, std::nullopt, G::FaultClear, false, false, false, false, false, false, false}};
  return rows;
}

inline const Operation& operation(CommandKind kind) {
  return operations()[static_cast<std::size_t>(static_cast<int>(kind) - 1)];
}

inline AuthorityRef authority(const std::string& text) { return AuthorityRef::parse(text).value(); }

constexpr ControlContext kContext{ControlEpoch{3}, Incarnation{5}};

/// A grant of the current epoch, issued at 500, that lapses at 5000.
inline AuthorityGrant grant_of(const std::string& name, GrantScope scope, bool allowed = true) {
  AuthorityGrant grant;
  grant.ref = authority(name);
  grant.scope = scope;
  grant.granted_by = authority("upstream");
  grant.epoch = kContext.epoch;
  grant.incarnation = kContext.incarnation;
  grant.issued_at = Tick{500};
  grant.expires_at = Tick{5000};
  grant.allowed = allowed;
  grant.revision = GrantRevision{1};
  return grant;
}

inline ProtectedLoadObligation obligation_of(const std::string& name, ProtectionRequirement protection,
                                             const std::string& asserted_by = "asserter-a",
                                             std::optional<Tick> expires_at = std::nullopt) {
  ProtectedLoadObligation obligation;
  obligation.ref = ObligationRef::parse(name).value();
  obligation.load = LoadId::parse("load-1").value();
  obligation.protection = protection;
  obligation.asserted_by = authority(asserted_by);
  obligation.epoch = kContext.epoch;
  obligation.incarnation = kContext.incarnation;
  obligation.asserted_at = Tick{400};
  obligation.expires_at = expires_at;
  obligation.revision = ObligationRevision{1};
  return obligation;
}

inline ProtectedLoadObligation ended(ProtectedLoadObligation obligation, ObligationState state) {
  obligation.state = state;
  obligation.released_by = authority("releaser");
  obligation.released_at = Tick{600};
  obligation.release_reason = "test";
  return obligation;
}

struct Unit {
  UpsState state;
  UpsRecord record;
  ResourceLimits limits;
  bool present = true;
  bool revalidated = true;
  bool adapter = true;
  std::uint32_t mask = 0;
  Tick now{1000};

  Unit() {
    state.generation = StoreGeneration{1};
    state.epoch = kContext.epoch;
    state.incarnation = kContext.incarnation;
    state.created_at = Tick{1};
    state.updated_at = Tick{1};
    for (const Operation& row : operations()) {
      mask |= command_kind_bit(row.kind);
    }
    record.id = UpsId::parse("ups-1").value();
    record.hardware = HardwareGeneration{2};
    record.lifecycle = LifecycleState::InService;
    record.operating = OperatingState::OnlineNormal;
    record.basis = StateBasis::Observed;
    record.revision = StateRevision{7};
    record.state_since = Tick{1};
    record.registered_at = Tick{1};
    record.reserve_policy.discharge_floor = ReserveQuantity{ReserveUnit::Seconds, 600};
    record.reserve_policy.max_evidence_age = TickSpan{300};
    record.reserve_policy.max_future_skew = TickSpan{10};
    ObservationRecord observation;
    observation.evidence = EvidenceId::parse("ev-1").value();
    observation.source = SourceId::parse("source-1").value();
    observation.provenance = Provenance::AdapterReported;
    observation.revision = SourceRevision{1};
    observation.observed_at = Tick{990};
    observation.received_at = Tick{990};
    observation.operating = OperatingState::OnlineNormal;
    observation.transfer.bypass_kind = BypassKind::Static;
    observation.transfer.bypass_available = Bool3::True;
    observation.transfer.bypass_qualified = Bool3::True;
    observation.transfer.output_synchronized = Bool3::True;
    observation.transfer.transfer_ready = Bool3::True;
    observation.transfer.battery_ready = Bool3::True;
    observation.battery.reserve =
        known_reserve(ReserveQuantity{ReserveUnit::Seconds, 900}, EvidenceQuality::Measured);
    record.observation = observation;
    for (const GrantScope scope :
         {GrantScope::BypassTransfer, GrantScope::MaintenanceEntry, GrantScope::TestExecution,
          GrantScope::RechargeEnable, GrantScope::DischargeEnable, GrantScope::IsolationControl,
          GrantScope::FaultClear, GrantScope::PolicyChange}) {
      bind(grant_of(grant_name(scope), scope));
    }
  }

  static std::string grant_name(GrantScope scope) { return std::string("g-") + to_string(scope); }

  /// Binds or replaces, in the order of the references.
  void bind(const AuthorityGrant& grant) {
    std::erase_if(record.grants, [&](const AuthorityGrant& other) { return other.ref == grant.ref; });
    record.grants.push_back(grant);
    std::sort(record.grants.begin(), record.grants.end(),
              [](const AuthorityGrant& left, const AuthorityGrant& right) { return left.ref < right.ref; });
  }

  void bind(const ProtectedLoadObligation& obligation) {
    std::erase_if(record.obligations,
                  [&](const ProtectedLoadObligation& other) { return other.ref == obligation.ref; });
    record.obligations.push_back(obligation);
    std::sort(record.obligations.begin(), record.obligations.end(),
              [](const ProtectedLoadObligation& left, const ProtectedLoadObligation& right) {
                return left.ref < right.ref;
              });
  }

  AuthorityGrant& grant(GrantScope scope) {
    const AuthorityRef ref = authority(grant_name(scope));
    return *std::find_if(record.grants.begin(), record.grants.end(),
                         [&](const AuthorityGrant& other) { return other.ref == ref; });
  }

  ControlCommand command(CommandKind kind) const {
    ControlCommand request;
    request.authority = kContext;
    request.ref = UpsRef{record.id, record.hardware, record.revision};
    request.now = now;
    request.key = IdempotencyKey::parse("key-1").value();
    request.kind = kind;
    request.authority_ref = authority(grant_name(operation(kind).scope));
    return request;
  }

  Result<EvaluationReport> evaluate(const ControlCommand& request) const {
    detail::EvaluationInputs inputs;
    inputs.state = &state;
    inputs.record = present ? &record : nullptr;
    inputs.command = &request;
    inputs.limits = &limits;
    inputs.revalidated = revalidated;
    inputs.adapter_bound = adapter;
    inputs.adapter_supported_commands = mask;
    inputs.adapter = AdapterId::parse("adapter-1").value();
    inputs.basis_confirmed = true;
    return detail::evaluate_transition(inputs);
  }

  EvaluationReport ask(const ControlCommand& request) const { return UC_REQUIRE_OK(evaluate(request)); }
  EvaluationReport ask(CommandKind kind) const { return ask(command(kind)); }

  ReadinessReport readiness() const {
    return detail::compute_readiness(state, record, limits, now, revalidated, adapter, mask, true);
  }
};

inline Codes codes_of(const std::vector<EvaluationFinding>& findings) {
  Codes codes;
  for (const EvaluationFinding& finding : findings) {
    codes.insert(finding.code);
  }
  return codes;
}

inline std::string text_of(const Codes& codes) {
  std::string text = "{";
  for (const RefusalCode code : codes) {
    text += std::string(text.size() > 1 ? ", " : "") + to_string(code);
  }
  return text + "}";
}

enum class Evidence { Usable, Missing, Stale, Future, Contradictory };

/// "Freshness": exactly max_age old is fresh, one tick older is stale; ahead of the
/// instant is fresh only within the skew.
inline Evidence evidence_of(const Unit& unit, Tick now) {
  if (!unit.record.observation.has_value()) {
    return Evidence::Missing;
  }
  if (unit.record.observation->contradictory) {
    return Evidence::Contradictory;
  }
  const std::int64_t age = now.value() - unit.record.observation->observed_at.value();
  if (age < 0) {
    return -age <= unit.record.reserve_policy.max_future_skew.value() ? Evidence::Usable : Evidence::Future;
  }
  return age <= unit.record.reserve_policy.max_evidence_age.value() ? Evidence::Usable : Evidence::Stale;
}

struct Magnitude {
  int unit_class;
  std::int64_t value;
};

inline Magnitude magnitude(const ReserveQuantity& quantity) {
  switch (quantity.unit) {
    case ReserveUnit::MilliwattHours: return {1, quantity.value};
    case ReserveUnit::WattHours: return {1, quantity.value * 1000};
    case ReserveUnit::KilowattHours: return {1, quantity.value * 1000000};
    case ReserveUnit::Seconds: return {2, quantity.value};
    case ReserveUnit::BasisPoints: return {3, quantity.value};
  }
  return {0, 0};
}

inline int quality_rank(EvidenceQuality quality) {
  switch (quality) {
    case EvidenceQuality::Unknown: return 0;
    case EvidenceQuality::Derived: return 1;
    case EvidenceQuality::Estimated: return 2;
    case EvidenceQuality::Measured: return 3;
  }
  return 0;
}

/// Every refusal the document demands for this request, without order.
inline Codes lawful(const Unit& unit, const ControlCommand& request) {
  using R = RefusalCode;
  if (!unit.present) {
    return {R::UnknownUps};
  }
  Codes codes;
  const UpsRecord& record = unit.record;
  const Operation& row = operation(request.kind);
  const auto expect = [&codes](bool violated, R code) {
    if (violated) {
      codes.insert(code);
    }
  };
  expect(request.ref.hardware != record.hardware, R::StaleHardwareGeneration);
  expect(request.authority.epoch != unit.state.epoch, R::StaleEpoch);
  expect(request.authority.incarnation != unit.state.incarnation, R::StaleIncarnation);
  expect(request.ref.revision != record.revision, R::StaleRevision);
  expect(!unit.adapter, R::AdapterUnavailable);
  expect(unit.adapter && (unit.mask & command_kind_bit(request.kind)) == 0, R::CapabilityUnsupported);
  expect(!unit.revalidated, R::StateNotRevalidated);
  expect(record.operating == OperatingState::Unknown, R::OperatingStateUnknown);
  expect(record.operating != OperatingState::Unknown && row.target.has_value() &&
             operating_row(record.operating).count(row.target.value_or(OperatingState::Unknown)) == 0,
         R::IllegalOperatingTransition);
  expect(!lifecycle_lets_control(record.lifecycle), R::LifecycleForbidsControl);
  expect(record.basis == StateBasis::CommandedUnverified, R::StateBasisUnverified);
  expect(!pair_is_consistent(record.lifecycle, record.operating), R::InternalInvariant);
  expect(record.in_flight.has_value(), R::TransitionInProgress);

  if (row.drops) {
    for (const ProtectedLoadObligation& obligation : record.obligations) {
      if (obligation.protection == ProtectionRequirement::Informational ||
          obligation.state != ObligationState::Active) {
        continue;
      }
      if (obligation.expires_at.has_value() && request.now.value() >= obligation.expires_at->value()) {
        codes.insert(R::ObligationExpired);
      } else if (obligation.protection == ProtectionRequirement::MustRemainProtected ||
                 request.authority_ref != obligation.asserted_by) {
        codes.insert(R::ObligationUnreleased);
      }
    }
  }

  const Evidence evidence = evidence_of(unit, request.now);
  expect(evidence == Evidence::Contradictory, R::ContradictoryObservation);
  if (row.drops) {
    expect(evidence == Evidence::Missing, R::ReserveEvidenceMissing);
    expect(evidence == Evidence::Stale, R::ReserveEvidenceStale);
    expect(evidence == Evidence::Future, R::ReserveIndeterminate);
  }
  const TransferStatus transfer =
      evidence == Evidence::Usable ? record.observation->transfer : TransferStatus{};
  expect(row.availability && transfer.bypass_available != Bool3::True, R::BypassNotAvailable);
  expect(row.qualification && transfer.bypass_qualified != Bool3::True, R::BypassNotQualified);
  expect(row.synchronisation && transfer.output_synchronized != Bool3::True, R::OutputNotSynchronized);
  expect(row.transfer && transfer.transfer_ready != Bool3::True, R::TransferNotReady);
  expect(row.battery && transfer.battery_ready != Bool3::True, R::BatteryNotReady);

  // Authority: one scope, one epoch and incarnation, an expiry, an explicit denial.
  const AuthorityGrant* cited = nullptr;
  bool denied = false;
  for (const AuthorityGrant& grant : record.grants) {
    const bool current = grant.epoch == unit.state.epoch && grant.incarnation == unit.state.incarnation;
    const bool lapsed = grant.expires_at.has_value() && request.now.value() >= grant.expires_at->value();
    if (request.authority_ref == grant.ref) {
      cited = &grant;
    }
    if (!grant.allowed && grant.scope == row.scope && current && !lapsed && !grant.revoked_at.has_value()) {
      denied = true;
    }
  }
  expect(denied, R::AuthorityDenied);
  bool granted = false;
  if (cited == nullptr || cited->scope != row.scope) {
    codes.insert(R::AuthorityMissing);
  } else if (cited->revoked_at.has_value()) {
    codes.insert(R::AuthorityRevoked);
  } else if (cited->epoch != unit.state.epoch || cited->incarnation != unit.state.incarnation) {
    codes.insert(R::AuthorityFenced);
  } else if (cited->expires_at.has_value() && request.now.value() >= cited->expires_at->value()) {
    codes.insert(R::AuthorityExpired);
  } else {
    granted = cited->allowed;
  }

  // Reserve: every declared floor counts, and only comparable units decide.
  std::vector<ReserveQuantity> floors;
  if (request.parameters.reserve_requirement.has_value()) {
    floors.push_back(request.parameters.reserve_requirement->minimum);
  }
  if (row.reserve || !floors.empty()) {
    if (granted && cited->reserve_floor.has_value()) {
      floors.push_back(cited->reserve_floor.value());
    }
    if (record.reserve_policy.discharge_floor.has_value()) {
      floors.push_back(record.reserve_policy.discharge_floor.value());
    }
    if (floors.empty()) {
      codes.insert(R::ReserveRequirementMissing);
    } else if (!unit.revalidated || evidence == Evidence::Contradictory) {
      codes.insert(R::ReserveIndeterminate);
    } else if (evidence == Evidence::Missing) {
      codes.insert(R::ReserveEvidenceMissing);
    } else if (record.observation->battery.reserve.state != ReserveState::Known ||
               evidence == Evidence::Future) {
      codes.insert(R::ReserveIndeterminate);
    } else if (evidence == Evidence::Stale) {
      codes.insert(R::ReserveEvidenceStale);
    } else {
      const ReserveObservation& reserve = record.observation->battery.reserve;
      const Magnitude have = magnitude(reserve.quantity);
      bool comparable = quality_rank(reserve.quality) >= quality_rank(record.reserve_policy.minimum_quality);
      bool enough = true;
      for (const ReserveQuantity& floor : floors) {
        comparable = comparable && magnitude(floor).unit_class == have.unit_class;
        enough = enough && magnitude(floor).value <= have.value;
      }
      expect(!comparable, R::ReserveIndeterminate);
      expect(comparable && !enough, R::ReserveInsufficient);
    }
  }
  return codes;
}

/// Compares one report with the document: the whole set, the order, the primary one.
inline void check_report(const EvaluationReport& report, const Codes& expected, const std::string& what) {
  const Codes found = codes_of(report.findings);
  UC_CHECK_MSG(found == expected, what + ": found " + text_of(found) + ", expected " + text_of(expected));
  UC_CHECK_MSG(report.allowed == expected.empty(), what + ": allowed is wrong for " + text_of(expected));
  const RefusalCode lowest = expected.empty() ? RefusalCode::None : *expected.begin();
  UC_CHECK_MSG(report.primary == lowest, what + ": primary " + to_string(report.primary) + ", expected " +
                                             to_string(lowest));
  UC_CHECK_MSG(std::is_sorted(report.findings.begin(), report.findings.end(),
                              [](const EvaluationFinding& left, const EvaluationFinding& right) {
                                return static_cast<int>(left.code) < static_cast<int>(right.code);
                              }),
               what + ": the findings are not ordered by precedence");
  if (!report.findings.empty()) {
    UC_CHECK_MSG(report.primary_detail == report.findings.front().detail && !report.primary_detail.empty(),
                 what + ": the primary detail is not the one of the first finding");
  }
}

/// True when some grant that covers the operation would let the request through.
inline bool some_grant_allows(const Unit& unit, CommandKind kind) {
  std::set<std::string> names = {"probe"};
  for (const ProtectedLoadObligation& obligation : unit.record.obligations) {
    names.insert(obligation.asserted_by.value());
  }
  for (const std::string& name : names) {
    Unit granted = unit;
    granted.bind(grant_of(name, operation(kind).scope));
    ControlCommand request = granted.command(kind);
    request.authority_ref = authority(name);
    if (granted.ask(request).allowed) {
      return true;
    }
  }
  return false;
}

/// Fewer rounds where every step is checked.
#if defined(__SANITIZE_ADDRESS__) || !defined(NDEBUG)
constexpr int kRounds = 1500;
#else
constexpr int kRounds = 20000;
#endif

/// A unit and a request with a random selection of defects.
template <typename Random>
Unit random_unit(Random& random) {
  const auto pick = [&random](std::uint32_t bound) { return static_cast<std::uint32_t>(random() % bound); };
  const auto rarely = [&pick] { return pick(12) == 0; };
  Unit unit;
  UpsRecord& record = unit.record;
  if (rarely()) unit.revalidated = false;
  if (rarely()) unit.mask &= ~(std::uint32_t{1} << pick(20));
  if (rarely()) record.basis = StateBasis::CommandedUnverified;
  if (rarely()) record.in_flight = AttemptId{4};
  if (pick(2) == 0) record.operating = all_operating()[pick(13)];
  if (pick(5) == 0) record.lifecycle = all_lifecycle()[pick(8)];
  const std::uint32_t evidence = pick(16);
  ObservationRecord& observation = record.observation.value();
  observation.observed_at = Tick{evidence == 0 ? 699 : evidence == 1 ? 700 : evidence == 2 ? 1010
                                 : evidence == 3 ? 1011 : 990};
  if (evidence == 4) {
    observation.contradictory = true;
    observation.contradiction_detail = "test";
  }
  for (Bool3* value : {&observation.transfer.bypass_available, &observation.transfer.bypass_qualified,
                       &observation.transfer.output_synchronized, &observation.transfer.transfer_ready,
                       &observation.transfer.battery_ready}) {
    if (rarely()) *value = pick(2) == 0 ? Bool3::Unknown : Bool3::False;
  }
  const std::array<ReserveQuantity, 6> quantities = {
      ReserveQuantity{ReserveUnit::Seconds, 600},       ReserveQuantity{ReserveUnit::Seconds, 599},
      ReserveQuantity{ReserveUnit::WattHours, 2000},    ReserveQuantity{ReserveUnit::KilowattHours, 2},
      ReserveQuantity{ReserveUnit::MilliwattHours, 1999999}, ReserveQuantity{ReserveUnit::BasisPoints, 9000}};
  if (pick(3) == 0) observation.battery.reserve.quantity = quantities[pick(6)];
  if (rarely()) observation.battery.reserve = unknown_reserve(UnknownReason::SensorFault);
  else if (rarely()) observation.battery.reserve.quality = EvidenceQuality::Derived;
  if (pick(3) == 0) record.reserve_policy.discharge_floor = quantities[pick(5)];
  if (rarely()) record.reserve_policy.discharge_floor.reset();
  if (evidence == 5) record.observation.reset();
  for (std::uint32_t index = pick(3); index > 0; --index) {
    ProtectedLoadObligation obligation =
        obligation_of("o-" + std::to_string(index), static_cast<ProtectionRequirement>(1 + pick(3)),
                      pick(2) == 0 ? "asserter-a" : "asserter-b");
    if (pick(3) == 0) obligation.expires_at = Tick{999 + static_cast<std::int64_t>(pick(3))};
    if (pick(3) == 0) {
      obligation = ended(obligation, pick(2) == 0 ? ObligationState::Suspended : ObligationState::Released);
    }
    unit.bind(obligation);
  }
  for (AuthorityGrant& grant : record.grants) {
    switch (pick(16)) {
      case 0: grant.allowed = false; break;
      case 1: grant.expires_at = Tick{1000}; break;
      case 2: grant.expires_at = Tick{1001}; break;
      case 3: grant.expires_at.reset(); break;
      case 4:
        grant.revoked_by = authority("revoker");
        grant.revoked_at = Tick{700};
        break;
      case 5: grant.epoch = ControlEpoch{2}; break;
      case 6: grant.incarnation = Incarnation{4}; break;
      case 7: grant.reserve_floor = quantities[pick(6)]; break;
      default: break;
    }
  }
  if (rarely()) {
    unit.bind(grant_of(pick(2) == 0 ? "a-denial" : "z-denial", static_cast<GrantScope>(1 + pick(8)), false));
  }
  return unit;
}

template <typename Random>
ControlCommand random_request(const Unit& unit, Random& random) {
  const auto pick = [&random](std::uint32_t bound) { return static_cast<std::uint32_t>(random() % bound); };
  const auto rarely = [&pick] { return pick(12) == 0; };
  ControlCommand request = unit.command(operations()[pick(14)].kind);
  if (rarely()) request.authority.epoch = ControlEpoch{2 + 2 * std::uint64_t{pick(2)}};
  if (rarely()) request.authority.incarnation = Incarnation{4 + 2 * std::uint64_t{pick(2)}};
  if (rarely()) request.ref.hardware = HardwareGeneration{1};
  if (rarely()) request.ref.revision = StateRevision{6};
  if (rarely()) request.authority_ref.reset();
  else if (rarely()) request.authority_ref = authority("nobody");
  else if (rarely()) request.authority_ref = unit.record.grants[pick(8)].ref;
  if (rarely()) {
    request.parameters.reserve_requirement =
        ReserveRequirement{ReserveQuantity{pick(2) == 0 ? ReserveUnit::Seconds : ReserveUnit::WattHours, 800}};
  }
  return request;
}

}  // namespace uc_test
