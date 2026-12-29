// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Summon Software Labs.

#ifndef UPS_CONTROL_TESTS_CONTRACT_ENGINE_TOOLS_HPP
#define UPS_CONTROL_TESTS_CONTRACT_ENGINE_TOOLS_HPP

#include <functional>
#include <memory>
#include <string>
#include <utility>

#include "contract/scratch.hpp"
#include "fixture.hpp"
#include "test_harness.hpp"
#include "ups_control/engine.hpp"

namespace uc_test {

// An adapter that answers whatever the case wants, from inside the call.
class Device final : public ups_control::UpsAdapter {
 public:
  using Answer = std::function<ups_control::AdapterIssueResult(const ups_control::AdapterPlan&)>;

  explicit Device(Answer answer) : answer_(std::move(answer)) {}

  ups_control::AdapterCapabilities capabilities() const override {
    ups_control::AdapterCapabilities capabilities;
    capabilities.id = ups_control::AdapterId::parse("device").value();
    capabilities.supported_commands = ups_control::all_command_kinds_mask();
    capabilities.evidence = ups_control::EvidenceClass::Synthetic;
    return capabilities;
  }
  ups_control::AdapterIssueResult issue(const ups_control::AdapterPlan& plan) override {
    ++calls;
    return answer_(plan);
  }

  int calls = 0;

 private:
  Answer answer_;
};

inline ups_control::AdapterIssueResult answer(ups_control::AckOutcome outcome,
                                              const std::string& detail = "answered") {
  ups_control::AdapterIssueResult result;
  result.outcome = outcome;
  result.detail = detail;
  return result;
}

// One store and one engine at a time, with units that are registered, observed and granted.
struct Site {
  explicit Site(Device::Answer device_answer,
                const ups_control::ResourceLimits& limits = ups_control::ResourceLimits::defaults())
      : device(std::make_shared<Device>(std::move(device_answer))) {
    options.store.path = from_utf8(scratch.file("unit.upsstore"));
    options.store.create_if_missing = true;
    options.store.created_at = ups_control::Tick{1000};
    options.store.epoch = context.epoch;
    options.store.incarnation = context.incarnation;
    options.store.limits = limits;
    options.adapter = device;
    open();
    revalidate(1000);
  }
  explicit Site(ups_control::AckOutcome outcome = ups_control::AckOutcome::Accepted,
                const ups_control::ResourceLimits& limits = ups_control::ResourceLimits::defaults())
      : Site([outcome](const ups_control::AdapterPlan&) { return answer(outcome); }, limits) {}

  void open() { engine = UC_REQUIRE_OK(ups_control::UpsControlEngine::open(options)); }
  void reopen(std::int64_t at) {
    (void)engine->close();
    open();
    revalidate(at);
  }
  void revalidate(std::int64_t at) {
    ups_control::RevalidateRequest request;
    request.authority = context;
    request.now = ups_control::Tick{at};
    (void)UC_REQUIRE_OK(engine->revalidate(request));
  }

  // Registers a unit that is in service, observes it once and grants the scopes.
  void add(const std::string& name, std::int64_t at,
           const std::vector<ups_control::GrantScope>& scopes) {
    ups_control::RegisterUpsRequest request;
    request.authority = context;
    request.now = ups_control::Tick{at};
    request.id = ups_control::UpsId::parse(name).value();
    request.label = name;
    request.hardware = ups_control::HardwareGeneration{3};
    request.lifecycle = ups_control::LifecycleState::InService;
    request.operating = ups_control::OperatingState::OnlineNormal;
    request.policy.max_evidence_age = ups_control::TickSpan{600};
    (void)UC_REQUIRE_OK(engine->register_ups(request));
    (void)UC_REQUIRE_OK(observe(name, ups_control::OperatingState::OnlineNormal, at));
    for (const ups_control::GrantScope scope : scopes) {
      (void)UC_REQUIRE_OK(grant(name, scope, at));
    }
  }

  static ups_control::AuthorityRef grant_name(ups_control::GrantScope scope) {
    return ups_control::AuthorityRef::parse(std::string("grant-") + ups_control::to_string(scope))
        .value();
  }
  ups_control::Result<ups_control::AuthorityGrant> grant(const std::string& name,
                                                         ups_control::GrantScope scope,
                                                         std::int64_t at) {
    ups_control::IssueGrantRequest request;
    request.authority = context;
    request.ref = ref(name);
    request.now = ups_control::Tick{at};
    request.grant.ref = grant_name(scope);
    request.grant.scope = scope;
    request.grant.granted_by = ups_control::AuthorityRef::parse("facility-ops").value();
    request.grant.issued_at = ups_control::Tick{at};
    return engine->issue_grant(request);
  }

  ups_control::UpsRecord unit(const std::string& name) const {
    for (const ups_control::UpsRecord& record : UC_REQUIRE_OK(engine->units())) {
      if (record.id.value() == name) {
        return record;
      }
    }
    UC_CHECK_MSG(false, "no unit " + name);
    return ups_control::UpsRecord{};
  }
  ups_control::UpsRef ref(const std::string& name) const {
    const ups_control::UpsRecord record = unit(name);
    return ups_control::UpsRef{record.id, record.hardware, record.revision};
  }

  ups_control::RecordTelemetryRequest telemetry(const std::string& name,
                                                ups_control::OperatingState operating,
                                                std::int64_t observed_at) {
    ups_control::RecordTelemetryRequest request;
    request.authority = context;
    request.ref = ref(name);
    request.now = ups_control::Tick{observed_at};
    ++source;
    request.report = healthy_report(request.ref.ups, request.ref.hardware, request.now,
                                    ups_control::SourceRevision{source},
                                    "ev-" + std::to_string(source));
    request.report.operating = operating;
    return request;
  }
  ups_control::Result<ups_control::ObservationRecord> observe(const std::string& name,
                                                              ups_control::OperatingState operating,
                                                              std::int64_t at) {
    return engine->record_telemetry(telemetry(name, operating, at));
  }

  ups_control::ControlCommand command(const std::string& name, ups_control::CommandKind kind,
                                      const std::string& key, std::int64_t at) const {
    ups_control::ControlCommand control;
    control.authority = context;
    control.ref = ref(name);
    control.now = ups_control::Tick{at};
    control.key = ups_control::IdempotencyKey::parse(key).value();
    control.kind = kind;
    control.authority_ref = grant_name(ups_control::required_scope(kind).value());
    return control;
  }
  ups_control::Result<ups_control::AttemptRecord> submit(const std::string& name,
                                                         ups_control::CommandKind kind,
                                                         const std::string& key, std::int64_t at) {
    return engine->submit(command(name, kind, key, at));
  }
  ups_control::Result<ups_control::AttemptRecord> verify(ups_control::AttemptId attempt,
                                                         std::int64_t at) {
    ups_control::VerifyRequest request;
    request.authority = context;
    request.now = ups_control::Tick{at};
    request.attempt = attempt;
    return engine->verify(request);
  }
  ups_control::Result<ups_control::AttemptRecord> abandon(ups_control::AttemptId attempt,
                                                          std::int64_t at) {
    ups_control::AbandonRequest request;
    request.authority = context;
    request.now = ups_control::Tick{at};
    request.attempt = attempt;
    return engine->abandon(request);
  }
  ups_control::Result<ups_control::AttemptRecord> acknowledge(ups_control::AttemptId attempt,
                                                              ups_control::AckOutcome outcome,
                                                              std::int64_t at) {
    ups_control::AcknowledgeRequest request;
    request.authority = context;
    request.now = ups_control::Tick{at};
    request.attempt = attempt;
    request.outcome = outcome;
    return engine->acknowledge(request);
  }
  ups_control::Result<ups_control::UpsRecord> adopt(const std::string& name,
                                                    ups_control::OperatingState operating,
                                                    std::int64_t at) {
    ups_control::AdoptOperatingStateRequest request;
    request.authority = context;
    request.ref = ref(name);
    request.now = ups_control::Tick{at};
    request.operating = operating;
    return engine->adopt_operating_state(request);
  }

  // Changes with every commit, and with nothing else.
  std::string mark() const {
    const ups_control::StoreAuditReport audit = UC_REQUIRE_OK(engine->store_audit());
    return std::to_string(audit.generation.value()) + "/" + std::to_string(audit.canonical_digest) +
           "/" + std::to_string(engine->info().commit_count);
  }

  Scratch scratch;
  ups_control::ControlContext context{ups_control::ControlEpoch{1}, ups_control::Incarnation{1}};
  std::shared_ptr<Device> device;
  ups_control::EngineOpenOptions options;
  std::shared_ptr<ups_control::UpsControlEngine> engine;
  std::uint64_t source = 0;
};

// The refusal of a recorded attempt, or none.
inline ups_control::RefusalCode refusal_of(const ups_control::AttemptRecord& attempt) {
  return attempt.refusal.has_value() ? attempt.refusal->code : ups_control::RefusalCode::None;
}

}  // namespace uc_test

#endif
