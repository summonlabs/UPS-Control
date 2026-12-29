// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Summon Software Labs.
//
// What a session may do and what it reports: fences of every request, hand-over, grants and
// obligations, state that was only read back, and an engine that was closed.

#include <functional>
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

BindObligationRequest binding(const Site& site, const std::string& name, const std::string& ref,
                              std::int64_t at) {
  BindObligationRequest request;
  request.authority = site.context;
  request.ref = site.ref(name);
  request.now = Tick{at};
  request.obligation.ref = ObligationRef::parse(ref).value();
  request.obligation.load = LoadId::parse("load").value();
  request.obligation.asserted_by = AuthorityRef::parse("safety").value();
  request.obligation.asserted_at = Tick{at};
  return request;
}

ReleaseObligationRequest release(const Site& site, const std::string& name, const std::string& ref,
                                 std::int64_t at) {
  ReleaseObligationRequest request;
  request.authority = site.context;
  request.ref = site.ref(name);
  request.now = Tick{at};
  request.obligation = ObligationRef::parse(ref).value();
  request.obligation_revision = ObligationRevision{1};
  request.release_authority = AuthorityRef::parse("safety").value();
  request.reason = "moved";
  return request;
}

ControlContext hand_over(Site& site, std::uint64_t epoch, std::int64_t at) {
  AdoptAuthorityRequest request;
  request.authority = site.context;
  request.now = Tick{at};
  request.epoch = ControlEpoch{epoch};
  request.incarnation = Incarnation{1};
  return UC_REQUIRE_OK(site.engine->adopt_authority(request));
}

// Every request that names a unit, sent with the authority and the reference it is given.
struct Sender {
  std::string name;
  std::function<Status(const ControlContext&, const UpsRef&)> send;
};

std::vector<Sender> senders(Site& site) {
  UpsControlEngine& engine = *site.engine;
  std::vector<Sender> all;
  all.push_back({"set_lifecycle", [&engine](const ControlContext& authority, const UpsRef& ref) {
                   SetLifecycleRequest request;
                   request.authority = authority;
                   request.ref = ref;
                   request.now = Tick{1001};
                   request.lifecycle = LifecycleState::Degraded;
                   return engine.set_lifecycle(request).status();
                 }});
  all.push_back({"adopt_operating_state",
                 [&engine](const ControlContext& authority, const UpsRef& ref) {
                   AdoptOperatingStateRequest request;
                   request.authority = authority;
                   request.ref = ref;
                   request.now = Tick{1001};
                   request.operating = OperatingState::StaticBypass;
                   return engine.adopt_operating_state(request).status();
                 }});
  all.push_back({"set_reserve_policy", [&engine](const ControlContext& authority, const UpsRef& ref) {
                   SetReservePolicyRequest request;
                   request.authority = authority;
                   request.ref = ref;
                   request.now = Tick{1001};
                   return engine.set_reserve_policy(request).status();
                 }});
  const BindObligationRequest bind = binding(site, "a", "obligation-2", 1001);
  all.push_back({"bind_obligation", [&engine, bind](const ControlContext& authority, const UpsRef& ref) {
                   BindObligationRequest request = bind;
                   request.authority = authority;
                   request.ref = ref;
                   return engine.bind_obligation(request).status();
                 }});
  const ReleaseObligationRequest free = release(site, "a", "obligation-1", 1001);
  all.push_back({"release_obligation",
                 [&engine, free](const ControlContext& authority, const UpsRef& ref) {
                   ReleaseObligationRequest request = free;
                   request.authority = authority;
                   request.ref = ref;
                   return engine.release_obligation(request).status();
                 }});
  all.push_back({"issue_grant", [&engine](const ControlContext& authority, const UpsRef& ref) {
                   IssueGrantRequest request;
                   request.authority = authority;
                   request.ref = ref;
                   request.now = Tick{1001};
                   request.grant.ref = AuthorityRef::parse("fresh").value();
                   request.grant.granted_by = AuthorityRef::parse("facility-ops").value();
                   request.grant.issued_at = Tick{1001};
                   return engine.issue_grant(request).status();
                 }});
  all.push_back({"revoke_grant", [&engine](const ControlContext& authority, const UpsRef& ref) {
                   RevokeGrantRequest request;
                   request.authority = authority;
                   request.ref = ref;
                   request.now = Tick{1001};
                   request.grant = Site::grant_name(GrantScope::BypassTransfer);
                   request.revocation_authority = AuthorityRef::parse("facility-ops").value();
                   return engine.revoke_grant(request).status();
                 }});
  const RecordTelemetryRequest report = site.telemetry("a", OperatingState::OnlineNormal, 1001);
  all.push_back({"record_telemetry",
                 [&engine, report](const ControlContext& authority, const UpsRef& ref) {
                   RecordTelemetryRequest request = report;
                   request.authority = authority;
                   request.ref = ref;
                   request.report.hardware = ref.hardware;
                   return engine.record_telemetry(request).status();
                 }});
  return all;
}

}  // namespace

UC_TEST(contract_sessions, every_request_for_a_unit_is_fenced_and_a_refused_one_changes_nothing) {
  Site site;
  site.add("a", 1000, kBypass);
  (void)UC_REQUIRE_OK(site.engine->bind_obligation(binding(site, "a", "obligation-1", 1000)));
  const UpsRef current = site.ref("a");
  UpsRef stranger = current;
  stranger.ups = UpsId::parse("nobody").value();
  UpsRef hardware = current;
  hardware.hardware = HardwareGeneration{2};
  UpsRef older = current;
  older.revision = StateRevision{current.revision.value() - 1};
  UpsRef newer = current;
  newer.revision = StateRevision{current.revision.value() + 1};
  const ControlContext epoch{ControlEpoch{2}, Incarnation{1}};
  const ControlContext incarnation{ControlEpoch{1}, Incarnation{2}};

  const std::string before = site.mark();
  for (const Sender& sender : senders(site)) {
    if (sender.name != "record_telemetry") {
      UC_CHECK_MSG(sender.send(site.context, stranger).code() == StatusCode::NotFound, sender.name);
    }
    UC_CHECK_MSG(sender.send(epoch, current).code() == StatusCode::StaleAuthority, sender.name);
    UC_CHECK_MSG(sender.send(incarnation, current).code() == StatusCode::StaleAuthority, sender.name);
    UC_CHECK_MSG(!sender.send(site.context, hardware).ok(), sender.name + " for older hardware");
    // A release is planned against the revision of the binding.
    UC_CHECK_MSG(sender.send(site.context, older).code() == StatusCode::StaleSourceGeneration,
                 sender.name + " with an older revision");
    UC_CHECK_MSG(sender.send(site.context, newer).code() == StatusCode::StaleSourceGeneration,
                 sender.name + " with a newer revision");
    UC_CHECK_EQ(site.mark(), before);
  }
  // Each of them is a good request, but for the fence.
  for (const Sender& sender : senders(site)) {
    const Status status = sender.send(site.context, site.ref("a"));
    UC_CHECK_MSG(status.ok(), sender.name + ": " + status.to_string());
  }
}

UC_TEST(contract_sessions, an_instant_before_the_last_commit_changes_nothing) {
  Site site;
  site.add("a", 1000, kBypass);
  (void)UC_REQUIRE_OK(site.observe("a", OperatingState::OnlineNormal, 1010));
  const std::string before = site.mark();
  UC_REQUIRE_STATUS(site.submit("a", CommandKind::EnterStaticBypass, "first", 1009),
                    StatusCode::PreconditionFailed);
  UC_REQUIRE_STATUS(site.adopt("a", OperatingState::StaticBypass, 1009),
                    StatusCode::PreconditionFailed);
  RevalidateRequest request;
  request.authority = site.context;
  request.now = Tick{1009};
  UC_REQUIRE_STATUS(site.engine->revalidate(request), StatusCode::PreconditionFailed);
  UC_CHECK_EQ(site.mark(), before);
  UC_CHECK_EQ(site.device->calls, 0);
}

UC_TEST(contract_sessions, a_grant_that_is_out_of_force_is_issued_again_under_its_name) {
  Site site;
  site.add("a", 1000, kBypass);
  UC_REQUIRE_STATUS(site.grant("a", GrantScope::BypassTransfer, 1001), StatusCode::AlreadyExists);

  // Fenced by a hand-over.
  site.context = hand_over(site, 2, 1002);
  const AuthorityGrant again = UC_REQUIRE_OK(site.grant("a", GrantScope::BypassTransfer, 1003));
  UC_CHECK_EQ(again.epoch, ControlEpoch{2});
  UC_CHECK_EQ(again.revision, GrantRevision{2});
  UC_REQUIRE_STATUS(site.grant("a", GrantScope::BypassTransfer, 1004), StatusCode::AlreadyExists);

  // Lapsed: in force until the instant before its expiry.
  IssueGrantRequest request;
  request.authority = site.context;
  request.ref = site.ref("a");
  request.now = Tick{1005};
  request.grant.ref = AuthorityRef::parse("short").value();
  request.grant.granted_by = AuthorityRef::parse("facility-ops").value();
  request.grant.issued_at = Tick{1005};
  request.grant.expires_at = Tick{1010};
  (void)UC_REQUIRE_OK(site.engine->issue_grant(request));
  request.ref = site.ref("a");
  request.now = Tick{1009};
  request.grant.expires_at = Tick{1020};
  UC_REQUIRE_STATUS(site.engine->issue_grant(request), StatusCode::AlreadyExists);
  request.now = Tick{1010};
  UC_CHECK_EQ(UC_REQUIRE_OK(site.engine->issue_grant(request)).revision, GrantRevision{2});
}

UC_TEST(contract_sessions, a_grant_issued_from_the_record_of_a_revoked_one_is_in_force) {
  Site site;
  site.add("a", 1000, kBypass);
  RevokeGrantRequest revoke;
  revoke.authority = site.context;
  revoke.ref = site.ref("a");
  revoke.now = Tick{1001};
  revoke.grant = Site::grant_name(GrantScope::BypassTransfer);
  revoke.revocation_authority = AuthorityRef::parse("facility-ops").value();
  const AuthorityGrant revoked = UC_REQUIRE_OK(site.engine->revoke_grant(revoke));
  UC_CHECK(revoked.revoked_at.has_value());

  IssueGrantRequest request;
  request.authority = site.context;
  request.ref = site.ref("a");
  request.now = Tick{1002};
  request.grant = revoked;
  const AuthorityGrant issued = UC_REQUIRE_OK(site.engine->issue_grant(request));
  UC_CHECK(!issued.revoked_at.has_value());
  UC_CHECK(!issued.revoked_by.has_value());
  UC_CHECK_EQ(issued.revision, GrantRevision{3});
  UC_CHECK_EQ(UC_REQUIRE_OK(site.submit("a", CommandKind::EnterStaticBypass, "first", 1003)).phase,
              AttemptPhase::Acknowledged);
}

UC_TEST(contract_sessions, a_release_states_released_or_suspended) {
  Site site;
  site.add("a", 1000, {});
  (void)UC_REQUIRE_OK(site.engine->bind_obligation(binding(site, "a", "obligation-1", 1000)));
  const std::string before = site.mark();
  for (const ObligationState outcome : {ObligationState::Active, static_cast<ObligationState>(9)}) {
    ReleaseObligationRequest request = release(site, "a", "obligation-1", 1001);
    request.outcome = outcome;
    UC_REQUIRE_STATUS(site.engine->release_obligation(request), StatusCode::InvalidArgument);
  }
  UC_CHECK_EQ(site.mark(), before);
}

UC_TEST(contract_sessions, a_contradictory_report_establishes_nothing_after_a_restart) {
  Site site;
  site.add("a", 1000, {});
  site.reopen(1001);
  UC_CHECK_EQ(site.unit("a").basis, StateBasis::Recovered);
  RecordTelemetryRequest report = site.telemetry("a", OperatingState::OnlineNormal, 1002);
  report.report.fault_present = Bool3::True;
  UC_CHECK(UC_REQUIRE_OK(site.engine->record_telemetry(report)).contradictory);
  UC_CHECK_EQ(site.unit("a").basis, StateBasis::Recovered);
  UC_CHECK_EQ(UC_REQUIRE_OK(site.engine->status(UpsQuery{site.unit("a").id, Tick{1002}})).basis,
              StateBasis::Recovered);
  (void)UC_REQUIRE_OK(site.observe("a", OperatingState::OnlineNormal, 1003));
  UC_CHECK_EQ(site.unit("a").basis, StateBasis::Observed);
}

UC_TEST(contract_sessions, a_revalidation_names_every_state_that_was_only_read_back) {
  Site site;
  site.add("a", 1000, {});
  site.add("b", 1000, {});
  (void)site.engine->close();
  site.open();
  RevalidateRequest request;
  request.authority = site.context;
  request.now = Tick{1001};
  for (const UpsRevalidation& unit : UC_REQUIRE_OK(site.engine->revalidate(request)).units) {
    UC_CHECK_MSG(unit.operating_state_recovered, unit.ups.value());
  }
  (void)UC_REQUIRE_OK(site.observe("a", OperatingState::OnlineNormal, 1002));
  request.now = Tick{1002};
  const RevalidationReport second = UC_REQUIRE_OK(site.engine->revalidate(request));
  UC_REQUIRE(second.units.size() == 2);
  UC_CHECK(!second.units.at(0).operating_state_recovered);
  UC_CHECK(second.units.at(1).operating_state_recovered);
}

UC_TEST(contract_sessions, a_mutation_answers_with_the_basis_every_query_reports) {
  Site site;
  site.add("a", 1000, {});
  site.reopen(1001);
  SetReservePolicyRequest policy;
  policy.authority = site.context;
  policy.ref = site.ref("a");
  policy.now = Tick{1002};
  policy.policy.max_evidence_age = TickSpan{300};
  UC_CHECK_EQ(UC_REQUIRE_OK(site.engine->set_reserve_policy(policy)), site.unit("a"));
  SetLifecycleRequest lifecycle;
  lifecycle.authority = site.context;
  lifecycle.ref = site.ref("a");
  lifecycle.now = Tick{1003};
  lifecycle.lifecycle = LifecycleState::Degraded;
  const UpsRecord degraded = UC_REQUIRE_OK(site.engine->set_lifecycle(lifecycle));
  UC_CHECK_EQ(degraded, site.unit("a"));
  UC_CHECK_EQ(degraded.basis, StateBasis::Recovered);
}

UC_TEST(contract_sessions, a_history_holds_no_more_than_was_asked_for) {
  Site site;
  site.add("a", 1000, {});
  for (int index = 0; index < 3; ++index) {
    (void)UC_REQUIRE_OK(site.submit("a", CommandKind::EnterStaticBypass,
                                    "refused-" + std::to_string(index), 1001));
  }
  HistoryQuery query;
  query.limit = 0;
  UC_CHECK_EQ(UC_REQUIRE_OK(site.engine->history(query)).size(), std::size_t{0});
  query.limit = 2;
  const std::vector<AttemptRecord> newest = UC_REQUIRE_OK(site.engine->history(query));
  UC_REQUIRE(newest.size() == 2);
  UC_CHECK_EQ(newest.at(0).id, AttemptId{3});
  UC_CHECK_EQ(newest.at(1).id, AttemptId{2});
  query.phase = AttemptPhase::Verified;
  UC_CHECK_EQ(UC_REQUIRE_OK(site.engine->history(query)).size(), std::size_t{0});
}

UC_TEST(contract_sessions, a_hand_over_keeps_the_open_command_and_its_gate) {
  Site site;
  site.add("a", 1000, kBypass);
  const AttemptRecord attempt =
      UC_REQUIRE_OK(site.submit("a", CommandKind::EnterStaticBypass, "first", 1001));
  const ControlContext old = site.context;
  site.context = hand_over(site, 2, 1002);
  UC_CHECK_EQ(UC_REQUIRE_OK(site.engine->attempt(attempt.id)), attempt);
  (void)UC_REQUIRE_OK(site.grant("a", GrantScope::MaintenanceEntry, 1002));
  UC_CHECK_EQ(refusal_of(UC_REQUIRE_OK(
                  site.submit("a", CommandKind::EnterMaintenanceBypass, "second", 1003))),
              RefusalCode::TransitionInProgress);
  (void)UC_REQUIRE_OK(site.observe("a", OperatingState::StaticBypass, 1004));

  const ControlContext now = site.context;
  site.context = old;
  UC_REQUIRE_STATUS(site.verify(attempt.id, 1004), StatusCode::StaleAuthority);
  UC_REQUIRE_STATUS(site.abandon(attempt.id, 1004), StatusCode::StaleAuthority);
  UC_REQUIRE_STATUS(site.acknowledge(attempt.id, AckOutcome::Rejected, 1004),
                    StatusCode::StaleAuthority);
  site.context = now;
  UC_CHECK_EQ(UC_REQUIRE_OK(site.verify(attempt.id, 1004)).phase, AttemptPhase::Verified);
}

UC_TEST(contract_sessions, a_closed_engine_answers_every_call) {
  Site site;
  site.add("a", 1000, kBypass);
  (void)UC_REQUIRE_OK(site.engine->bind_obligation(binding(site, "a", "obligation-1", 1000)));
  const std::vector<Sender> requests = senders(site);
  const UpsRef ref = site.ref("a");
  const ControlCommand command = site.command("a", CommandKind::EnterStaticBypass, "first", 1001);
  UpsControlEngine& engine = *site.engine;
  UC_CHECK(engine.close().ok());
  UC_CHECK(engine.close().ok());
  UC_CHECK(!engine.is_open());
  UC_CHECK_EQ(engine.info().lifecycle, EngineLifecycle::Closed);
  UC_CHECK(!engine.info().adapter_bound);
  UC_CHECK_EQ(engine.limits().max_findings, ResourceLimits::defaults().max_findings);

  for (const Sender& sender : requests) {
    UC_CHECK_MSG(sender.send(site.context, ref).code() == StatusCode::Closed, sender.name);
  }
  const UpsQuery query{ref.ups, Tick{1001}};
  UC_REQUIRE_STATUS(engine.units(), StatusCode::Closed);
  UC_REQUIRE_STATUS(engine.status(query), StatusCode::Closed);
  UC_REQUIRE_STATUS(engine.readiness(query), StatusCode::Closed);
  UC_REQUIRE_STATUS(engine.battery(query), StatusCode::Closed);
  UC_REQUIRE_STATUS(engine.obligations(query), StatusCode::Closed);
  UC_REQUIRE_STATUS(engine.evaluate(command), StatusCode::Closed);
  UC_REQUIRE_STATUS(engine.submit(command), StatusCode::Closed);
  UC_REQUIRE_STATUS(engine.attempt(AttemptId{1}), StatusCode::Closed);
  UC_REQUIRE_STATUS(engine.replay(command.key), StatusCode::Closed);
  UC_REQUIRE_STATUS(engine.history(HistoryQuery{}), StatusCode::Closed);
  UC_REQUIRE_STATUS(engine.store_audit(), StatusCode::Closed);
  UC_REQUIRE_STATUS(site.verify(AttemptId{1}, 1001), StatusCode::Closed);
  UC_REQUIRE_STATUS(site.abandon(AttemptId{1}, 1001), StatusCode::Closed);
  UC_REQUIRE_STATUS(site.acknowledge(AttemptId{1}, AckOutcome::Accepted, 1001), StatusCode::Closed);
  RevalidateRequest revalidate;
  revalidate.authority = site.context;
  revalidate.now = Tick{1001};
  UC_REQUIRE_STATUS(engine.revalidate(revalidate), StatusCode::Closed);
  AdoptAuthorityRequest handoff;
  handoff.authority = site.context;
  handoff.now = Tick{1001};
  handoff.epoch = ControlEpoch{2};
  handoff.incarnation = Incarnation{1};
  UC_REQUIRE_STATUS(engine.adopt_authority(handoff), StatusCode::Closed);
  UC_CHECK_EQ(site.device->calls, 0);
}
