// Readiness and evaluation answer the same question for the same unit at the same instant.

#include <random>
#include <string>
#include <vector>

#include "contract/verdict.hpp"

using namespace ups_control;
using namespace uc_test;

namespace {

bool agrees(const Unit& unit, const std::string& what, std::size_t& failures) {
  const ReadinessReport readiness = unit.readiness();
  const bool as_static = some_grant_allows(unit, CommandKind::EnterStaticBypass);
  const bool as_maintenance = some_grant_allows(unit, CommandKind::EnterMaintenanceBypass);
  const bool as_test = some_grant_allows(unit, CommandKind::StartSelfTest);
  const bool same = readiness.static_bypass_ready == as_static &&
                    readiness.maintenance_bypass_ready == as_maintenance && readiness.test_ready == as_test;
  if (!same && ++failures <= 8) {
    UC_CHECK_MSG(readiness.static_bypass_ready == as_static, what + ": static bypass");
    UC_CHECK_MSG(readiness.maintenance_bypass_ready == as_maintenance, what + ": maintenance bypass");
    UC_CHECK_MSG(readiness.test_ready == as_test, what + ": self test");
  }
  if (!(readiness.static_bypass_ready && readiness.maintenance_bypass_ready && readiness.test_ready)) {
    UC_CHECK_MSG(!readiness.blockers.empty(), what + ": not ready and no reason given");
  }
  return same;
}

}  // namespace

UC_TEST(contract_readiness, every_combination_of_tri_states_agrees) {
  std::size_t failures = 0;
  for (int code = 0; code < 243; ++code) {
    Unit unit;
    TransferStatus& transfer = unit.record.observation->transfer;
    int rest = code;
    for (Bool3* value : {&transfer.bypass_available, &transfer.bypass_qualified, &transfer.output_synchronized,
                         &transfer.transfer_ready, &transfer.battery_ready}) {
      *value = static_cast<Bool3>(rest % 3);
      rest /= 3;
    }
    agrees(unit, "combination " + std::to_string(code), failures);
    for (const CommandKind kind : {CommandKind::EnterStaticBypass, CommandKind::EnterMaintenanceBypass,
                                   CommandKind::LeaveStaticBypass, CommandKind::LeaveMaintenanceBypass}) {
      Unit placed = unit;
      if (operation(kind).target == OperatingState::OnlineNormal) {
        placed.record.operating = OperatingState::MaintenanceBypass;
      }
      const ControlCommand request = placed.command(kind);
      check_report(placed.ask(request), lawful(placed, request), "combination " + std::to_string(code));
    }
  }
  UC_CHECK_EQ(failures, std::size_t{0});
}

UC_TEST(contract_readiness, ready_means_allowed_in_every_pair_of_states) {
  std::size_t failures = 0;
  for (const LifecycleState lifecycle : all_lifecycle()) {
    for (const OperatingState operating : all_operating()) {
      if (!pair_is_consistent(lifecycle, operating)) {
        continue;
      }
      Unit unit;
      unit.record.lifecycle = lifecycle;
      unit.record.operating = operating;
      agrees(unit, std::string(to_string(lifecycle)) + "/" + to_string(operating), failures);
    }
  }
  UC_CHECK_EQ(failures, std::size_t{0});
}

UC_TEST(contract_readiness, an_obligation_that_no_authority_covers_blocks_the_maintenance_bypass) {
  using P = ProtectionRequirement;
  const auto ready_with = [](std::vector<ProtectedLoadObligation> obligations) {
    Unit unit;
    for (const ProtectedLoadObligation& obligation : obligations) {
      unit.bind(obligation);
    }
    std::size_t failures = 0;
    agrees(unit, std::to_string(obligations.size()) + " obligations", failures);
    UC_CHECK_EQ(failures, std::size_t{0});
    return unit.readiness().maintenance_bypass_ready;
  };
  UC_CHECK(!ready_with({obligation_of("o-1", P::MustRemainProtected)}));
  UC_CHECK(!ready_with({obligation_of("o-1", P::MayBeInterruptedWithAuthority, "asserter-a", Tick{1000})}));
  UC_CHECK(ready_with({obligation_of("o-1", P::MayBeInterruptedWithAuthority, "asserter-a", Tick{1001})}));
  UC_CHECK(ready_with({obligation_of("o-1", P::MayBeInterruptedWithAuthority),
                       obligation_of("o-2", P::MayBeInterruptedWithAuthority)}));
  // One request cites one authority, never two.
  UC_CHECK(!ready_with({obligation_of("o-1", P::MayBeInterruptedWithAuthority, "asserter-a"),
                        obligation_of("o-2", P::MayBeInterruptedWithAuthority, "asserter-b")}));
  UC_CHECK(ready_with({obligation_of("o-1", P::Informational)}));
  UC_CHECK(ready_with({ended(obligation_of("o-1", P::MustRemainProtected), ObligationState::Released)}));

  Unit unit;
  unit.bind(obligation_of("o-1", P::MustRemainProtected));
  UC_CHECK(codes_of(unit.readiness().blockers).count(RefusalCode::ObligationUnreleased) != 0);
}

UC_TEST(contract_readiness, a_command_the_bound_adapter_lacks_is_not_ready) {
  for (const CommandKind kind :
       {CommandKind::EnterStaticBypass, CommandKind::EnterMaintenanceBypass, CommandKind::StartSelfTest}) {
    Unit unit;
    unit.mask &= ~command_kind_bit(kind);
    std::size_t failures = 0;
    agrees(unit, std::string("without ") + to_string(kind), failures);
    UC_CHECK_EQ(failures, std::size_t{0});
    UC_CHECK(codes_of(unit.readiness().blockers) == Codes{RefusalCode::CapabilityUnsupported});
  }
}

UC_TEST(contract_readiness, every_reason_is_named_by_its_own_code) {
  Unit unknown;
  unknown.record.operating = OperatingState::Unknown;
  UC_CHECK(codes_of(unknown.readiness().blockers).count(RefusalCode::OperatingStateUnknown) != 0);

  Unit contradictory;
  contradictory.record.observation->contradictory = true;
  contradictory.record.observation->contradiction_detail = "test";
  UC_CHECK(codes_of(contradictory.readiness().blockers).count(RefusalCode::ContradictoryObservation) != 0);

  Unit bypassed;
  bypassed.record.operating = OperatingState::StaticBypass;
  UC_CHECK(codes_of(bypassed.readiness().blockers).count(RefusalCode::IllegalOperatingTransition) != 0);

  UC_CHECK(Unit{}.readiness().blockers.empty());
}

UC_TEST(contract_readiness, authorized_means_that_the_grants_allow_it_whatever_their_names) {
  for (const GrantScope scope : {GrantScope::RechargeEnable, GrantScope::DischargeEnable}) {
    const CommandKind kind =
        scope == GrantScope::RechargeEnable ? CommandKind::EnableRecharge : CommandKind::EnableDischarge;
    const auto authorized = [&](const Unit& unit) {
      const ReadinessReport report = unit.readiness();
      return scope == GrantScope::RechargeEnable ? report.recharge_authorized : report.discharge_authorized;
    };
    UC_CHECK(authorized(Unit{}));
    for (const char* name : {"a-denial", "z-denial"}) {
      Unit unit;
      unit.bind(grant_of(name, scope, false));
      UC_CHECK_MSG(!authorized(unit), std::string(name) + " is ignored by readiness");
      check_report(unit.ask(kind), {RefusalCode::AuthorityDenied}, std::string(name) + " beside a grant");
    }
    Unit none;
    none.grant(scope).epoch = ControlEpoch{2};
    UC_CHECK(!authorized(none));
  }
}

UC_TEST(contract_readiness, random_units_agree) {
  std::mt19937_64 random(2350);
  std::size_t failures = 0;
  for (int round = 0; round < kRounds / 4; ++round) {
    const Unit unit = random_unit(random);
    if (pair_is_consistent(unit.record.lifecycle, unit.record.operating)) {
      agrees(unit, "round " + std::to_string(round), failures);
    }
  }
  UC_CHECK_EQ(failures, std::size_t{0});
}
