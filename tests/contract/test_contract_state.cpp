// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Summon Software Labs.

// The structural validation of a whole state: each rule of README.md and
// docs/persistence-format.md broken alone, and the states the engine reaches.

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "contract/scratch.hpp"
#include "fixture.hpp"
#include "test_harness.hpp"
#include "ups_control/engine.hpp"
#include "ups_control/state.hpp"
#include "ups_control/store.hpp"

using namespace ups_control;

namespace {

AttemptRecord attempt_of(std::uint64_t id, const std::string& ups, AttemptPhase phase) {
  AttemptRecord attempt;
  attempt.id = AttemptId{id};
  attempt.key = IdempotencyKey::parse("key-" + std::to_string(id)).value();
  attempt.ups = UpsId::parse(ups).value();
  attempt.hardware = HardwareGeneration{1};
  attempt.epoch = ControlEpoch{4};
  attempt.incarnation = Incarnation{2};
  attempt.planned_revision = StateRevision{1};
  attempt.target = OperatingState::StaticBypass;
  attempt.submitted_at = Tick{1010};
  attempt.phase = phase;
  attempt.plan_digest = 7000 + id;
  attempt.adapter = AdapterId::parse("device").value();
  if (phase == AttemptPhase::Refused) {
    attempt.refusal = RefusalRecord{RefusalCode::StaleRevision, "too old"};
  } else {
    attempt.ack = AckOutcome::Accepted;
    attempt.acknowledged_at = Tick{1011};
  }
  if (phase == AttemptPhase::Verified) {
    attempt.verification = VerificationVerdict::Verified;
    attempt.verified_at = Tick{1012};
  }
  return attempt;
}

UpsRecord unit_of(const std::string& name) {
  UpsRecord unit;
  unit.id = UpsId::parse(name).value();
  unit.label = "a unit";
  unit.hardware = HardwareGeneration{1};
  unit.lifecycle = LifecycleState::InService;
  unit.operating = OperatingState::OnlineNormal;
  unit.basis = StateBasis::Observed;
  unit.revision = StateRevision{3};
  unit.state_since = Tick{1000};
  unit.registered_at = Tick{1000};
  for (const char* name_of : {"grant-1", "grant-2"}) {
    AuthorityGrant grant;
    grant.ref = AuthorityRef::parse(name_of).value();
    grant.granted_by = AuthorityRef::parse("facility").value();
    grant.epoch = ControlEpoch{4};
    grant.incarnation = Incarnation{2};
    grant.issued_at = Tick{1000};
    grant.revision = GrantRevision{1};
    unit.grants.push_back(grant);
  }
  for (const char* name_of : {"load-1", "load-2"}) {
    ProtectedLoadObligation obligation;
    obligation.ref = ObligationRef::parse(name_of).value();
    obligation.load = LoadId::parse("rack").value();
    obligation.asserted_by = AuthorityRef::parse("facility").value();
    obligation.epoch = ControlEpoch{4};
    obligation.incarnation = Incarnation{2};
    obligation.asserted_at = Tick{1000};
    obligation.revision = ObligationRevision{1};
    unit.obligations.push_back(obligation);
  }
  return unit;
}

// Two units; one verified, one refused and one open attempt.
UpsState good_state() {
  UpsState state;
  state.generation = StoreGeneration{2};
  state.epoch = ControlEpoch{4};
  state.incarnation = Incarnation{2};
  state.created_at = Tick{1000};
  state.updated_at = Tick{1020};
  state.units = {unit_of("ups-a"), unit_of("ups-b")};
  state.units.front().in_flight = AttemptId{3};
  state.attempts = {attempt_of(1, "ups-a", AttemptPhase::Verified),
                    attempt_of(2, "ups-b", AttemptPhase::Refused),
                    attempt_of(3, "ups-a", AttemptPhase::Acknowledged)};
  state.last_attempt = AttemptId{3};
  for (const AttemptRecord& attempt : state.attempts) {
    state.idempotency.push_back(
        IdempotencyEntry{attempt.key, attempt.id, attempt.plan_digest, Tick{1010}});
  }
  CommitLogEntry entry;
  entry.generation = StoreGeneration{2};
  entry.attempt = AttemptId{3};
  entry.key = state.attempts.back().key;
  entry.operation = OperationKind::AttemptAcknowledged;
  entry.ups = state.attempts.back().ups;
  entry.revision = StateRevision{3};
  entry.at = Tick{1020};
  state.commit_log = {entry};
  state.operation_count = 1;
  return state;
}

// What a strict reader says about a file that holds this state.
Status read_back(const UpsState& state) {
  uc_test::Scratch scratch;
  StoreOpenOptions options;
  options.path = uc_test::from_utf8(scratch.file("state.upsstore"));
  options.create_if_missing = true;
  options.created_at = Tick{1000};
  options.epoch = ControlEpoch{4};
  options.incarnation = Incarnation{2};
  options.validate_state = false;  // the writer lets everything through, the reader must not
  const Result<std::shared_ptr<UpsStore>> store = UpsStore::open(options);
  if (!store.ok()) return store.status();
  UpsState next = state;
  next.generation = StoreGeneration{store.value()->info().generation.value() + 1};
  next.commit_log.back().generation = next.generation;
  const Status committed = store.value()->commit(next).status();
  (void)store.value()->close();
  if (!committed.ok()) return committed;
  return UpsStore::verify_file(options.path);
}

void refused(const char* what, const std::function<void(UpsState&)>& damage) {
  UpsState state = good_state();
  damage(state);
  UC_CHECK_MSG(!validate_state(state, ResourceLimits{}).ok(),
               std::string("the validation accepts ") + what);
  UC_CHECK_MSG(!read_back(state).ok(), std::string("a store is opened with ") + what);
}

}  // namespace

UC_TEST(contract_state, a_journal_ahead_of_its_last_ordinal_is_refused) {
  UC_REQUIRE_STATUS(validate_state(good_state(), ResourceLimits{}), StatusCode::Ok);
  UC_REQUIRE_STATUS(read_back(good_state()), StatusCode::Ok);
  // The next attempt would get the identifier 1 once more.
  refused("a journal whose last ordinal is zero", [](UpsState& state) {
    state.last_attempt = AttemptId{0};
    state.idempotency.clear();
    state.commit_log.back().attempt = AttemptId{0};
  });
}

UC_TEST(contract_state, only_a_refused_attempt_carries_a_refusal) {
  refused("an acknowledged attempt with a refusal", [](UpsState& state) {
    state.attempts.back().refusal = RefusalRecord{RefusalCode::StaleRevision, "too old"};
  });
}

UC_TEST(contract_state, a_binding_repeats_the_key_and_the_plan_of_its_attempt) {
  refused("a key bound to the attempt of another key", [](UpsState& state) {
    state.idempotency.front().key = IdempotencyKey::parse("somebody-else").value();
  });
  refused("a binding with the plan of another request",
          [](UpsState& state) { state.idempotency.front().plan_digest += 1; });
}

UC_TEST(contract_state, bindings_are_kept_from_the_oldest_to_the_newest) {
  refused("bindings in another order", [](UpsState& state) {
    std::swap(state.idempotency.front(), state.idempotency.back());
  });
}

UC_TEST(contract_state, the_commit_log_names_only_what_exists) {
  refused("a commit for a unit nobody registered", [](UpsState& state) {
    state.commit_log.back().ups = UpsId::parse("ups-z").value();
  });
  refused("a commit for an attempt above the last ordinal",
          [](UpsState& state) { state.commit_log.back().attempt = AttemptId{4}; });
}

UC_TEST(contract_state, nothing_is_issued_under_an_authority_still_to_come) {
  // A later handoff to 5/1 would make each of them current.
  refused("a grant of a later epoch", [](UpsState& state) {
    state.units.front().grants.front().epoch = ControlEpoch{5};
    state.units.front().grants.front().incarnation = Incarnation{1};
  });
  refused("a grant of a later incarnation", [](UpsState& state) {
    state.units.front().grants.front().incarnation = Incarnation{3};
  });
  refused("an obligation of a later epoch", [](UpsState& state) {
    state.units.front().obligations.front().epoch = ControlEpoch{5};
  });
  refused("an accepted attempt of a later epoch",
          [](UpsState& state) { state.attempts.back().epoch = ControlEpoch{5}; });
}

// A refusal is a fact about a request, whatever the request cited (control).
UC_TEST(contract_state, a_refused_request_may_have_cited_anything) {
  UpsState state = good_state();
  state.attempts[1].epoch = ControlEpoch{9};
  state.attempts[1].hardware = HardwareGeneration{44};
  state.attempts[1].planned_revision = StateRevision{900};
  UC_REQUIRE_STATUS(validate_state(state, ResourceLimits{}), StatusCode::Ok);
  UC_REQUIRE_STATUS(read_back(state), StatusCode::Ok);
  // What was issued under an earlier authority stays valid after a handoff.
  state.epoch = ControlEpoch{5};
  state.incarnation = Incarnation{1};
  UC_REQUIRE_STATUS(validate_state(state, ResourceLimits{}), StatusCode::Ok);
}

UC_TEST(contract_state, the_digest_describes_every_state_whatever_its_size) {
  UpsState state = good_state();
  const std::uint64_t small = canonical_state_digest(state);
  UC_CHECK_NE(small, std::uint64_t{0});
  // Above the default limit of a label, legal under a larger one.
  state.units.front().label = std::string(300, 'x');
  const std::uint64_t large = canonical_state_digest(state);
  state.units.front().label.back() = 'y';
  const std::uint64_t other = canonical_state_digest(state);
  UC_CHECK_NE(large, std::uint64_t{0});
  UC_CHECK_NE(large, small);
  UC_CHECK_NE(large, other);
}

// The rules that held before (control): one state each, wrong in this one thing.
UC_TEST(contract_state, every_other_rule_refuses_the_state_that_breaks_it_alone) {
  const std::vector<std::pair<const char*, std::function<void(UpsState&)>>> rules = {
      {"the same unit twice", [](UpsState& s) { s.units[1].id = s.units[0].id; }},
      {"units out of order", [](UpsState& s) { std::swap(s.units[0], s.units[1]); }},
      {"the same grant twice", [](UpsState& s) { s.units[0].grants[1] = s.units[0].grants[0]; }},
      {"grants out of order",
       [](UpsState& s) { std::swap(s.units[0].grants[0], s.units[0].grants[1]); }},
      {"the same obligation twice",
       [](UpsState& s) { s.units[0].obligations[1] = s.units[0].obligations[0]; }},
      {"obligations out of order",
       [](UpsState& s) { std::swap(s.units[0].obligations[0], s.units[0].obligations[1]); }},
      {"attempts out of order", [](UpsState& s) { std::swap(s.attempts[0], s.attempts[1]); }},
      {"an attempt of a unit nobody registered",
       [](UpsState& s) { s.attempts[1].ups = UpsId::parse("ups-z").value(); }},
      {"an attempt without identifier", [](UpsState& s) { s.attempts[0].id = AttemptId{0}; }},
      {"an attempt planned against revision zero",
       [](UpsState& s) { s.attempts[0].planned_revision = StateRevision{0}; }},
      {"a refused attempt without a reason", [](UpsState& s) { s.attempts[1].refusal.reset(); }},
      {"a verified attempt with another verdict",
       [](UpsState& s) { s.attempts[0].verification = VerificationVerdict::Unverified; }},
      {"a verified attempt the adapter rejected",
       [](UpsState& s) { s.attempts[0].ack = AckOutcome::Rejected; }},
      {"the same key twice", [](UpsState& s) { s.idempotency[1].key = s.idempotency[0].key; }},
      {"a binding of an attempt outside the journal",
       [](UpsState& s) { s.idempotency[2].attempt = AttemptId{9}; }},
      {"a gate for a finished attempt", [](UpsState& s) { s.units[0].in_flight = AttemptId{1}; }},
      {"a gate for the attempt of another unit",
       [](UpsState& s) { s.units[1].in_flight = AttemptId{3}; }},
      {"a gate without attempt", [](UpsState& s) { s.units[1].in_flight = AttemptId{0}; }},
      {"two open attempts of one unit",
       [](UpsState& s) {
         s.attempts[0] = attempt_of(1, "ups-a", AttemptPhase::Issued);
         s.attempts[0].plan_digest = s.idempotency[0].plan_digest;
       }},
      {"a unit at revision zero", [](UpsState& s) { s.units[0].revision = StateRevision{0}; }},
      {"a unit never registered", [](UpsState& s) { s.units[0].registered_at = Tick{0}; }},
      {"a unit whose axes disagree",
       [](UpsState& s) { s.units[1].lifecycle = LifecycleState::Decommissioned; }},
      {"epoch zero", [](UpsState& s) { s.epoch = ControlEpoch{0}; }},
      {"incarnation zero", [](UpsState& s) { s.incarnation = Incarnation{0}; }},
      {"no creation instant", [](UpsState& s) { s.created_at = Tick{0}; }},
      {"an update before the creation", [](UpsState& s) { s.updated_at = Tick{999}; }},
      {"a negative revalidation", [](UpsState& s) { s.revalidated_at = Tick{-1}; }},
      {"a commit log that ends early",
       [](UpsState& s) { s.commit_log.back().generation = StoreGeneration{1}; }},
      {"a commit log ahead of the head",
       [](UpsState& s) { s.commit_log.back().generation = StoreGeneration{3}; }},
      {"a commit log out of order", [](UpsState& s) { s.commit_log.push_back(s.commit_log[0]); }},
  };
  for (const auto& [what, damage] : rules) {
    UpsState state = good_state();
    damage(state);
    UC_CHECK_MSG(!validate_state(state, ResourceLimits{}).ok(),
                 std::string("the validation accepts ") + what);
  }
  const std::vector<std::pair<const char*, std::function<void(ResourceLimits&)>>> bounds = {
      {"units", [](ResourceLimits& l) { l.max_ups_units = 1; }},
      {"attempts", [](ResourceLimits& l) { l.max_attempt_journal = 2; }},
      {"bindings", [](ResourceLimits& l) { l.max_idempotency_records = 2; }},
      {"commits", [](ResourceLimits& l) { l.max_commit_log = 0; }},
      {"grants", [](ResourceLimits& l) { l.max_grants_per_ups = 1; }},
      {"obligations", [](ResourceLimits& l) { l.max_obligations_per_ups = 1; }},
      {"label bytes", [](ResourceLimits& l) { l.max_label_bytes = 5; }},
  };
  for (const auto& [what, narrow] : bounds) {
    ResourceLimits limits;
    narrow(limits);
    UC_CHECK_MSG(validate_state(good_state(), limits).code() == StatusCode::LimitExceeded,
                 std::string("the validation accepts too many ") + what);
  }
}
