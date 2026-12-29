// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Summon Software Labs.

// Whatever a store accepts it reads back, field by field, and what it cannot read back it refuses
// before anything is written.

#include "test_harness.hpp"
#include "fixture.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <random>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "contract/sample_state.hpp"
#include "contract/scratch.hpp"
#include "detail/serialization.hpp"
#include "ups_control/engine.hpp"
#include "ups_control/state.hpp"
#include "ups_control/store.hpp"

using namespace ups_control;
using namespace uc_test;

namespace {

using Change = std::function<void(UpsState&)>;

struct Named {
  std::string name;
  Change change;
};

// A store of its own at generation 2 that holds the sample state.
struct Place {
  Scratch scratch;
  std::filesystem::path path = from_utf8(scratch.file("unit.upsstore"));
  std::shared_ptr<UpsStore> store;
  UpsState before;

  Place() {
    StoreOpenOptions options;
    options.path = path;
    options.create_if_missing = true;
    options.created_at = Tick{1000};
    options.epoch = ControlEpoch{7};
    options.incarnation = Incarnation{3};
    store = UC_REQUIRE_OK(UpsStore::open(options));
    before = at_generation(sample_state(), 2);
    UC_REQUIRE_STATUS(store->commit(before), StatusCode::Ok);
  }

  // Commits a changed state, closes the store and reads it again: it holds what was accepted, or
  // what it held before when the change was refused.
  Status commit_and_read(const Named& item) {
    UpsState next = at_generation(before, before.generation.value() + 1);
    item.change(next);
    const Status committed = store->commit(next).status();
    const auto read = UpsStore::read_file(path, StoreReadOptions{});
    UC_CHECK_MSG(read.ok(), item.name + ": the store cannot be read again: " +
                                read.status().to_string());
    if (committed.ok()) {
      before = next;
    }
    if (read.ok()) {
      UC_CHECK_MSG(*read.value() == before, item.name + ": the store holds something else");
    }
    return committed;
  }
};

void every_change_is_refused(const std::vector<Named>& changes, StatusCode expected) {
  for (const Named& item : changes) {
    Place place;
    const Status status = place.commit_and_read(item);
    UC_CHECK_MSG(status.code() == expected, item.name + ": " + status.to_string());
  }
}

// The state of a refused or accepted change through the codec alone.
bool refused_or_read_back_equal(const UpsState& state, const ResourceLimits& limits,
                                const std::string& name) {
  const auto bytes = encode_canonical_state(state, limits);
  if (!bytes.ok()) {
    return false;
  }
  const auto read = detail::decode_state(bytes.value(), limits);
  UC_CHECK_MSG(read.ok(), name + ": written but not readable: " + read.status().to_string());
  if (read.ok()) {
    UC_CHECK_MSG(read.value() == state, name + ": read back as something else");
    const auto again = encode_canonical_state(read.value(), limits);
    UC_CHECK_MSG(again.ok() && again.value() == bytes.value(), name + ": other bytes");
  }
  return true;
}

// An independent FNV-1a over the fields the README names for the plan fingerprint.
class Fingerprint {
 public:
  void byte(unsigned value) {
    state_ ^= value & 0xFFu;
    state_ *= 1099511628211ull;
  }
  void text(std::string_view value) {
    for (const char character : value) {
      byte(static_cast<unsigned char>(character));
    }
    byte(0xFF);
  }
  void number(std::uint64_t value) {
    for (int shift = 0; shift < 64; shift += 8) {
      byte(static_cast<unsigned>((value >> shift) & 0xFFu));
    }
  }
  std::uint64_t value() const { return state_; }

 private:
  std::uint64_t state_ = 14695981039346656037ull;
};

std::uint64_t fingerprint_of(const ControlCommand& command) {
  Fingerprint print;
  print.text(command.ref.ups.value());
  print.number(command.ref.hardware.value());
  print.text(to_string(command.kind));
  print.byte(command.parameters.asserted_target.has_value() ? 1 : 0);
  if (command.parameters.asserted_target.has_value()) {
    print.text(to_string(command.parameters.asserted_target.value()));
  }
  print.byte(command.parameters.reserve_requirement.has_value() ? 1 : 0);
  if (command.parameters.reserve_requirement.has_value()) {
    print.text(to_string(command.parameters.reserve_requirement->minimum.unit));
    print.number(
        static_cast<std::uint64_t>(command.parameters.reserve_requirement->minimum.value));
  }
  print.number(static_cast<std::uint64_t>(command.parameters.verification_dwell.value()));
  print.byte(command.authority_ref.has_value() ? 1 : 0);
  if (command.authority_ref.has_value()) {
    print.text(command.authority_ref->value());
  }
  return print.value();
}

std::string repeated(const std::string& text, std::size_t times) {
  std::string result;
  for (std::size_t index = 0; index < times; ++index) {
    result += text;
  }
  return result;
}

}  // namespace

UC_TEST(contract_payload, command_without_a_key_does_not_close_the_store) {
  Fixture fixture("contract-payload-no-key");
  UC_REQUIRE(fixture.build());
  ControlCommand command =
      fixture.command(CommandKind::EnterStaticBypass, "key-1", Tick{1100}, "test-authority");
  command.key = IdempotencyKey{};
  const Status refused = fixture.engine->submit(command).status();
  UC_CHECK_MSG(refused.code() == StatusCode::InvalidArgument, refused.to_string());
  UC_CHECK_EQ(fixture.engine->info().attempt_count, std::size_t{0});
  UC_REQUIRE_STATUS(fixture.engine->close(), StatusCode::Ok);
  const auto read = UpsStore::read_file(fixture.store_options.path, StoreReadOptions{});
  UC_CHECK_MSG(read.ok(), "the store cannot be opened again: " + read.status().to_string());
  if (read.ok()) {
    UC_CHECK(read.value()->attempts.empty());
    UC_CHECK(read.value()->idempotency.empty());
  }
}

UC_TEST(contract_payload, record_without_a_key_never_reaches_the_store) {
  every_change_is_refused(
      {{"attempt",
        [](UpsState& state) {
          state.attempts.front().key = IdempotencyKey{};
          state.idempotency.erase(state.idempotency.begin());
        }},
       {"attempt and binding",
        [](UpsState& state) {
          state.attempts.front().key = IdempotencyKey{};
          state.idempotency.front().key = IdempotencyKey{};
        }}},
      StatusCode::InvalidArgument);
}

UC_TEST(contract_payload, asserted_target_that_is_no_state_never_reaches_the_store) {
  std::vector<Named> changes;
  for (const unsigned value : {0u, 13u, 255u}) {
    changes.push_back({"target " + std::to_string(value), [value](UpsState& state) {
                         state.attempts.front().parameters.asserted_target =
                             static_cast<OperatingState>(value);
                       }});
  }
  every_change_is_refused(changes, StatusCode::InvalidArgument);
}

UC_TEST(contract_payload, release_that_cannot_be_recorded_never_reaches_the_store) {
  every_change_is_refused(
      {{"suspended by nobody",
        [](UpsState& state) { state.units[0].obligations[2].released_by = AuthorityRef{}; }},
       {"suspended at zero",
        [](UpsState& state) { state.units[0].obligations[2].released_at = Tick{0}; }},
       {"suspended before the beginning",
        [](UpsState& state) { state.units[0].obligations[2].released_at = Tick{-5}; }},
       {"active and released at zero",
        [](UpsState& state) { state.units[0].obligations[0].released_at = Tick{0}; }}},
      StatusCode::InvalidArgument);
}

UC_TEST(contract_payload, negative_instant_never_reaches_the_store) {
  every_change_is_refused(
      {{"acknowledged", [](UpsState& state) { state.attempts[1].acknowledged_at = Tick{-1}; }},
       {"observed", [](UpsState& state) { state.attempts[1].observed_at = Tick{kInstantMin}; }},
       {"verified", [](UpsState& state) { state.attempts[1].verified_at = Tick{-1}; }},
       {"recorded", [](UpsState& state) { state.idempotency[1].recorded_at = Tick{-1}; }},
       {"logged", [](UpsState& state) { state.commit_log.back().at = Tick{-1}; }}},
      StatusCode::InvalidArgument);
}

UC_TEST(contract_payload, evidence_without_a_name_never_reaches_the_store) {
  every_change_is_refused(
      {{"evidence",
        [](UpsState& state) { state.attempts[1].verification_evidence = EvidenceId{}; }}},
      StatusCode::InvalidArgument);
}

UC_TEST(contract_payload, undefined_enumerator_is_the_fault_of_its_caller) {
  Fixture fixture("contract-payload-enumerator");
  UC_REQUIRE(fixture.build());
  const UpsRecord unit = UC_REQUIRE_OK(fixture.current());
  const auto generation = fixture.engine->info().generation;
  const std::vector<std::function<void(TelemetryReport&)>> changes = {
      [](TelemetryReport& report) { report.battery.activity = static_cast<BatteryActivity>(5); },
      [](TelemetryReport& report) { report.transfer.bypass_kind = static_cast<BypassKind>(4); },
      [](TelemetryReport& report) { report.transfer.battery_ready = static_cast<Bool3>(3); },
      [](TelemetryReport& report) { report.fault_present = static_cast<Bool3>(255); },
      [](TelemetryReport& report) { report.provenance = static_cast<Provenance>(5); }};
  for (std::size_t index = 0; index < changes.size(); ++index) {
    TelemetryReport report =
        healthy_report(unit.id, unit.hardware, Tick{1100}, SourceRevision{2}, "ev-2");
    changes[index](report);
    const Status status = fixture.observe(report, Tick{1100}).status();
    UC_CHECK_MSG(status.code() == StatusCode::InvalidArgument,
                 "change " + std::to_string(index) + ": " + status.to_string());
  }
  UC_CHECK_EQ(fixture.engine->info().generation, generation);
}

UC_TEST(contract_payload, every_defined_enumerator_is_read_back) {
  const ResourceLimits limits = ResourceLimits::defaults();
  const auto each = [&limits](const std::string& name, unsigned lowest, unsigned highest,
                              const std::function<void(UpsState&, unsigned)>& change) {
    for (unsigned value = lowest; value <= highest; ++value) {
      UpsState state = sample_state();
      change(state, value);
      UC_CHECK_MSG(refused_or_read_back_equal(state, limits, name), name + " " + std::to_string(value));
    }
  };
  for (unsigned lifecycle = 1; lifecycle <= 8; ++lifecycle) {
    for (unsigned operating = 0; operating <= 12; ++operating) {
      const auto life = static_cast<LifecycleState>(lifecycle);
      const auto now = static_cast<OperatingState>(operating);
      UpsState state = sample_state();
      state.units[0].lifecycle = life;
      state.units[0].operating = now;
      UC_CHECK_EQ(refused_or_read_back_equal(state, limits, "lifecycle"), is_consistent(life, now));
    }
  }
  each("basis", 1, 4, [](UpsState& state, unsigned value) {
    state.units[0].basis = static_cast<StateBasis>(value);
  });
  each("provenance", 1, 4, [](UpsState& state, unsigned value) {
    state.units[0].observation->provenance = static_cast<Provenance>(value);
  });
  each("observed operating", 0, 12, [](UpsState& state, unsigned value) {
    state.units[0].observation->operating = static_cast<OperatingState>(value);
  });
  each("bypass", 0, 3, [](UpsState& state, unsigned value) {
    state.units[0].observation->transfer.bypass_kind = static_cast<BypassKind>(value);
  });
  each("unknown reason", 1, 7, [](UpsState& state, unsigned value) {
    state.units[0].observation->battery.reserve =
        unknown_reserve(static_cast<UnknownReason>(value));
  });
  each("quality", 1, 3, [](UpsState& state, unsigned value) {
    state.units[0].observation->battery.reserve =
        known_reserve(ReserveQuantity{ReserveUnit::Seconds, 1}, static_cast<EvidenceQuality>(value));
  });
  each("reserve unit", 1, 5, [](UpsState& state, unsigned value) {
    const ReserveQuantity quantity{static_cast<ReserveUnit>(value), 0};
    state.units[0].observation->battery.reserve = known_reserve(quantity, EvidenceQuality::Measured);
    state.units[0].grants[0].reserve_floor = quantity;
    state.attempts[1].parameters.reserve_requirement = ReserveRequirement{quantity};
  });
  each("activity", 0, 4, [](UpsState& state, unsigned value) {
    state.units[0].observation->battery.activity = static_cast<BatteryActivity>(value);
  });
  each("minimum quality", 0, 3, [](UpsState& state, unsigned value) {
    state.units[0].reserve_policy.minimum_quality = static_cast<EvidenceQuality>(value);
  });
  each("tier", 1, 4, [](UpsState& state, unsigned value) {
    state.units[0].obligations[0].tier = static_cast<ObligationTier>(value);
  });
  each("protection", 1, 3, [](UpsState& state, unsigned value) {
    state.units[0].obligations[0].protection = static_cast<ProtectionRequirement>(value);
  });
  each("scope", 1, 8, [](UpsState& state, unsigned value) {
    state.units[0].grants[0].scope = static_cast<GrantScope>(value);
  });
  each("command", 1, 14, [](UpsState& state, unsigned value) {
    state.attempts[1].command = static_cast<CommandKind>(value);
  });
  each("asserted target", 1, 12, [](UpsState& state, unsigned value) {
    state.attempts[1].parameters.asserted_target = static_cast<OperatingState>(value);
    state.attempts[1].observed_state = static_cast<OperatingState>(value);
  });
  each("refusal", 1, 36, [](UpsState& state, unsigned value) {
    state.attempts[0].refusal->code = static_cast<RefusalCode>(value);
  });
  each("acknowledgement", 0, 5, [](UpsState& state, unsigned value) {
    state.attempts[2].ack = static_cast<AckOutcome>(value);
  });
  each("observed outcome", 0, 4, [](UpsState& state, unsigned value) {
    state.attempts[1].observed = static_cast<ObservedOutcome>(value);
  });
  each("verdict", 0, 4, [](UpsState& state, unsigned value) {
    state.attempts[2].verification = static_cast<VerificationVerdict>(value);
  });
  each("evidence class", 0, 2, [](UpsState& state, unsigned value) {
    state.attempts[1].evidence = static_cast<EvidenceClass>(value);
  });
  each("operation", 0, 17, [](UpsState& state, unsigned value) {
    state.commit_log.back().operation = static_cast<OperationKind>(value);
  });
}

UC_TEST(contract_payload, text_at_its_bound_is_read_back_and_one_byte_more_is_refused) {
  const std::string wide = "\xF0\x9F\x94\x8B";
  const std::string label = repeated(wide, 64);
  const std::string detail = repeated("\xC3\xBC", 256);
  const std::string name(128, 'n');
  Place place;
  UC_REQUIRE_STATUS(place.commit_and_read(
                        {"at the bound",
                         [&](UpsState& state) {
                           UpsRecord& unit = state.units[0];
                           unit.label = label;
                           unit.registration_note = detail;
                           unit.observation->evidence = id_of<EvidenceId>(name);
                           unit.observation->source = id_of<SourceId>(name);
                           unit.observation->contradiction_detail = detail;
                           unit.obligations[1].release_reason = detail;
                           unit.obligations[1].released_by = id_of<AuthorityRef>(name);
                           unit.obligations[1].load = id_of<LoadId>(name);
                           unit.grants[1].note = detail;
                           unit.grants[1].revoked_by = id_of<AuthorityRef>(name);
                           AttemptRecord& attempt = state.attempts[0];
                           attempt.key = id_of<IdempotencyKey>(std::string(64, 'k'));
                           state.idempotency[0].key = attempt.key;
                           attempt.refusal->detail = detail;
                           attempt.ack_detail = detail;
                           attempt.verification_detail = detail;
                           attempt.verification_evidence = id_of<EvidenceId>(name);
                           attempt.adapter = id_of<AdapterId>(name);
                           attempt.terminal_detail = detail;
                         }}),
                    StatusCode::Ok);
  const std::vector<Named> beyond = {
      {"label", [&](UpsState& state) { state.units[0].label = label + "x"; }},
      {"note", [&](UpsState& state) { state.units[0].registration_note = detail + "x"; }},
      {"reason",
       [&](UpsState& state) { state.units[0].obligations[1].release_reason = detail + "x"; }},
      {"grant note", [&](UpsState& state) { state.units[0].grants[0].note = detail + "x"; }},
      {"load",
       [&](UpsState& state) { state.units[0].obligations[0].load = id_of<LoadId>(name + "x"); }},
      {"key",
       [&](UpsState& state) {
         state.attempts[1].key = id_of<IdempotencyKey>(std::string(65, 'k'));
         state.idempotency.erase(state.idempotency.begin() + 1);
       }},
      {"binding key",
       [&](UpsState& state) {
         state.idempotency[1].key = id_of<IdempotencyKey>(std::string(65, 'k'));
         state.attempts[1].key = state.idempotency[1].key;
       }},
      {"logged key",
       [&](UpsState& state) {
         state.commit_log.back().key = id_of<IdempotencyKey>(std::string(65, 'k'));
       }},
      {"acknowledgement", [&](UpsState& state) { state.attempts[1].ack_detail = detail + "x"; }},
      {"refusal", [&](UpsState& state) { state.attempts[0].refusal->detail = detail + "x"; }},
      {"adapter",
       [&](UpsState& state) { state.attempts[1].adapter = id_of<AdapterId>(name + "x"); }},
      {"terminal", [&](UpsState& state) { state.attempts[1].terminal_detail = detail + "x"; }}};
  for (const Named& item : beyond) {
    const Status status = place.commit_and_read(item);
    UC_CHECK_MSG(status.code() == StatusCode::LimitExceeded, item.name + ": " + status.to_string());
  }
  const std::vector<Named> foreign = {
      {"cut character", [&](UpsState& state) { state.units[0].label = "\xF0\x9F\x94"; }},
      {"control character", [&](UpsState& state) { state.units[0].registration_note = "a\nb"; }},
      {"zero byte",
       [&](UpsState& state) { state.units[0].grants[0].note = std::string("a\0b", 3); }}};
  for (const Named& item : foreign) {
    const Status status = place.commit_and_read(item);
    UC_CHECK_MSG(status.code() == StatusCode::InvalidArgument,
                 item.name + ": " + status.to_string());
  }
}

UC_TEST(contract_payload, text_bound_of_four_gigabytes_and_more_does_not_wrap) {
  if constexpr (sizeof(std::size_t) > 4) {
    for (const std::uint64_t bound : {std::uint64_t{0xFFFFFFFFu}, std::uint64_t{0x100000000u},
                                      std::uint64_t{0x100000010u}, kCountMax}) {
      ResourceLimits limits;
      limits.max_identifier_bytes = static_cast<std::size_t>(bound);
      limits.max_label_bytes = static_cast<std::size_t>(bound);
      limits.max_detail_bytes = static_cast<std::size_t>(bound);
      limits.max_idempotency_key_bytes = static_cast<std::size_t>(bound);
      UpsState state = sample_state();
      state.units[0].label = std::string(3000, 'l');
      state.units[0].registration_note = std::string(3000, 'n');
      state.attempts[0].key = id_of<IdempotencyKey>(std::string(3000, 'k'));
      state.idempotency[0].key = state.attempts[0].key;
      UC_CHECK_MSG(refused_or_read_back_equal(state, limits, std::to_string(bound)),
                   "refused under a bound of " + std::to_string(bound));
    }
  }
}

UC_TEST(contract_payload, collection_at_its_bound_keeps_its_oldest_and_newest_entry) {
  const UpsState state = sample_state();
  ResourceLimits limits;
  limits.max_ups_units = state.units.size();
  limits.max_obligations_per_ups = state.units[0].obligations.size();
  limits.max_grants_per_ups = state.units[0].grants.size();
  limits.max_attempt_journal = state.attempts.size();
  limits.max_idempotency_records = state.idempotency.size();
  limits.max_commit_log = state.commit_log.size();
  UC_CHECK(refused_or_read_back_equal(state, limits, "all at their bounds"));
  const auto bytes = UC_REQUIRE_OK(encode_canonical_state(state, limits));
  const std::vector<std::size_t ResourceLimits::*> bounds = {
      &ResourceLimits::max_ups_units,           &ResourceLimits::max_obligations_per_ups,
      &ResourceLimits::max_grants_per_ups,      &ResourceLimits::max_attempt_journal,
      &ResourceLimits::max_idempotency_records, &ResourceLimits::max_commit_log};
  for (std::size_t index = 0; index < bounds.size(); ++index) {
    ResourceLimits smaller = limits;
    smaller.*bounds[index] -= 1;
    UC_CHECK_EQ(encode_canonical_state(state, smaller).status().code(), StatusCode::LimitExceeded);
    UC_CHECK_EQ(detail::decode_state(bytes, smaller).status().code(), StatusCode::LimitExceeded);
  }
}

UC_TEST(contract_payload, counters_and_instants_at_their_ends_are_read_back) {
  UpsState state = sample_state();
  state.generation = StoreGeneration{kCountMax};
  state.commit_log.back().generation = state.generation;
  state.commit_log.back().revision = StateRevision{kCountMax};
  state.commit_log.back().at = Tick{kInstantMax};
  state.epoch = ControlEpoch{kCountMax};
  state.incarnation = Incarnation{kCountMax};
  state.created_at = Tick{kInstantMax};
  state.updated_at = Tick{kInstantMax};
  state.revalidated_at = Tick{kInstantMax};
  state.operation_count = kCountMax;
  UpsRecord& unit = state.units[0];
  unit.hardware = HardwareGeneration{0xFFFFFFFFu};
  unit.revision = StateRevision{kCountMax};
  unit.state_since = Tick{kInstantMax};
  unit.registered_at = Tick{kInstantMax};
  unit.last_verified_at = Tick{kInstantMax};
  unit.observation->revision = SourceRevision{kCountMax};
  unit.observation->observed_at = Tick{kInstantMax};
  unit.observation->received_at = Tick{1};
  unit.reserve_policy.max_evidence_age = TickSpan{0};
  unit.reserve_policy.max_future_skew = TickSpan{0};
  unit.obligations[0].asserted_at = Tick{kInstantMax - 1};
  unit.obligations[0].expires_at = Tick{kInstantMax};
  unit.obligations[1].released_at = Tick{kInstantMax};
  unit.obligations[1].revision = ObligationRevision{kCountMax};
  unit.grants[0].issued_at = Tick{1};
  unit.grants[0].expires_at = Tick{2};
  unit.grants[1].revoked_at = Tick{kInstantMax};
  unit.grants[1].revision = GrantRevision{kCountMax};
  state.attempts.back().id = AttemptId{kCountMax};
  state.idempotency.back().attempt = AttemptId{kCountMax};
  state.idempotency.back().plan_digest = kCountMax;
  state.attempts.back().plan_digest = kCountMax;
  state.idempotency.back().recorded_at = Tick{kInstantMax};
  state.units[1].in_flight = AttemptId{kCountMax};
  state.last_attempt = AttemptId{kCountMax};
  state.attempts[1].planned_revision = StateRevision{kCountMax};
  state.attempts[1].plan_digest = 0;
  state.idempotency[1].plan_digest = 0;
  state.attempts[1].verification_rounds = 0xFFFFFFFFu;
  state.attempts[1].verified_at = Tick{kInstantMax};
  UC_CHECK(refused_or_read_back_equal(state, ResourceLimits::defaults(), "ends"));
}

UC_TEST(contract_payload, random_state_is_refused_or_read_back_equal) {
  std::mt19937_64 random(2350235);
  const auto pick = [&random](std::uint64_t count) { return random() % count; };
  const auto instant = [&] {
    const std::int64_t values[] = {kInstantMin, -1, 0, 1, 1600, 4100, kInstantMax - 1, kInstantMax};
    return Tick{values[pick(8)]};
  };
  const auto text = [&](std::size_t bound) {
    const std::string values[] = {"",
                                  "plain",
                                  "\xC3\xBC",
                                  "\xF4\x8F\xBF\xBF",
                                  std::string(bound, 'b'),
                                  std::string(bound + 1, 'b'),
                                  "\xC3",
                                  "tab\t",
                                  std::string("a\0b", 3)};
    return values[pick(9)];
  };
  const auto name = [&]() -> std::string {
    const std::string values[] = {"a", "zz", std::string(64, 'i'), std::string(65, 'i'),
                                  std::string(128, 'i'), std::string(129, 'i')};
    return values[pick(6)];
  };
  const auto low = [&] { return static_cast<unsigned>(pick(20) == 0 ? 255 : pick(15)); };
  const auto counter = [&]() -> std::uint64_t {
    const std::uint64_t values[] = {0, 1, 41, kCountMax};
    return values[pick(4)];
  };
  const auto quantity = [&] {
    const std::int64_t values[] = {-1, 0, 1, 10000, 10001, 1'000'000'000'000'000, kInstantMax};
    return ReserveQuantity{static_cast<ReserveUnit>(pick(7)), values[pick(7)]};
  };
  const std::vector<Change> changes = {
      [&](UpsState& state) { state.created_at = instant(); },
      [&](UpsState& state) { state.updated_at = instant(); },
      [&](UpsState& state) { state.revalidated_at = instant(); },
      [&](UpsState& state) { state.last_attempt = AttemptId{counter()}; },
      [&](UpsState& state) { state.units[0].label = text(256); },
      [&](UpsState& state) { state.units[0].registration_note = text(512); },
      [&](UpsState& state) { state.units[0].id = id_of<UpsId>(name()); },
      [&](UpsState& state) { state.units[0].id = UpsId{}; },
      [&](UpsState& state) { state.units[1].lifecycle = static_cast<LifecycleState>(low()); },
      [&](UpsState& state) { state.units[1].operating = static_cast<OperatingState>(low()); },
      [&](UpsState& state) { state.units[1].basis = static_cast<StateBasis>(low()); },
      [&](UpsState& state) { state.units[1].in_flight = AttemptId{counter()}; },
      [&](UpsState& state) { state.units[1].in_flight.reset(); },
      [&](UpsState& state) { state.units[1].last_verified_at = instant(); },
      [&](UpsState& state) { state.units[1].reserve_policy.discharge_floor = quantity(); },
      [&](UpsState& state) {
        state.units[1].reserve_policy.max_evidence_age = TickSpan{instant().value()};
      },
      [&](UpsState& state) {
        state.units[1].reserve_policy.minimum_quality = static_cast<EvidenceQuality>(low());
      },
      [&](UpsState& state) { state.units[0].observation->evidence = EvidenceId{}; },
      [&](UpsState& state) { state.units[0].observation->observed_at = instant(); },
      [&](UpsState& state) { state.units[0].observation->contradiction_detail = text(512); },
      [&](UpsState& state) { state.units[0].observation->battery.reserve.quantity = quantity(); },
      [&](UpsState& state) {
        state.units[0].observation->battery.state_of_charge.unknown_reason =
            static_cast<UnknownReason>(low());
      },
      [&](UpsState& state) {
        state.units[0].observation->battery.state_of_charge.quantity = quantity();
      },
      [&](UpsState& state) { state.units[0].obligations[pick(3)].expires_at = instant(); },
      [&](UpsState& state) { state.units[0].obligations[pick(3)].released_at = instant(); },
      [&](UpsState& state) { state.units[0].obligations[pick(3)].released_at.reset(); },
      [&](UpsState& state) { state.units[0].obligations[pick(3)].released_by = AuthorityRef{}; },
      [&](UpsState& state) { state.units[0].obligations[pick(3)].released_by.reset(); },
      [&](UpsState& state) {
        state.units[0].obligations[pick(3)].released_by = id_of<AuthorityRef>(name());
      },
      [&](UpsState& state) {
        state.units[0].obligations[pick(3)].state = static_cast<ObligationState>(low());
      },
      [&](UpsState& state) { state.units[0].obligations[pick(3)].release_reason = text(512); },
      [&](UpsState& state) { std::swap(state.units[0].obligations[0], state.units[0].obligations[1]); },
      [&](UpsState& state) { state.units[0].grants[pick(2)].expires_at = instant(); },
      [&](UpsState& state) { state.units[0].grants[pick(2)].revoked_at = instant(); },
      [&](UpsState& state) { state.units[0].grants[pick(2)].revoked_at.reset(); },
      [&](UpsState& state) { state.units[0].grants[pick(2)].revoked_by = AuthorityRef{}; },
      [&](UpsState& state) { state.units[0].grants[pick(2)].reserve_floor = quantity(); },
      [&](UpsState& state) { state.units[0].grants[pick(2)].note = text(512); },
      [&](UpsState& state) { state.attempts[pick(6)].key = IdempotencyKey{}; },
      [&](UpsState& state) { state.attempts[pick(6)].key = id_of<IdempotencyKey>(name()); },
      [&](UpsState& state) {
        state.attempts[pick(6)].parameters.asserted_target = static_cast<OperatingState>(low());
      },
      [&](UpsState& state) {
        state.attempts[pick(6)].parameters.reserve_requirement = ReserveRequirement{quantity()};
      },
      [&](UpsState& state) {
        state.attempts[pick(6)].parameters.verification_dwell = TickSpan{instant().value()};
      },
      [&](UpsState& state) { state.attempts[pick(6)].submitted_at = instant(); },
      [&](UpsState& state) { state.attempts[pick(6)].phase = static_cast<AttemptPhase>(low()); },
      [&](UpsState& state) {
        state.attempts[pick(6)].refusal =
            RefusalRecord{static_cast<RefusalCode>(pick(40)), text(512)};
      },
      [&](UpsState& state) { state.attempts[pick(6)].ack = static_cast<AckOutcome>(low()); },
      [&](UpsState& state) { state.attempts[pick(6)].ack_detail = text(512); },
      [&](UpsState& state) { state.attempts[pick(6)].acknowledged_at = instant(); },
      [&](UpsState& state) { state.attempts[pick(6)].observed_at = instant(); },
      [&](UpsState& state) { state.attempts[pick(6)].verified_at = instant(); },
      [&](UpsState& state) { state.attempts[pick(6)].verification_evidence = EvidenceId{}; },
      [&](UpsState& state) { state.attempts[pick(6)].verification_evidence.reset(); },
      [&](UpsState& state) { state.attempts[pick(6)].adapter = AdapterId{}; },
      [&](UpsState& state) { state.attempts[pick(6)].terminal_detail = text(512); },
      [&](UpsState& state) { state.attempts[pick(6)].planned_revision = StateRevision{counter()}; },
      [&](UpsState& state) { state.idempotency[pick(3)].key = IdempotencyKey{}; },
      [&](UpsState& state) { state.idempotency[pick(3)].key = id_of<IdempotencyKey>(name()); },
      [&](UpsState& state) { state.idempotency[pick(3)].attempt = AttemptId{counter()}; },
      [&](UpsState& state) { state.idempotency[pick(3)].recorded_at = instant(); },
      [&](UpsState& state) { state.commit_log[pick(2)].at = instant(); },
      [&](UpsState& state) { state.commit_log[pick(2)].key = IdempotencyKey{}; },
      [&](UpsState& state) { state.commit_log[pick(2)].ups = id_of<UpsId>(name()); },
      [&](UpsState& state) {
        state.commit_log[pick(2)].operation = static_cast<OperationKind>(pick(20));
      },
      [&](UpsState& state) { state.generation = StoreGeneration{counter()}; }};
  const int rounds = kFullRounds ? 20000 : 1500;
  int accepted = 0;
  for (int round = 0; round < rounds; ++round) {
    UpsState state = sample_state();
    std::string name_of_round = "round " + std::to_string(round) + ":";
    for (std::uint64_t left = 1 + pick(3); left > 0; --left) {
      const std::uint64_t index = pick(changes.size());
      name_of_round += " " + std::to_string(index);
      changes[index](state);
    }
    if (refused_or_read_back_equal(state, ResourceLimits::defaults(), name_of_round)) {
      ++accepted;
    }
  }
  UC_CHECK_MSG(accepted > rounds / 10 && accepted < rounds, std::to_string(accepted));
}

UC_TEST(contract_payload, plan_fingerprint_covers_the_intent_and_nothing_else) {
  Fixture fixture("contract-payload-fingerprint");
  UC_REQUIRE(fixture.build());
  ControlCommand command =
      fixture.command(CommandKind::EnterStaticBypass, "key-1", Tick{1100}, "test-authority");
  command.parameters.asserted_target = OperatingState::StaticBypass;
  command.parameters.reserve_requirement =
      ReserveRequirement{ReserveQuantity{ReserveUnit::Seconds, 60}};
  command.parameters.verification_dwell = TickSpan{5};
  const AttemptRecord first = UC_REQUIRE_OK(fixture.engine->submit(command));
  UC_CHECK_EQ(first.plan_digest, fingerprint_of(command));
  const auto generation = fixture.engine->info().generation;

  const std::vector<std::function<void(ControlCommand&)>> fences = {
      [](ControlCommand& retry) { retry.now = Tick{9999}; },
      [](ControlCommand& retry) { retry.authority.epoch = ControlEpoch{12}; },
      [](ControlCommand& retry) { retry.authority.incarnation = Incarnation{12}; },
      [](ControlCommand& retry) { retry.ref.revision = StateRevision{77}; }};
  for (std::size_t index = 0; index < fences.size(); ++index) {
    ControlCommand retry = command;
    fences[index](retry);
    const auto again = fixture.engine->submit(retry);
    UC_CHECK_MSG(again.ok() && again.value().id == first.id,
                 "fence " + std::to_string(index) + ": " + again.status().to_string());
  }

  const std::vector<std::function<void(ControlCommand&)>> intents = {
      [](ControlCommand& other) {
        other.kind = CommandKind::EnterMaintenanceBypass;
        other.parameters.asserted_target.reset();
      },
      [](ControlCommand& other) { other.ref.ups = id_of<UpsId>("ups-under-tes"); },
      [](ControlCommand& other) { other.ref.hardware = HardwareGeneration{2}; },
      [](ControlCommand& other) { other.parameters.asserted_target.reset(); },
      [](ControlCommand& other) { other.parameters.reserve_requirement.reset(); },
      [](ControlCommand& other) { other.parameters.reserve_requirement->minimum.value = 61; },
      [](ControlCommand& other) {
        other.parameters.reserve_requirement->minimum.unit = ReserveUnit::WattHours;
      },
      [](ControlCommand& other) { other.parameters.verification_dwell = TickSpan{6}; },
      [](ControlCommand& other) { other.authority_ref.reset(); },
      [](ControlCommand& other) { other.authority_ref = id_of<AuthorityRef>("test-authorit"); }};
  for (std::size_t index = 0; index < intents.size(); ++index) {
    ControlCommand other = command;
    intents[index](other);
    UC_CHECK_NE(fingerprint_of(other), first.plan_digest);
    const Status status = fixture.engine->submit(other).status();
    UC_CHECK_MSG(status.code() == StatusCode::IdempotencyConflict,
                 "intent " + std::to_string(index) + ": " + status.to_string());
  }
  UC_CHECK_EQ(fixture.engine->info().generation, generation);
}
