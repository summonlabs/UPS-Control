// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Summon Software Labs.

// An independent reference of the whole engine. Everything in the namespace `reference` was
// written from README.md, docs/authority-and-transitions.md, docs/persistence-format.md and the
// public headers, never from src. Small random histories run on both, and after every step the
// answer, the units, the attempts and a handful of evaluations have to agree.

#include <algorithm>
#include <cstdint>
#include <fstream>
#include <map>
#include <memory>
#include <optional>
#include <random>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "contract/scratch.hpp"
#include "fixture.hpp"
#include "test_harness.hpp"
#include "ups_control/engine.hpp"

using namespace ups_control;

namespace {

#if defined(__SANITIZE_ADDRESS__) || !defined(NDEBUG)
constexpr int kShare = 3;
#else
constexpr int kShare = 1;
#endif

namespace reference {

struct Obligation {
  ProtectionRequirement need = ProtectionRequirement::MustRemainProtected;
  std::string asserted_by;
  std::int64_t expires = 0;  // 0: never
  ObligationState state = ObligationState::Active;
  std::uint64_t revision = 1;
};

struct Grant {
  GrantScope scope = GrantScope::BypassTransfer;
  ControlContext under;
  std::int64_t expires = 0;  // 0: never
  bool allowed = true;
  std::int64_t floor = 0;  // seconds, 0: none
  bool revoked = false;
  std::uint64_t revision = 1;
};

struct Seen {
  TelemetryReport report;
  bool contradictory = false;
};

struct Unit {
  std::uint32_t hardware = 1;
  LifecycleState lifecycle = LifecycleState::Standby;
  OperatingState operating = OperatingState::Unknown;
  StateBasis basis = StateBasis::Observed;
  // A command ended without a verified effect; only something newer than it is trusted again.
  bool untrusted = false;
  std::int64_t untrusted_since = 0;
  std::uint64_t revision = 1;
  std::int64_t window = 300;
  std::int64_t skew = 0;
  std::optional<ReserveQuantity> floor;
  EvidenceQuality quality = EvidenceQuality::Estimated;
  std::optional<Seen> seen;
  std::map<std::string, Obligation> obligations;
  std::map<std::string, Grant> grants;
  std::uint64_t in_flight = 0;
};

struct Attempt {
  std::uint64_t id = 0;
  std::string key;
  std::string unit;
  ControlCommand command;
  AttemptPhase phase = AttemptPhase::Planned;
  AckOutcome ack = AckOutcome::None;
  std::int64_t reference = 0;  // the instant an observation has to be newer than
  ObservedOutcome observed = ObservedOutcome::None;
  RefusalCode refusal = RefusalCode::None;
  bool newer = false;  // telemetry newer than the acknowledgement was recorded since the plan
};

struct World {
  ControlContext authority;
  bool revalidated = false;
  bool adapter = true;
  std::uint32_t supported = 0;
  std::uint64_t generation = 0;
  std::map<std::string, Unit> units;
  std::vector<Attempt> attempts;

  Attempt* by_id(std::uint64_t id) {
    for (Attempt& attempt : attempts) {
      if (attempt.id == id) {
        return &attempt;
      }
    }
    return nullptr;
  }
};

// docs, "Operating state": the successor table, copied row by row.
bool edge(OperatingState from, OperatingState to) {
  using O = OperatingState;
  static const std::map<O, std::set<O>> table = {
      {O::Unknown, {}},
      {O::Offline, {O::Standby, O::Isolated, O::Retired}},
      {O::Standby, {O::OnlineNormal, O::Offline, O::Faulted, O::Isolated, O::Retired}},
      {O::OnlineNormal,
       {O::OnlineBattery, O::StaticBypass, O::MaintenanceBypass, O::SelfTest, O::BatteryTest,
        O::Recharge, O::Standby, O::Faulted, O::Isolated}},
      {O::OnlineBattery,
       {O::OnlineNormal, O::Recharge, O::StaticBypass, O::Standby, O::Faulted, O::Isolated}},
      {O::StaticBypass,
       {O::OnlineNormal, O::MaintenanceBypass, O::Standby, O::Faulted, O::Isolated}},
      {O::MaintenanceBypass,
       {O::StaticBypass, O::OnlineNormal, O::Standby, O::Isolated, O::Retired}},
      {O::Recharge, {O::OnlineNormal, O::OnlineBattery, O::Standby, O::Faulted, O::Isolated}},
      {O::SelfTest, {O::OnlineNormal, O::OnlineBattery, O::StaticBypass, O::Faulted}},
      {O::BatteryTest,
       {O::OnlineNormal, O::Recharge, O::OnlineBattery, O::StaticBypass, O::Faulted}},
      {O::Faulted, {O::Isolated, O::Offline, O::Retired}},
      {O::Isolated, {O::Standby, O::Offline, O::Retired}},
      {O::Retired, {}},
  };
  return table.at(from).count(to) != 0;
}

// docs, "Lifecycle": the successor table.
bool edge(LifecycleState from, LifecycleState to) {
  using L = LifecycleState;
  static const std::map<L, std::set<L>> table = {
      {L::Commissioning, {L::Standby, L::InService, L::Decommissioned}},
      {L::Standby, {L::InService, L::Maintenance, L::Faulted, L::Decommissioned}},
      {L::InService,
       {L::Maintenance, L::Degraded, L::Faulted, L::Standby, L::Isolated, L::Decommissioned}},
      {L::Maintenance, {L::InService, L::Standby, L::Isolated, L::Faulted, L::Decommissioned}},
      {L::Degraded, {L::InService, L::Maintenance, L::Faulted, L::Isolated, L::Decommissioned}},
      {L::Faulted, {L::InService, L::Degraded, L::Maintenance, L::Isolated, L::Decommissioned}},
      {L::Isolated, {L::Maintenance, L::Standby, L::Decommissioned}},
      {L::Decommissioned, {}},
  };
  return table.at(from).count(to) != 0;
}

// docs, "Lifecycle and operating state must agree".
bool agree(LifecycleState lifecycle, OperatingState operating) {
  using O = OperatingState;
  switch (lifecycle) {
    case LifecycleState::Commissioning:
      return operating == O::Unknown || operating == O::Offline || operating == O::Standby ||
             operating == O::Isolated;
    case LifecycleState::Isolated:
      return operating == O::Isolated || operating == O::Offline || operating == O::Retired;
    case LifecycleState::Decommissioned:
      return operating == O::Retired || operating == O::Offline;
    default:
      return operating != O::Retired;
  }
}

// docs, "Contradictory observations", rule by rule, and the pair of the two axes.
bool contradicts(const TelemetryReport& report, LifecycleState lifecycle) {
  using O = OperatingState;
  const O state = report.operating;
  const bool fault = report.fault_present == Bool3::True;
  const BatteryActivity activity = report.battery.activity;
  const bool protecting = state == O::OnlineNormal || state == O::OnlineBattery ||
                          state == O::Recharge || state == O::SelfTest || state == O::BatteryTest;
  const ReserveObservation& reserve = report.battery.reserve;
  if (state == O::Unknown) {
    return !agree(lifecycle, state);  // "no rule fires for the unknown operating state"
  }
  return (fault && protecting && state != O::OnlineBattery) || (state == O::Faulted && !fault) ||
         (state == O::OnlineBattery && activity == BatteryActivity::Charging) ||
         (state == O::Recharge && activity == BatteryActivity::Discharging) ||
         (state == O::MaintenanceBypass && report.transfer.bypass_kind == BypassKind::None) ||
         (state == O::OnlineBattery && reserve.state == ReserveState::Known &&
          reserve.quantity.value == 0) ||
         (activity == BatteryActivity::Charging && report.battery.charge_inhibited == Bool3::True) ||
         (activity == BatteryActivity::Discharging &&
          report.battery.discharge_inhibited == Bool3::True) ||
         // "the unit is discharging", like "the unit is recharging", is its operating state.
         ((state == O::OnlineBattery || state == O::BatteryTest) &&
          report.capability.discharge_enabled == Bool3::False) ||
         (state == O::Recharge && report.capability.recharge_enabled == Bool3::False) ||
         !agree(lifecycle, state);
}

// "exactly max_age old is still fresh; ahead of the instant only within the skew".
bool fresh(std::int64_t at, std::int64_t now, std::int64_t window, std::int64_t skew) {
  return at > now ? at - now <= skew : now - at <= window;
}

std::int64_t milliwatt_hours(const ReserveQuantity& quantity) {
  return quantity.value * (quantity.unit == ReserveUnit::KilowattHours ? 1'000'000
                           : quantity.unit == ReserveUnit::WattHours   ? 1000
                                                                       : 1);
}

// Every violation of one request, by its code ("Evaluation precedence").
std::set<RefusalCode> violations(const World& world, const ControlCommand& command) {
  using R = RefusalCode;
  const auto unit_at = world.units.find(command.ref.ups.value());
  if (unit_at == world.units.end()) {
    return {R::UnknownUps};
  }
  const Unit& unit = unit_at->second;
  const std::int64_t now = command.now.value();
  std::set<R> found;
  if (command.ref.hardware.value() != unit.hardware) found.insert(R::StaleHardwareGeneration);
  if (command.authority.epoch != world.authority.epoch) {
    found.insert(R::StaleEpoch);
  } else if (command.authority.incarnation != world.authority.incarnation) {
    found.insert(R::StaleIncarnation);
  }
  if (command.ref.revision.value() != unit.revision) found.insert(R::StaleRevision);
  if (!world.adapter) {
    found.insert(R::AdapterUnavailable);
  } else if ((world.supported >> static_cast<unsigned>(command.kind) & 1u) == 0) {
    found.insert(R::CapabilityUnsupported);
  }
  if (!world.revalidated) found.insert(R::StateNotRevalidated);
  const std::optional<OperatingState> target = canonical_target(command.kind).value();
  if (unit.operating == OperatingState::Unknown) {
    found.insert(R::OperatingStateUnknown);
  } else if (target.has_value() && !edge(unit.operating, *target)) {
    found.insert(R::IllegalOperatingTransition);
  }
  if (unit.lifecycle != LifecycleState::Standby && unit.lifecycle != LifecycleState::InService &&
      unit.lifecycle != LifecycleState::Degraded) {
    found.insert(R::LifecycleForbidsControl);
  }
  if (unit.untrusted) found.insert(R::StateBasisUnverified);

  if (command.kind == CommandKind::EnterMaintenanceBypass ||
      command.kind == CommandKind::IsolateOutput) {
    for (const auto& [name, obligation] : unit.obligations) {
      if (obligation.state != ObligationState::Active ||
          obligation.need == ProtectionRequirement::Informational) {
        continue;
      }
      if (obligation.expires != 0 && now >= obligation.expires) {
        found.insert(R::ObligationExpired);
      } else if (obligation.need == ProtectionRequirement::MustRemainProtected ||
                 !command.authority_ref.has_value() ||
                 command.authority_ref->value() != obligation.asserted_by) {
        found.insert(R::ObligationUnreleased);
      }
    }
  }

  if (unit.seen.has_value() && unit.seen->contradictory) {
    found.insert(R::ContradictoryObservation);
  }
  // Unknown, stale and contradictory inputs satisfy nothing.
  const bool usable = unit.seen.has_value() && !unit.seen->contradictory &&
                      fresh(unit.seen->report.observed_at.value(), now, unit.window, unit.skew);
  const TransferStatus none;
  const TransferStatus& transfer = usable ? unit.seen->report.transfer : none;
  const auto needs = [&found](Bool3 value, R code) {
    if (value != Bool3::True) found.insert(code);
  };
  // A command that drops protection needs evidence as well: nothing missing is permission.
  if (command.kind == CommandKind::EnterMaintenanceBypass ||
      command.kind == CommandKind::IsolateOutput) {
    if (!unit.seen.has_value()) {
      found.insert(R::ReserveEvidenceMissing);
    } else if (!unit.seen->contradictory && !usable) {
      found.insert(R::ReserveEvidenceStale);
    }
  }
  if (command.kind == CommandKind::EnterStaticBypass ||
      command.kind == CommandKind::EnterMaintenanceBypass) {
    needs(transfer.bypass_available, R::BypassNotAvailable);
    needs(transfer.bypass_qualified, R::BypassNotQualified);
  }
  if (command.kind == CommandKind::EnterStaticBypass) {
    needs(transfer.output_synchronized, R::OutputNotSynchronized);
    needs(transfer.battery_ready, R::BatteryNotReady);
  }
  if (command.kind == CommandKind::EnterStaticBypass ||
      command.kind == CommandKind::LeaveStaticBypass ||
      command.kind == CommandKind::LeaveMaintenanceBypass) {
    needs(transfer.transfer_ready, R::TransferNotReady);
  }

  const Grant* grant = nullptr;
  if (command.authority_ref.has_value()) {
    const auto cited = unit.grants.find(command.authority_ref->value());
    if (cited != unit.grants.end()) grant = &cited->second;
  }
  if (grant == nullptr || grant->scope != required_scope(command.kind).value()) {
    found.insert(R::AuthorityMissing);
  } else if (grant->revoked) {
    found.insert(R::AuthorityRevoked);
  } else if (!(grant->under == world.authority)) {
    found.insert(R::AuthorityFenced);
  } else if (grant->expires != 0 && now >= grant->expires) {
    found.insert(R::AuthorityExpired);
  } else if (!grant->allowed) {
    found.insert(R::AuthorityDenied);
  }

  // "An authority explicitly denies it": whichever grant the request cites.
  for (const auto& [name, other] : unit.grants) {
    if (!other.allowed && !other.revoked && other.under == world.authority &&
        (other.expires == 0 || now < other.expires) &&
        other.scope == required_scope(command.kind).value()) {
      found.insert(R::AuthorityDenied);
    }
  }

  if (requires_reserve(command.kind) || command.parameters.reserve_requirement.has_value()) {
    std::vector<ReserveQuantity> floors;
    if (unit.floor.has_value()) floors.push_back(*unit.floor);
    if (command.parameters.reserve_requirement.has_value()) {
      floors.push_back(command.parameters.reserve_requirement->minimum);
    }
    if (grant != nullptr && grant->floor != 0 && grant->allowed && !grant->revoked &&
        grant->under == world.authority && (grant->expires == 0 || now < grant->expires) &&
        grant->scope == required_scope(command.kind).value()) {
      floors.push_back(ReserveQuantity{ReserveUnit::Seconds, grant->floor});
    }
    if (floors.empty()) {
      found.insert(R::ReserveRequirementMissing);
    } else if (!world.revalidated) {
      // Already refused as not revalidated.
    } else if (!unit.seen.has_value()) {
      found.insert(R::ReserveEvidenceMissing);
    } else {
      const ReserveObservation& reserve = unit.seen->report.battery.reserve;
      if (unit.seen->contradictory || reserve.state == ReserveState::Unknown) {
        found.insert(R::ReserveIndeterminate);
      } else if (!usable) {
        found.insert(R::ReserveEvidenceStale);
      } else {
        const auto rank = [](EvidenceQuality quality) { return evidence_quality_rank(quality); };
        for (const ReserveQuantity& floor : floors) {
          const bool time = floor.unit == ReserveUnit::Seconds;
          if (time != (reserve.quantity.unit == ReserveUnit::Seconds) ||
              rank(reserve.quality) < rank(unit.quality)) {
            found.insert(R::ReserveIndeterminate);
          } else if (time ? reserve.quantity.value < floor.value
                          : milliwatt_hours(reserve.quantity) < milliwatt_hours(floor)) {
            found.insert(R::ReserveInsufficient);
          }
        }
        // An assessment has one outcome, and what cannot be compared decides nothing.
        if (found.count(R::ReserveIndeterminate) != 0) found.erase(R::ReserveInsufficient);
      }
    }
  }
  if (unit.in_flight != 0) found.insert(R::TransitionInProgress);
  return found;
}

}  // namespace reference

using reference::Attempt;
using reference::Grant;
using reference::Obligation;
using reference::Seen;
using reference::Unit;
using reference::World;

std::string text_of(RefusalCode code) { return to_string(code); }

std::string text_of(const std::set<RefusalCode>& codes) {
  std::string text = "{";
  for (const RefusalCode code : codes) {
    text += std::string(text.size() > 1 ? " " : "") + to_string(code);
  }
  return text + "}";
}

std::string text_of(const std::set<StatusCode>& codes) {
  std::string text = "{";
  for (const StatusCode code : codes) {
    text += std::string(text.size() > 1 ? " " : "") + to_string(code);
  }
  return text + "}";
}

// The device: it answers what the history says.
class Device final : public UpsAdapter {
 public:
  AckOutcome next = AckOutcome::Accepted;
  std::uint32_t supported = all_command_kinds_mask();
  std::uint64_t issued = 0;

  AdapterCapabilities capabilities() const override {
    AdapterCapabilities result;
    result.id = AdapterId::parse("model-device").value();
    result.supported_commands = supported;
    result.evidence = EvidenceClass::Synthetic;
    return result;
  }
  AdapterIssueResult issue(const AdapterPlan&) override {
    ++issued;
    return AdapterIssueResult{next, "answer"};
  }
};

// One store, one engine, one reference, one history.
class Run {
 public:
  Run(std::uint64_t seed, bool restarts) : random_(seed), restarts_(restarts) {
    device_->supported &= ~(1u << static_cast<unsigned>(CommandKind::DisableRecharge));
    world_.authority = ControlContext{ControlEpoch{5}, Incarnation{2}};
    world_.supported = device_->supported;
    options_.store.path = uc_test::from_utf8(scratch_.file("model.upsstore"));
    options_.store.create_if_missing = true;
    options_.store.created_at = Tick{now_};
    options_.store.epoch = world_.authority.epoch;
    options_.store.incarnation = world_.authority.incarnation;
    options_.adapter = device_;
    open();
    world_.generation = generation();
  }

  // The first difference, or nothing.
  std::string play(int steps) {
    if (chance(80)) {
      // Most histories start with a unit that works.
      calm_ = true;
      revalidate();
      enroll();
      observe();
      for (int grants = 0; grants < 3 && failure_.empty(); ++grants) grant();
      if (chance(50)) bind();
      calm_ = false;
      if (failure_.empty()) compare();
    }
    for (int step = 0; step < steps && failure_.empty(); ++step) {
      now_ += static_cast<std::int64_t>(random_() % 40u);
      one_step();
      if (failure_.empty()) compare();
      for (int question = 0; question < 25 && failure_.empty(); ++question) {
        ask(any_command());
      }
    }
    return failure_.empty() ? std::string() : failure_ + "\n    history:" + story_;
  }

  std::uint64_t accepted = 0;
  std::uint64_t refused = 0;
  std::uint64_t verified = 0;
  std::uint64_t restarted = 0;
  std::set<RefusalCode> primaries;
  std::uint64_t allowed = 0;

 private:
  uc_test::Scratch scratch_;
  std::mt19937_64 random_;
  bool restarts_ = false;
  std::shared_ptr<Device> device_ = std::make_shared<Device>();
  EngineOpenOptions options_;
  std::shared_ptr<UpsControlEngine> engine_;
  World world_;
  std::int64_t now_ = 1000;
  std::uint64_t serial_ = 0;
  std::string story_;
  std::string failure_;
  bool calm_ = false;

  bool chance(unsigned percent) { return random_() % 100u < percent; }
  std::uint64_t pick(std::uint64_t count) { return random_() % count; }

  void tell(const std::string& what) { story_ += "\n      " + std::to_string(now_) + " " + what; }
  void differ(const std::string& what) {
    if (failure_.empty()) failure_ = what;
  }

  void open() {
    const Result<std::shared_ptr<UpsControlEngine>> opened = UpsControlEngine::open(options_);
    if (!opened.ok()) {
      differ("open: " + opened.status().to_string());
      return;
    }
    engine_ = opened.value();
  }

  std::uint64_t generation() {
    if (!engine_) return 0;
    return engine_->info().generation.value();
  }

  ControlContext context(std::set<StatusCode>& wrong) {
    ControlContext cited = world_.authority;
    if (calm_) return cited;
    if (chance(4)) {
      cited.epoch = ControlEpoch{cited.epoch.value() + (chance(50) ? 1u : std::uint64_t(-1))};
      wrong.insert(StatusCode::StaleAuthority);
    } else if (chance(4)) {
      const bool later = chance(50) || cited.incarnation.value() == 1;
      cited.incarnation = Incarnation{cited.incarnation.value() + (later ? 1u : std::uint64_t(-1))};
      wrong.insert(StatusCode::StaleAuthority);
    }
    return cited;
  }

  std::string unit_name() {
    return std::string("ups-") + static_cast<char>('a' + (calm_ ? 0u : chance(75) ? 0u : 1u));
  }

  UpsRef ref(const std::string& name, std::set<StatusCode>& wrong) {
    const auto found = world_.units.find(name);
    UpsRef cited;
    cited.ups = UpsId::parse(name).value();
    if (found == world_.units.end()) {
      wrong.insert(StatusCode::NotFound);
      cited.hardware = HardwareGeneration{1};
      cited.revision = StateRevision{1};
      return cited;
    }
    cited.hardware = HardwareGeneration{found->second.hardware};
    cited.revision = StateRevision{found->second.revision};
    if (calm_) return cited;
    if (chance(4)) {
      cited.hardware = HardwareGeneration{found->second.hardware + 1};
      wrong.insert(StatusCode::StaleAuthority);
      wrong.insert(StatusCode::StaleSourceGeneration);
    }
    if (chance(5)) {
      cited.revision = StateRevision{found->second.revision + 1};
      wrong.insert(StatusCode::StaleSourceGeneration);
    }
    return cited;
  }

  // The engine refuses exactly when the reference does, with one of its reasons.
  bool same(const std::string& what, const Status& got, const std::set<StatusCode>& wrong) {
    tell(what + " -> " + got.to_string());
    if (got.ok() != wrong.empty() || (!got.ok() && wrong.count(got.code()) == 0)) {
      differ(what + ": engine says " + got.to_string() + ", the documents say " +
             (wrong.empty() ? std::string("ok") : text_of(wrong)));
      return false;
    }
    if (got.ok()) ++world_.generation;
    return got.ok();
  }

  void one_step() {
    if (!world_.revalidated && chance(50)) return revalidate();
    if (world_.units.empty() || chance(3)) return enroll();
    if (restarts_ && chance(12)) return restart();
    switch (pick(20)) {
      case 0: case 1: case 2: case 3: case 4: return observe();
      case 5: return adopt_state();
      case 6: return move_lifecycle();
      case 7: return set_policy();
      case 8: return bind();
      case 9: return release();
      case 10: case 11: return grant();
      case 12: return revoke();
      case 13: return chance(30) ? hand_over() : revalidate();
      case 14: return acknowledge();
      case 15: case 16: return finish();
      default: return submit();
    }
  }

  void restart() {
    const Status closed = engine_->close();
    engine_.reset();
    tell("close and open again -> " + closed.to_string());
    open();
    world_.revalidated = false;
    for (auto& [name, unit] : world_.units) {
      unit.basis = StateBasis::Recovered;
    }
    ++restarted;
  }

  void enroll() {
    std::set<StatusCode> wrong;
    RegisterUpsRequest request;
    request.authority = context(wrong);
    request.now = Tick{now_};
    const std::string name = unit_name();
    request.id = UpsId::parse(name).value();
    request.label = "a unit";
    request.hardware = HardwareGeneration{3};
    request.lifecycle = calm_ || chance(70) ? LifecycleState::InService
                                   : static_cast<LifecycleState>(1 + pick(8));
    request.operating = calm_ || chance(70) ? OperatingState::OnlineNormal
                                   : static_cast<OperatingState>(pick(13));
    request.policy.max_evidence_age = TickSpan{100};
    if (world_.units.count(name) != 0) wrong.insert(StatusCode::AlreadyExists);
    if (!reference::agree(request.lifecycle, request.operating)) {
      wrong.insert(StatusCode::Conflict);
    }
    const Result<UpsRecord> got = engine_->register_ups(request);
    if (same("register " + name + " " + to_string(request.lifecycle) + "/" +
                 to_string(request.operating),
             got.status(), wrong)) {
      Unit unit;
      unit.hardware = 3;
      unit.lifecycle = request.lifecycle;
      unit.operating = request.operating;
      unit.window = 100;
      unit.revision = 1;
      unit.basis = got.value().basis;
      world_.units[name] = unit;
    }
  }

  TelemetryReport any_report(const std::string& name) {
    const Unit unit = world_.units.count(name) != 0 ? world_.units[name] : Unit{};
    ++serial_;
    TelemetryReport report = uc_test::healthy_report(
        UpsId::parse(name).value(), HardwareGeneration{unit.hardware}, Tick{now_},
        SourceRevision{serial_}, "ev-" + std::to_string(serial_));
    if (calm_) return report;
    if (chance(30)) {
      const std::int64_t back = static_cast<std::int64_t>(pick(120));
      report.observed_at = Tick{std::max<std::int64_t>(1, now_ - back)};
    }
    report.operating = chance(60) && unit.operating != OperatingState::Unknown
                           ? unit.operating
                           : static_cast<OperatingState>(pick(13));
    // Steer towards the effect of the open command.
    if (unit.in_flight != 0 && chance(70)) {
      const Attempt& open = *world_.by_id(unit.in_flight);
      const std::vector<OperatingState> effects = accepted_effect_states(open.command.kind);
      if (!effects.empty()) report.operating = effects[pick(effects.size())];
    }
    report.fault_present = report.operating == OperatingState::Faulted
                               ? (chance(80) ? Bool3::True : Bool3::False)
                               : (chance(8) ? Bool3::True : Bool3::False);
    const auto tri = [this](Bool3& value) {
      if (chance(10)) value = chance(50) ? Bool3::Unknown : Bool3::False;
    };
    tri(report.transfer.bypass_available);
    tri(report.transfer.bypass_qualified);
    tri(report.transfer.output_synchronized);
    tri(report.transfer.transfer_ready);
    tri(report.transfer.battery_ready);
    tri(report.capability.recharge_enabled);
    tri(report.capability.discharge_enabled);
    if (report.operating == OperatingState::MaintenanceBypass) {
      report.transfer.bypass_kind = chance(85) ? BypassKind::Maintenance : BypassKind::None;
    }
    report.battery.activity = report.operating == OperatingState::OnlineBattery
                                  ? BatteryActivity::Discharging
                              : report.operating == OperatingState::Recharge
                                  ? BatteryActivity::Charging
                                  : BatteryActivity::Idle;
    if (chance(8)) report.battery.activity = static_cast<BatteryActivity>(pick(5));
    if (chance(8)) report.battery.charge_inhibited = Bool3::True;
    if (chance(8)) report.battery.discharge_inhibited = Bool3::True;
    if (chance(10)) {
      report.battery.reserve = unknown_reserve(UnknownReason::SensorFault);
    } else if (chance(15)) {
      report.battery.reserve = known_reserve(
          ReserveQuantity{ReserveUnit::WattHours, static_cast<std::int64_t>(pick(4)) * 500},
          EvidenceQuality::Measured);
    } else if (chance(40)) {
      report.battery.reserve = known_reserve(
          ReserveQuantity{ReserveUnit::Seconds, static_cast<std::int64_t>(pick(4)) * 300},
          static_cast<EvidenceQuality>(1 + pick(3)));
    }
    return report;
  }

  void observe() {
    std::set<StatusCode> wrong;
    const std::string name = unit_name();
    RecordTelemetryRequest request;
    request.authority = context(wrong);
    request.ref = ref(name, wrong);
    request.now = Tick{now_};
    request.report = any_report(name);
    if (request.report.hardware != request.ref.hardware) wrong.insert(StatusCode::Conflict);
    if (const auto known = world_.units.find(name);
        known != world_.units.end() && known->second.seen.has_value() &&
        request.report.observed_at < known->second.seen->report.observed_at) {
      wrong.insert(StatusCode::StaleSourceGeneration);  // reordered telemetry
    }
    const Result<ObservationRecord> got = engine_->record_telemetry(request);
    if (!same("observe " + name + " " + to_string(request.report.operating) + " at " +
                  std::to_string(request.report.observed_at.value()),
              got.status(), wrong)) {
      return;
    }
    Unit& unit = world_.units[name];
    Seen seen;
    seen.report = request.report;
    seen.contradictory = reference::contradicts(request.report, unit.lifecycle);
    if (got.value().contradictory != seen.contradictory) {
      differ("observe: engine says contradictory=" + std::to_string(got.value().contradictory) +
             " (" + got.value().contradiction_detail + ")");
    }
    ++unit.revision;
    unit.seen = seen;
    if (!seen.contradictory) {
      unit.operating = request.report.operating;
      if (!unit.untrusted || request.report.observed_at.value() > unit.untrusted_since) {
        unit.basis = StateBasis::Observed;
        unit.untrusted = false;
      }
    }
    if (unit.in_flight != 0) {
      Attempt& open = *world_.by_id(unit.in_flight);
      if (request.report.observed_at.value() > open.reference) {
        open.newer = true;
        open.phase = AttemptPhase::Observed;
        open.observed = outcome(open, unit);
      }
    }
  }

  static ObservedOutcome outcome(const Attempt& attempt, const Unit& unit) {
    if (unit.seen->contradictory) return ObservedOutcome::Contradictory;
    const CommandKind kind = attempt.command.kind;
    if (command_family(kind) == CommandFamily::Capability) {
      if (kind == CommandKind::ClearFaults) {
        const Bool3 fault = unit.seen->report.fault_present;
        return fault == Bool3::Unknown ? ObservedOutcome::Unavailable
               : fault == Bool3::False ? ObservedOutcome::MatchesTarget
                                       : ObservedOutcome::DifferentState;
      }
      const CapabilityObservation& capability = unit.seen->report.capability;
      const Bool3 value =
          kind == CommandKind::EnableRecharge || kind == CommandKind::DisableRecharge
              ? capability.recharge_enabled
              : capability.discharge_enabled;
      if (value == Bool3::Unknown) return ObservedOutcome::Unavailable;
      const bool enables =
          kind == CommandKind::EnableRecharge || kind == CommandKind::EnableDischarge;
      return (value == Bool3::True) == enables ? ObservedOutcome::MatchesTarget
                                               : ObservedOutcome::DifferentState;
    }
    const OperatingState state = unit.seen->report.operating;
    if (state == OperatingState::Unknown) return ObservedOutcome::Unavailable;
    const std::vector<OperatingState> effects = accepted_effect_states(kind);
    return std::find(effects.begin(), effects.end(), state) != effects.end()
               ? ObservedOutcome::MatchesTarget
               : ObservedOutcome::DifferentState;
  }

  void adopt_state() {
    std::set<StatusCode> wrong;
    const std::string name = unit_name();
    AdoptOperatingStateRequest request;
    request.authority = context(wrong);
    request.ref = ref(name, wrong);
    request.now = Tick{now_};
    request.operating = static_cast<OperatingState>(1 + pick(12));
    request.reason = "after service";
    const auto found = world_.units.find(name);
    if (found != world_.units.end() &&
        !reference::agree(found->second.lifecycle, request.operating)) {
      wrong.insert(StatusCode::Conflict);
    }
    const Result<UpsRecord> got = engine_->adopt_operating_state(request);
    if (same("adopt " + name + " " + to_string(request.operating), got.status(), wrong)) {
      Unit& unit = world_.units[name];
      ++unit.revision;
      unit.operating = request.operating;
      unit.basis = StateBasis::Observed;
      unit.untrusted = false;
    }
  }

  void move_lifecycle() {
    std::set<StatusCode> wrong;
    const std::string name = unit_name();
    SetLifecycleRequest request;
    request.authority = context(wrong);
    request.ref = ref(name, wrong);
    request.now = Tick{now_};
    request.lifecycle = chance(50) ? LifecycleState::InService
                                   : static_cast<LifecycleState>(1 + pick(8));
    request.reason = "moved";
    const auto found = world_.units.find(name);
    if (found != world_.units.end()) {
      if (!reference::edge(found->second.lifecycle, request.lifecycle)) {
        wrong.insert(StatusCode::IllegalTransition);
      }
      if (found->second.lifecycle == request.lifecycle) wrong.insert(StatusCode::Conflict);
      if (!reference::agree(request.lifecycle, found->second.operating)) {
        wrong.insert(StatusCode::Conflict);
      }
    }
    const Result<UpsRecord> got = engine_->set_lifecycle(request);
    if (same("lifecycle " + name + " " + to_string(request.lifecycle), got.status(), wrong)) {
      Unit& unit = world_.units[name];
      ++unit.revision;
      unit.lifecycle = request.lifecycle;
    }
  }

  void set_policy() {
    std::set<StatusCode> wrong;
    const std::string name = unit_name();
    SetReservePolicyRequest request;
    request.authority = context(wrong);
    request.ref = ref(name, wrong);
    request.now = Tick{now_};
    request.policy.max_evidence_age = TickSpan{static_cast<std::int64_t>(20 + pick(100))};
    request.policy.max_future_skew = TickSpan{static_cast<std::int64_t>(pick(3))};
    request.policy.minimum_quality = static_cast<EvidenceQuality>(1 + pick(3));
    if (chance(80)) {
      request.policy.discharge_floor =
          chance(75) ? ReserveQuantity{ReserveUnit::Seconds, 600}
                     : ReserveQuantity{ReserveUnit::KilowattHours, 1};
    }
    const Result<UpsRecord> got = engine_->set_reserve_policy(request);
    if (same("policy " + name, got.status(), wrong)) {
      Unit& unit = world_.units[name];
      ++unit.revision;
      unit.window = request.policy.max_evidence_age.value();
      unit.skew = request.policy.max_future_skew.value();
      unit.quality = request.policy.minimum_quality;
      unit.floor = request.policy.discharge_floor;
    }
  }

  void bind() {
    std::set<StatusCode> wrong;
    const std::string name = unit_name();
    const std::string which = "load-" + std::to_string(pick(3));
    BindObligationRequest request;
    request.authority = context(wrong);
    request.ref = ref(name, wrong);
    request.now = Tick{now_};
    ProtectedLoadObligation& wanted = request.obligation;
    wanted.ref = ObligationRef::parse(which).value();
    wanted.load = LoadId::parse("rack").value();
    wanted.protection = static_cast<ProtectionRequirement>(1 + pick(3));
    // The very name of a grant, so that a citation can cover the binding.
    wanted.asserted_by = AuthorityRef::parse("grant-" + std::to_string(pick(3))).value();
    wanted.asserted_at = Tick{now_};
    if (chance(50)) wanted.expires_at = Tick{now_ + 1 + static_cast<std::int64_t>(pick(80))};
    const auto found = world_.units.find(name);
    std::uint64_t revision = 1;
    if (found != world_.units.end() && found->second.obligations.count(which) != 0) {
      const Obligation& old = found->second.obligations[which];
      revision = old.revision + 1;
      if (old.state == ObligationState::Released) wrong.insert(StatusCode::AlreadyExists);
      // Another requirement is another obligation, not a re-assertion.
      if (old.need != wanted.protection) {
        wrong.insert(StatusCode::Conflict);
      }
    }
    const Result<ProtectedLoadObligation> got = engine_->bind_obligation(request);
    if (same("bind " + name + " " + which, got.status(), wrong)) {
      Unit& unit = world_.units[name];
      ++unit.revision;
      Obligation& kept = unit.obligations[which];
      kept.need = wanted.protection;
      kept.asserted_by = wanted.asserted_by.value();
      kept.expires = wanted.expires_at.has_value() ? wanted.expires_at->value() : 0;
      kept.state = ObligationState::Active;
      kept.revision = revision;
    }
  }

  void release() {
    std::set<StatusCode> wrong;
    const std::string name = unit_name();
    const std::string which = "load-" + std::to_string(pick(3));
    ReleaseObligationRequest request;
    request.authority = context(wrong);
    request.ref = ref(name, wrong);
    request.now = Tick{now_};
    request.obligation = ObligationRef::parse(which).value();
    request.obligation_revision = ObligationRevision{1};
    request.release_authority = AuthorityRef::parse("facility").value();
    request.reason = "agreed";
    request.outcome = chance(50) ? ObligationState::Released : ObligationState::Suspended;
    if (chance(5)) {
      request.outcome = ObligationState::Active;
      wrong.insert(StatusCode::InvalidArgument);
    }
    const auto found = world_.units.find(name);
    if (found != world_.units.end()) {
      const auto old = found->second.obligations.find(which);
      if (old == found->second.obligations.end()) {
        wrong.insert(StatusCode::NotFound);
      } else {
        request.obligation_revision = ObligationRevision{old->second.revision};
        if (chance(8)) {
          request.obligation_revision = ObligationRevision{old->second.revision + 1};
          wrong.insert(StatusCode::StaleSourceGeneration);
        }
        if (old->second.state == ObligationState::Released) wrong.insert(StatusCode::Conflict);
        if (old->second.state == ObligationState::Suspended &&
            request.outcome == ObligationState::Suspended) {
          return;  // the documents do not say what suspending twice means
        }
      }
    }
    const Result<ProtectedLoadObligation> got = engine_->release_obligation(request);
    if (same("release " + name + " " + which + " as " + to_string(request.outcome), got.status(),
             wrong)) {
      Unit& unit = world_.units[name];
      ++unit.revision;
      ++unit.obligations[which].revision;
      unit.obligations[which].state = request.outcome;
    }
  }

  void grant() {
    std::set<StatusCode> wrong;
    const std::string name = unit_name();
    const std::string which =
        "grant-" + std::to_string(calm_ ? world_.units[name].grants.size() : pick(3));
    IssueGrantRequest request;
    request.authority = context(wrong);
    request.ref = ref(name, wrong);
    request.now = Tick{now_};
    AuthorityGrant& wanted = request.grant;
    wanted.ref = AuthorityRef::parse(which).value();
    wanted.scope = static_cast<GrantScope>(1 + pick(7));
    wanted.granted_by = AuthorityRef::parse("facility").value();
    wanted.issued_at = Tick{now_};
    wanted.allowed = !chance(10);
    if (chance(40)) wanted.expires_at = Tick{now_ + 1 + static_cast<std::int64_t>(pick(100))};
    if (wanted.scope == GrantScope::DischargeEnable && chance(40)) {
      wanted.reserve_floor = ReserveQuantity{ReserveUnit::Seconds, 700};
    }
    const auto found = world_.units.find(name);
    std::uint64_t revision = 1;
    if (found != world_.units.end() && found->second.grants.count(which) != 0) {
      const Grant& old = found->second.grants[which];
      revision = old.revision + 1;
      // "Any handoff fences every grant issued before it; the grants must be re-issued."
      const bool live = !old.revoked && old.under == world_.authority &&
                        (old.expires == 0 || now_ < old.expires);
      if (live) wrong.insert(StatusCode::AlreadyExists);
    }
    const Result<AuthorityGrant> got = engine_->issue_grant(request);
    if (same("grant " + name + " " + which + " " + to_string(wanted.scope), got.status(), wrong)) {
      Unit& unit = world_.units[name];
      ++unit.revision;
      Grant& kept = unit.grants[which];
      kept.scope = wanted.scope;
      kept.under = world_.authority;
      kept.expires = wanted.expires_at.has_value() ? wanted.expires_at->value() : 0;
      kept.allowed = wanted.allowed;
      kept.floor = wanted.reserve_floor.has_value() ? wanted.reserve_floor->value : 0;
      kept.revoked = false;
      kept.revision = revision;
    }
  }

  void revoke() {
    std::set<StatusCode> wrong;
    const std::string name = unit_name();
    const std::string which = "grant-" + std::to_string(pick(3));
    RevokeGrantRequest request;
    request.authority = context(wrong);
    request.ref = ref(name, wrong);
    request.now = Tick{now_};
    request.grant = AuthorityRef::parse(which).value();
    request.revocation_authority = AuthorityRef::parse("facility").value();
    request.reason = "over";
    const auto found = world_.units.find(name);
    if (found != world_.units.end()) {
      const auto old = found->second.grants.find(which);
      if (old == found->second.grants.end()) {
        wrong.insert(StatusCode::NotFound);
      } else if (old->second.revoked) {
        wrong.insert(StatusCode::Conflict);
      }
    }
    const Result<AuthorityGrant> got = engine_->revoke_grant(request);
    if (same("revoke " + name + " " + which, got.status(), wrong)) {
      Unit& unit = world_.units[name];
      ++unit.revision;
      ++unit.grants[which].revision;
      unit.grants[which].revoked = true;
    }
  }

  void hand_over() {
    std::set<StatusCode> wrong;
    AdoptAuthorityRequest request;
    request.authority = context(wrong);
    request.now = Tick{now_};
    request.epoch = ControlEpoch{world_.authority.epoch.value() + pick(3) - 1};
    request.incarnation = Incarnation{1 + pick(4)};
    const bool forward = request.epoch > world_.authority.epoch ||
                         (request.epoch == world_.authority.epoch &&
                          request.incarnation > world_.authority.incarnation);
    if (!forward) wrong.insert(StatusCode::StaleAuthority);
    const Result<ControlContext> got = engine_->adopt_authority(request);
    if (same("hand over to " + std::to_string(request.epoch.value()) + "/" +
                 std::to_string(request.incarnation.value()),
             got.status(), wrong)) {
      world_.authority = ControlContext{request.epoch, request.incarnation};
    }
  }

  void revalidate() {
    std::set<StatusCode> wrong;
    RevalidateRequest request;
    request.authority = context(wrong);
    request.now = Tick{now_};
    const Result<RevalidationReport> got = engine_->revalidate(request);
    if (same("revalidate", got.status(), wrong)) world_.revalidated = true;
  }

  // Mostly a command that can go through, sometimes anything.
  ControlCommand any_command() {
    ControlCommand command;
    std::set<StatusCode> ignored;
    command.authority = context(ignored);
    const std::string name = unit_name();
    command.ref = ref(name, ignored);
    command.now = Tick{now_ + (chance(20) ? static_cast<std::int64_t>(pick(150)) : 0)};
    command.key = IdempotencyKey::parse("key-" + std::to_string(++serial_)).value();
    command.kind = static_cast<CommandKind>(1 + pick(14));
    const auto found = world_.units.find(name);
    if (found != world_.units.end() && !found->second.grants.empty() && chance(85)) {
      auto grant = found->second.grants.begin();
      std::advance(grant, static_cast<std::ptrdiff_t>(pick(found->second.grants.size())));
      command.authority_ref = AuthorityRef::parse(grant->first).value();
      // A kind this grant is for.
      for (int look = 0; look < 40 && chance(97); ++look) {
        const auto kind = static_cast<CommandKind>(1 + pick(14));
        const std::optional<OperatingState> target = canonical_target(kind).value();
        if (required_scope(kind).value() == grant->second.scope &&
            (look > 20 || !target.has_value() ||
             reference::edge(found->second.operating, *target))) {
          command.kind = kind;
          break;
        }
      }
    } else if (chance(50)) {
      command.authority_ref = AuthorityRef::parse("nobody").value();
    }
    if (chance(20)) {
      command.parameters.reserve_requirement = ReserveRequirement{
          ReserveQuantity{ReserveUnit::Seconds, static_cast<std::int64_t>(1 + pick(3)) * 300}};
    }
    if (chance(15)) command.parameters.verification_dwell = TickSpan{5};
    return command;
  }

  std::string text_of_command(const ControlCommand& command) {
    return std::string(to_string(command.kind)) + " on " + command.ref.ups.value() + " citing " +
           (command.authority_ref.has_value() ? command.authority_ref->value() : "nothing") +
           " at " + std::to_string(command.now.value());
  }

  void judge(const ControlCommand& command, RefusalCode primary, const std::string& what) {
    const std::set<RefusalCode> wanted = reference::violations(world_, command);
    const RefusalCode first = wanted.empty() ? RefusalCode::None : *wanted.begin();
    if (primary != first) {
      differ(what + " " + text_of_command(command) + ": engine says " + text_of(primary) +
             ", the documents say " + text_of(first) + " of " + text_of(wanted));
    }
  }

  void ask(const ControlCommand& command) {
    const Result<TransitionEvaluation> got = engine_->evaluate(command);
    if (!got.ok()) {
      if (world_.units.count(command.ref.ups.value()) == 0 &&
          got.status().code() == StatusCode::NotFound) {
        return;
      }
      return differ("evaluate " + text_of_command(command) + ": " + got.status().to_string());
    }
    const EvaluationReport& report = got.value().report;
    judge(command, report.primary, "evaluate");
    primaries.insert(report.primary);
    if (report.allowed) ++allowed;
    if (report.allowed != report.findings.empty() ||
        report.allowed != (report.primary == RefusalCode::None)) {
      differ("evaluate " + text_of_command(command) + ": allowed beside a finding");
    }
    std::set<RefusalCode> found;
    for (const EvaluationFinding& finding : report.findings) found.insert(finding.code);
    const std::set<RefusalCode> wanted = reference::violations(world_, command);
    for (const RefusalCode code : wanted) {
      if (found.count(code) == 0) {
        differ("evaluate " + text_of_command(command) + ": the finding " + text_of(code) +
               " is missing in " + text_of(found));
      }
    }
  }

  void submit() {
    const ControlCommand command = any_command();
    // Sometimes the same intent once more, or its key with another intent.
    if (!world_.attempts.empty() && chance(15)) {
      const Attempt& old = world_.attempts[pick(world_.attempts.size())];
      ControlCommand again = old.command;
      again.now = Tick{now_};
      again.authority = world_.authority;
      const bool other = chance(40);
      if (other) again.parameters.verification_dwell = TickSpan{77};
      const Result<AttemptRecord> got = engine_->submit(again);
      tell("submit " + old.key + " again" + (other ? " with another intent" : "") + " -> " +
           got.status().to_string());
      if (other ? got.status().code() != StatusCode::IdempotencyConflict
                : !got.ok() || got.value().id.value() != old.id || got.value().phase != old.phase) {
        differ("a repeated key was answered with " + got.status().to_string());
      }
      return;
    }
    now_ = command.now.value();  // the store never takes an earlier instant than its last one
    const std::set<RefusalCode> wanted = reference::violations(world_, command);
    device_->next = chance(60) ? AckOutcome::Accepted : static_cast<AckOutcome>(1 + pick(4));
    const std::uint64_t before = device_->issued;
    const Result<AttemptRecord> got = engine_->submit(command);
    tell("submit " + text_of_command(command) + " (" + command.key.value() + ") -> " +
         (got.ok() ? std::string(to_string(got.value().phase)) + " " +
                         (got.value().refusal.has_value() ? to_string(got.value().refusal->code)
                                                          : "")
                   : got.status().to_string()));
    if (world_.units.count(command.ref.ups.value()) == 0) {
      if (got.status().code() != StatusCode::NotFound) {
        differ("submit for an unknown unit: " + got.status().to_string());
      }
      return;
    }
    if (!got.ok()) return differ("submit: " + got.status().to_string());
    Attempt attempt;
    attempt.id = got.value().id.value();
    attempt.key = command.key.value();
    attempt.unit = command.ref.ups.value();
    attempt.command = command;
    ++world_.generation;
    if (!wanted.empty()) {
      attempt.phase = AttemptPhase::Refused;
      attempt.refusal = *wanted.begin();
      ++refused;
      if (device_->issued != before) differ("a refused command reached the device");
      if (got.value().refusal.has_value()) {
        judge(command, got.value().refusal->code, "submit");
      }
    } else {
      ++accepted;
      ++world_.generation;
      if (device_->issued != before + 1) differ("an allowed command did not reach the device once");
      attempt.ack = device_->next;
      attempt.reference = command.now.value();
      Unit& unit = world_.units[attempt.unit];
      switch (device_->next) {
        case AckOutcome::Accepted: attempt.phase = AttemptPhase::Acknowledged; break;
        case AckOutcome::Unsupported: attempt.phase = AttemptPhase::Unsupported; break;
        case AckOutcome::NoResponse: attempt.phase = AttemptPhase::Issued; break;
        default:
          attempt.phase = AttemptPhase::Failed;
          distrust(unit, now_);
          break;
      }
      if (!is_terminal(attempt.phase)) unit.in_flight = attempt.id;
    }
    world_.attempts.push_back(attempt);
  }

  // The state rests on a command whose effect nobody verified. A basis that was only read back
  // stays reported as recovered; the refusal is the same.
  static void distrust(Unit& unit, std::int64_t since) {
    unit.untrusted = true;
    unit.untrusted_since = since;
    if (unit.basis != StateBasis::Recovered) unit.basis = StateBasis::CommandedUnverified;
  }

  // The attempt a stage is asked for: mostly the open one, sometimes any, sometimes none.
  std::uint64_t some_attempt() {
    std::vector<std::uint64_t> open;
    for (const auto& [name, unit] : world_.units) {
      if (unit.in_flight != 0) open.push_back(unit.in_flight);
    }
    if (!open.empty() && chance(85)) return open[pick(open.size())];
    if (!world_.attempts.empty() && chance(80)) {
      return world_.attempts[pick(world_.attempts.size())].id;
    }
    return 999;
  }

  void judge_attempt(std::uint64_t id, std::set<StatusCode>& wrong) {
    const Attempt* attempt = world_.by_id(id);
    if (attempt == nullptr) {
      wrong.insert(StatusCode::AttemptNotFound);
    } else if (is_terminal(attempt->phase)) {
      wrong.insert(StatusCode::AttemptStateConflict);
    }
  }

  void acknowledge() {
    std::set<StatusCode> wrong;
    AcknowledgeRequest request;
    request.authority = context(wrong);
    request.now = Tick{now_};
    const std::uint64_t id = some_attempt();
    request.attempt = AttemptId{id};
    request.outcome = static_cast<AckOutcome>(1 + pick(4));
    request.adapter_detail = "late";
    judge_attempt(id, wrong);
    Attempt* attempt = world_.by_id(id);
    // Only an issued attempt still waits for its acknowledgement.
    if (attempt != nullptr && attempt->phase == AttemptPhase::Acknowledged) return;
    if (attempt != nullptr && attempt->phase != AttemptPhase::Issued) {
      wrong.insert(StatusCode::AttemptStateConflict);
    }
    const Result<AttemptRecord> got = engine_->acknowledge(request);
    if (!same("acknowledge " + std::to_string(id) + " " + to_string(request.outcome), got.status(),
              wrong)) {
      return;
    }
    attempt->ack = request.outcome;
    Unit& unit = world_.units[attempt->unit];
    switch (request.outcome) {
      case AckOutcome::Accepted:
        attempt->phase = AttemptPhase::Acknowledged;
        attempt->reference = now_;
        break;
      case AckOutcome::Unsupported: attempt->phase = AttemptPhase::Unsupported; break;
      case AckOutcome::NoResponse: break;
      default:
        attempt->phase = AttemptPhase::Failed;
        distrust(unit, now_);
        break;
    }
    if (is_terminal(attempt->phase)) unit.in_flight = 0;
  }

  void finish() {
    if (chance(20)) return abandon();
    std::set<StatusCode> wrong;
    VerifyRequest request;
    request.authority = context(wrong);
    request.now = Tick{now_};
    const std::uint64_t id = some_attempt();
    request.attempt = AttemptId{id};
    judge_attempt(id, wrong);
    if (!world_.revalidated) wrong.insert(StatusCode::NotRevalidated);
    if (const Attempt* open = world_.by_id(id);
        open != nullptr && open->phase == AttemptPhase::Issued) {
      wrong.insert(StatusCode::AttemptStateConflict);  // nothing newer has been recorded yet
    } else if (open != nullptr && !world_.units[open->unit].seen.has_value()) {
      wrong.insert(StatusCode::EvidenceMissing);
    }
    const Result<AttemptRecord> got = engine_->verify(request);
    if (!same("verify " + std::to_string(id), got.status(), wrong)) return;
    Attempt& attempt = *world_.by_id(id);
    Unit& unit = world_.units[attempt.unit];
    const FreshnessPolicy window = default_verification_freshness();
    // Observed: telemetry newer than the acknowledgement has been recorded since the plan.
    const bool usable =
        attempt.newer &&
        reference::fresh(unit.seen->report.observed_at.value(), now_, window.max_age.value(),
                         window.max_future_skew.value());
    const bool held = unit.seen->report.observed_at.value() >=
                      attempt.reference + attempt.command.parameters.verification_dwell.value();
    const ObservedOutcome shown = outcome(attempt, unit);
    const bool effect = usable && held && shown == ObservedOutcome::MatchesTarget;
    const bool contradicted = usable && (shown == ObservedOutcome::Contradictory ||
                                         (held && shown == ObservedOutcome::DifferentState));
    if ((got.value().phase == AttemptPhase::Verified) != effect) {
      return differ("verify " + std::to_string(id) + ": engine says " +
                    to_string(got.value().phase) + "/" + to_string(got.value().verification) +
                    " (" + got.value().verification_detail + "), the documents say " +
                    (effect ? "verified" : "not verified"));
    }
    if (effect) {
      ++verified;
      attempt.phase = AttemptPhase::Verified;
      unit.in_flight = 0;
      // A state adopted after that observation is not taken back by it.
      if (unit.operating == unit.seen->report.operating) {
        unit.basis = StateBasis::Verified;
        unit.untrusted = false;
      }
    } else if (contradicted) {
      // "The observation shows a concrete state that the command cannot produce."
      attempt.phase = AttemptPhase::Failed;
      unit.in_flight = 0;
      distrust(unit, attempt.reference);
    } else {
      // Looked at and not decided: the attempt stays open.
      attempt.phase = AttemptPhase::Observed;
    }
  }

  void abandon() {
    std::set<StatusCode> wrong;
    AbandonRequest request;
    request.authority = context(wrong);
    request.now = Tick{now_};
    const std::uint64_t id = some_attempt();
    request.attempt = AttemptId{id};
    request.reason = "given up";
    judge_attempt(id, wrong);
    const Result<AttemptRecord> got = engine_->abandon(request);
    if (!same("abandon " + std::to_string(id), got.status(), wrong)) return;
    Attempt& attempt = *world_.by_id(id);
    attempt.phase = AttemptPhase::Failed;
    Unit& unit = world_.units[attempt.unit];
    unit.in_flight = 0;
    distrust(unit, attempt.reference);
  }

  // Everything both sides know.
  void compare() {
    if (generation() != world_.generation) {
      return differ("the store is at generation " + std::to_string(generation()) +
                    ", every durable step counted gives " + std::to_string(world_.generation));
    }
    const Result<std::vector<UpsRecord>> units = engine_->units();
    if (!units.ok()) return differ("units: " + units.status().to_string());
    if (units.value().size() != world_.units.size()) return differ("another number of units");
    for (const UpsRecord& got : units.value()) {
      const auto found = world_.units.find(got.id.value());
      if (found == world_.units.end()) return differ("a unit nobody registered");
      compare(got, found->second);
    }
    for (const Attempt& attempt : world_.attempts) {
      const Result<AttemptRecord> got = engine_->attempt(AttemptId{attempt.id});
      if (!got.ok()) return differ("attempt: " + got.status().to_string());
      const std::string name = "attempt " + std::to_string(attempt.id) + " ";
      if (got.value().phase != attempt.phase) {
        differ(name + "is " + to_string(got.value().phase) + ", the documents say " +
               to_string(attempt.phase));
      }
      if (got.value().ack != attempt.ack) {
        differ(name + "was answered " + to_string(got.value().ack) + ", the device said " +
               to_string(attempt.ack));
      }
      if (!is_terminal(attempt.phase) && got.value().observed != attempt.observed) {
        differ(name + "observed " + to_string(got.value().observed) + ", the documents say " +
               to_string(attempt.observed));
      }
      const RefusalCode refusal =
          got.value().refusal.has_value() ? got.value().refusal->code : RefusalCode::None;
      if (refusal != attempt.refusal) {
        differ(name + "carries the refusal " + to_string(refusal));
      }
    }
  }

  void compare(const UpsRecord& got, const Unit& unit) {
    const auto check = [&](const std::string& what, const std::string& engine,
                           const std::string& documents) {
      if (engine != documents) {
        differ(got.id.value() + ": " + what + " is " + engine + ", the documents say " + documents);
      }
    };
    check("lifecycle", to_string(got.lifecycle), to_string(unit.lifecycle));
    check("operating state", to_string(got.operating), to_string(unit.operating));
    check("basis", to_string(got.basis), to_string(unit.basis));
    check("revision", std::to_string(got.revision.value()), std::to_string(unit.revision));
    check("gate", std::to_string(got.in_flight.has_value() ? got.in_flight->value() : 0),
          std::to_string(unit.in_flight));
    check("observation", got.observation.has_value() ? got.observation->evidence.value() : "none",
          unit.seen.has_value() ? unit.seen->report.evidence.value() : "none");
    std::string engine;
    std::string documents;
    for (const ProtectedLoadObligation& one : got.obligations) {
      engine += one.ref.value() + ":" + to_string(one.state) + ":" +
                std::to_string(one.revision.value()) + " ";
    }
    for (const auto& [name, one] : unit.obligations) {
      documents += name + ":" + to_string(one.state) + ":" + std::to_string(one.revision) + " ";
    }
    check("obligations", engine, documents);
    engine.clear();
    documents.clear();
    for (const AuthorityGrant& one : got.grants) {
      engine += one.ref.value() + ":" + to_string(one.scope) + ":" +
                std::to_string(one.epoch.value()) + "/" + std::to_string(one.incarnation.value()) +
                (one.revoked_at.has_value() ? ":revoked:" : ":") +
                std::to_string(one.revision.value()) + " ";
    }
    for (const auto& [name, one] : unit.grants) {
      documents += name + ":" + to_string(one.scope) + ":" +
                   std::to_string(one.under.epoch.value()) + "/" +
                   std::to_string(one.under.incarnation.value()) +
                   (one.revoked ? ":revoked:" : ":") + std::to_string(one.revision) + " ";
    }
    check("grants", engine, documents);
  }
};

struct Totals {
  std::uint64_t accepted = 0;
  std::uint64_t refused = 0;
  std::uint64_t verified = 0;
  std::uint64_t restarted = 0;
  std::uint64_t allowed = 0;
  std::set<RefusalCode> primaries;
};

Totals histories(std::uint64_t first, int count, int steps, bool restarts) {
  Totals totals;
  std::map<std::string, int> kinds;
  for (int index = 0; index < count; ++index) {
    const std::uint64_t seed = first + static_cast<std::uint64_t>(index);
    Run run(seed, restarts);
    const std::string difference = run.play(steps);
    if (!difference.empty()) {
      // One example of every kind of difference is enough to read.
      const std::string kind = difference.substr(0, difference.find('\n'));
      if (++kinds[kind.substr(0, 60)] == 1) {
        UC_CHECK_MSG(false, "seed " + std::to_string(seed) + ": " + difference);
      }
    }
    totals.accepted += run.accepted;
    totals.refused += run.refused;
    totals.verified += run.verified;
    totals.restarted += run.restarted;
    totals.allowed += run.allowed;
    totals.primaries.insert(run.primaries.begin(), run.primaries.end());
  }
  return totals;
}

// How many histories: the usual number, or the one in a file deep.txt of the working folder.
int deep(int usual) {
  std::ifstream file("deep.txt");
  int count = usual;
  file >> count;
  return count;
}

}  // namespace

UC_TEST(contract_model, short_histories_agree_with_the_documents) {
  const int count = deep(24 / kShare);
  const Totals totals = histories(1, count, 14, false);
  if constexpr (kShare == 1) {
    UC_CHECK(totals.accepted > 0);
    UC_CHECK(totals.refused > 0);
    UC_CHECK(totals.allowed > 0);
  }
}

UC_TEST(contract_model, histories_with_restarts_agree_with_the_documents) {
  const int count = deep(8 / kShare);
  const Totals totals = histories(100000, count, 30, true);
  if constexpr (kShare == 1) {
    UC_CHECK(totals.restarted > 0);
  }
}
