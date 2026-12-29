// Authority: scope, epoch, incarnation, expiry, denial, and the floor a grant is bound to.

#include <string>
#include <vector>

#include "contract/verdict.hpp"

using namespace ups_control;
using namespace uc_test;

namespace {

/// A unit in a state from which the operation has an edge.
Unit placed_for(const Operation& row) {
  Unit unit;
  if (row.target == OperatingState::OnlineNormal) {
    unit.record.operating = row.kind == CommandKind::AbortTest ? OperatingState::SelfTest
                                                               : OperatingState::MaintenanceBypass;
  }
  if (row.kind == CommandKind::ReturnFromIsolation) {
    unit.record.operating = OperatingState::Isolated;
  }
  return unit;
}

}  // namespace

UC_TEST(contract_grants, only_a_grant_of_the_scope_covers_an_operation) {
  for (const Operation& row : operations()) {
    for (int scope = 1; scope <= 8; ++scope) {
      const Unit unit = placed_for(row);
      ControlCommand request = unit.command(row.kind);
      request.authority_ref = authority(Unit::grant_name(static_cast<GrantScope>(scope)));
      const bool covers = static_cast<GrantScope>(scope) == row.scope;
      const EvaluationReport report = unit.ask(request);
      check_report(report, covers ? Codes{} : Codes{RefusalCode::AuthorityMissing},
                   std::string(to_string(row.kind)) + " with " + to_string(static_cast<GrantScope>(scope)));
      UC_CHECK_EQ(report.grant.verdict, covers ? GrantVerdict::Allowed : GrantVerdict::OutOfScope);
    }
  }
}

UC_TEST(contract_grants, a_grant_ends_exactly_at_its_expiry) {
  for (const Operation& row : operations()) {
    Unit unit = placed_for(row);
    unit.grant(row.scope).expires_at = Tick{1001};
    UC_CHECK(unit.ask(row.kind).allowed);
    for (const std::int64_t end : {1000, 999, 501}) {
      unit.grant(row.scope).expires_at = Tick{end};
      check_report(unit.ask(row.kind), {RefusalCode::AuthorityExpired}, to_string(row.kind));
    }
  }
}

UC_TEST(contract_grants, a_denial_in_force_is_not_silenced_by_citing_another_grant) {
  for (const Operation& row : operations()) {
    for (const char* name : {"a-denial", "z-denial"}) {
      Unit unit = placed_for(row);
      unit.bind(grant_of(name, row.scope, false));
      check_report(unit.ask(row.kind), {RefusalCode::AuthorityDenied},
                   std::string(to_string(row.kind)) + " beside " + name);
      ControlCommand request = unit.command(row.kind);
      request.authority_ref = authority(name);
      check_report(unit.ask(request), {RefusalCode::AuthorityDenied}, std::string("citing ") + name);
      request.authority_ref.reset();
      check_report(unit.ask(request), {RefusalCode::AuthorityMissing, RefusalCode::AuthorityDenied},
                   "citing nothing");
    }
  }
}

UC_TEST(contract_grants, a_denial_of_another_scope_or_one_that_ended_denies_nothing) {
  Unit unit;
  unit.bind(grant_of("d-scope", GrantScope::MaintenanceEntry, false));
  AuthorityGrant lapsed = grant_of("d-lapsed", GrantScope::BypassTransfer, false);
  lapsed.expires_at = Tick{1000};
  unit.bind(lapsed);
  AuthorityGrant revoked = grant_of("d-revoked", GrantScope::BypassTransfer, false);
  revoked.revoked_by = authority("revoker");
  revoked.revoked_at = Tick{600};
  unit.bind(revoked);
  AuthorityGrant fenced = grant_of("d-fenced", GrantScope::BypassTransfer, false);
  fenced.incarnation = Incarnation{4};
  unit.bind(fenced);
  UC_CHECK(unit.ask(CommandKind::EnterStaticBypass).allowed);
}

UC_TEST(contract_grants, a_request_of_an_old_authority_does_not_revive_its_grants) {
  const auto ask = [](ControlContext of_grant, ControlContext of_request) {
    Unit unit;
    unit.grant(GrantScope::BypassTransfer).epoch = of_grant.epoch;
    unit.grant(GrantScope::BypassTransfer).incarnation = of_grant.incarnation;
    ControlCommand request = unit.command(CommandKind::EnterStaticBypass);
    request.authority = of_request;
    return unit.ask(request);
  };
  const ControlContext old_epoch{ControlEpoch{2}, Incarnation{5}};
  const ControlContext old_incarnation{ControlEpoch{3}, Incarnation{4}};
  check_report(ask(old_epoch, old_epoch), {RefusalCode::StaleEpoch, RefusalCode::AuthorityFenced}, "old epoch");
  check_report(ask(old_incarnation, old_incarnation),
               {RefusalCode::StaleIncarnation, RefusalCode::AuthorityFenced}, "old incarnation");
  UC_CHECK_EQ(ask(old_epoch, old_epoch).grant.verdict, GrantVerdict::Fenced);
  check_report(ask(kContext, old_epoch), {RefusalCode::StaleEpoch}, "a current grant is not fenced");
  check_report(ask(old_epoch, kContext), {RefusalCode::AuthorityFenced}, "an old grant");
  check_report(ask(old_incarnation, kContext), {RefusalCode::AuthorityFenced}, "an old grant");
}

UC_TEST(contract_grants, the_floor_of_a_grant_counts_where_the_operation_needs_a_reserve) {
  for (const Operation& row : operations()) {
    Unit unit = placed_for(row);
    unit.record.reserve_policy.discharge_floor.reset();
    const auto with_floor = [&](ReserveQuantity floor) {
      unit.grant(row.scope).reserve_floor = floor;
      return unit.ask(row.kind);
    };
    const std::string what = to_string(row.kind);
    const auto when_needed = [&](RefusalCode code) { return row.reserve ? Codes{code} : Codes{}; };
    check_report(with_floor(ReserveQuantity{ReserveUnit::Seconds, 900}), {}, what + " at the floor");
    check_report(with_floor(ReserveQuantity{ReserveUnit::Seconds, 901}),
                 when_needed(RefusalCode::ReserveInsufficient), what + " below the floor");
    check_report(with_floor(ReserveQuantity{ReserveUnit::WattHours, 1}),
                 when_needed(RefusalCode::ReserveIndeterminate), what + " with a floor of another class");
  }
}

UC_TEST(contract_grants, the_highest_of_the_three_floors_decides) {
  const std::vector<std::int64_t> steps = {1999, 2000, 2001};
  for (const std::int64_t requested : steps) {
    for (const std::int64_t granted : steps) {
      for (const std::int64_t policy : steps) {
        Unit unit;
        unit.record.observation->battery.reserve =
            known_reserve(ReserveQuantity{ReserveUnit::KilowattHours, 2}, EvidenceQuality::Measured);
        unit.grant(GrantScope::DischargeEnable).reserve_floor = ReserveQuantity{ReserveUnit::WattHours, granted};
        unit.record.reserve_policy.discharge_floor =
            ReserveQuantity{ReserveUnit::MilliwattHours, policy * 1000};
        ControlCommand request = unit.command(CommandKind::EnableDischarge);
        request.parameters.reserve_requirement =
            ReserveRequirement{ReserveQuantity{ReserveUnit::WattHours, requested}};
        const bool enough = requested <= 2000 && granted <= 2000 && policy <= 2000;
        check_report(unit.ask(request), enough ? Codes{} : Codes{RefusalCode::ReserveInsufficient},
                     std::to_string(requested) + "/" + std::to_string(granted) + "/" + std::to_string(policy));
      }
    }
  }
}
