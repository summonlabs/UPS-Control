// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Summon Software Labs.

// The bytes of docs/persistence-format.md: the head marker and the canonical state, written a
// second time from the document and compared with the library, and forged field by field.

#include "test_harness.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "contract/sample_state.hpp"
#include "detail/codec.hpp"
#include "detail/crc32c.hpp"
#include "detail/digest.hpp"
#include "detail/serialization.hpp"
#include "ups_control/state.hpp"

using namespace ups_control;
using namespace uc_test;

namespace {

using Bytes = std::vector<std::byte>;

// CRC-32C bit by bit, from its definition.
std::uint32_t plain_crc32c(std::span<const std::byte> data) {
  std::uint32_t crc = 0xFFFFFFFFu;
  for (const std::byte value : data) {
    crc ^= std::to_integer<std::uint32_t>(value);
    for (int bit = 0; bit < 8; ++bit) {
      crc = (crc & 1u) != 0u ? (crc >> 1) ^ 0x82F63B78u : crc >> 1;
    }
  }
  return ~crc;
}

void put(Bytes& bytes, std::size_t at, std::size_t width, std::uint64_t value) {
  for (std::size_t index = 0; index < width; ++index) {
    bytes[at + index] = static_cast<std::byte>((value >> (8 * index)) & 0xFFu);
  }
}

Bytes bytes_of(std::string_view text) {
  Bytes bytes;
  for (const char character : text) {
    bytes.push_back(static_cast<std::byte>(static_cast<unsigned char>(character)));
  }
  return bytes;
}

// ---------------------------------------------------------------------------
// Head marker
// ---------------------------------------------------------------------------

detail::HeadRecord sample_head() {
  detail::HeadRecord head;
  head.identity = StoreIdentity::from_components(0x1112131415161718ull, 0x2122232425262728ull).value();
  head.generation = StoreGeneration{0x3132333435363738ull};
  head.epoch = ControlEpoch{0x4142434445464748ull};
  head.incarnation = Incarnation{0x5152535455565758ull};
  head.payload_bytes = 0x6162636465666768ull;
  head.payload_crc32c = 0x71727374u;
  head.path_crc32c = 0x81828384u;
  head.head_sequence = 0x9192939495969798ull;
  head.committed_at = Tick{0x2132435465768798ll};
  head.created_at = Tick{0x3141516171819101ll};
  return head;
}

// The table "Head marker (128 bytes)".
Bytes head_from_the_table() {
  Bytes bytes(128, std::byte{0});
  const std::string magic = "UPSCHD01";
  for (std::size_t index = 0; index < magic.size(); ++index) {
    bytes[index] = static_cast<std::byte>(magic[index]);
  }
  put(bytes, 8, 4, 1);
  put(bytes, 12, 4, 0x01020304u);
  put(bytes, 16, 8, 0x1112131415161718ull);
  put(bytes, 24, 8, 0x2122232425262728ull);
  put(bytes, 32, 8, 0x3132333435363738ull);
  put(bytes, 40, 8, 0x4142434445464748ull);
  put(bytes, 48, 8, 0x5152535455565758ull);
  put(bytes, 56, 8, 0x6162636465666768ull);
  put(bytes, 64, 4, 0x71727374u);
  put(bytes, 68, 4, 0x81828384u);
  put(bytes, 72, 8, 0x9192939495969798ull);
  put(bytes, 80, 8, 0x2132435465768798ull);
  put(bytes, 88, 8, 0x3141516171819101ull);
  put(bytes, 120, 4, 1);
  put(bytes, 124, 4, plain_crc32c(std::span<const std::byte>(bytes).first(124)));
  return bytes;
}

StatusCode forged_head(std::size_t at, std::size_t width, std::uint64_t value) {
  Bytes bytes = head_from_the_table();
  put(bytes, at, width, value);
  put(bytes, 124, 4, plain_crc32c(std::span<const std::byte>(bytes).first(124)));
  return detail::decode_head(bytes).status().code();
}

// ---------------------------------------------------------------------------
// Canonical state
// ---------------------------------------------------------------------------

enum class Kind { Enumerator, Flag, Instant, Span, Length, Count, Number };

struct Mark {
  std::string name;
  std::size_t at = 0;
  Kind kind = Kind::Number;
  std::uint64_t lowest = 0;
  std::uint64_t highest = 0;
};

// A second encoder, written from the document. It remembers where every field lies.
class Paper {
 public:
  Bytes bytes;
  std::vector<Mark> marks;

  void number(const std::string& name, std::size_t width, std::uint64_t value) {
    marks.push_back(Mark{name, bytes.size(), Kind::Number, 0, 0});
    append(width, value);
  }
  void enumerator(const std::string& name, unsigned value, std::uint64_t lowest,
                  std::uint64_t highest) {
    marks.push_back(Mark{name, bytes.size(), Kind::Enumerator, lowest, highest});
    append(1, value);
  }
  void flag(const std::string& name, bool value) {
    marks.push_back(Mark{name, bytes.size(), Kind::Flag, 0, 1});
    append(1, value ? 1u : 0u);
  }
  void instant(const std::string& name, Tick value) {
    marks.push_back(Mark{name, bytes.size(), Kind::Instant, 0, 0});
    append(8, static_cast<std::uint64_t>(value.value()));
  }
  void span(const std::string& name, TickSpan value) {
    marks.push_back(Mark{name, bytes.size(), Kind::Span, 0, 0});
    append(8, static_cast<std::uint64_t>(value.value()));
  }
  void text(const std::string& name, const std::string& value, std::size_t bound) {
    marks.push_back(Mark{name, bytes.size(), Kind::Length, 0, bound});
    append(4, value.size());
    const Bytes content = bytes_of(value);
    bytes.insert(bytes.end(), content.begin(), content.end());
  }
  void count(const std::string& name, std::size_t value, std::size_t bound) {
    marks.push_back(Mark{name, bytes.size(), Kind::Count, 0, bound});
    append(4, value);
  }

 private:
  void append(std::size_t width, std::uint64_t value) {
    bytes.resize(bytes.size() + width);
    put(bytes, bytes.size() - width, width, value);
  }
};

template <typename Enum>
unsigned raw(Enum value) {
  return static_cast<unsigned>(value);
}

void write_quantity(Paper& paper, const std::string& name,
                    const std::optional<ReserveQuantity>& quantity) {
  paper.flag(name + " present", quantity.has_value());
  if (quantity.has_value()) {
    paper.enumerator(name + " unit", raw(quantity->unit), 1, 5);
  } else {
    paper.number(name + " unit", 1, 0);
  }
  paper.number(name + " value", 8,
               quantity.has_value() ? static_cast<std::uint64_t>(quantity->value) : 0u);
}

void write_reserve(Paper& paper, const std::string& name, const ReserveObservation& reserve) {
  paper.enumerator(name + " state", raw(reserve.state), 1, 2);
  paper.enumerator(name + " unit", raw(reserve.quantity.unit), 1, 5);
  paper.number(name + " value", 8, static_cast<std::uint64_t>(reserve.quantity.value));
  paper.enumerator(name + " reason", raw(reserve.unknown_reason), 0, 7);
  paper.enumerator(name + " quality", raw(reserve.quality), 0, 3);
}

void write_observation(Paper& paper, const ObservationRecord& observation) {
  paper.text("evidence", observation.evidence.value(), 128);
  paper.text("source", observation.source.value(), 128);
  paper.enumerator("provenance", raw(observation.provenance), 0, 4);
  paper.number("source revision", 8, observation.revision.value());
  paper.instant("observed at", observation.observed_at);
  paper.instant("received at", observation.received_at);
  paper.enumerator("observed operating", raw(observation.operating), 0, 12);
  paper.enumerator("bypass kind", raw(observation.transfer.bypass_kind), 0, 3);
  paper.enumerator("bypass available", raw(observation.transfer.bypass_available), 0, 2);
  paper.enumerator("bypass qualified", raw(observation.transfer.bypass_qualified), 0, 2);
  paper.enumerator("output synchronized", raw(observation.transfer.output_synchronized), 0, 2);
  paper.enumerator("transfer ready", raw(observation.transfer.transfer_ready), 0, 2);
  paper.enumerator("battery ready", raw(observation.transfer.battery_ready), 0, 2);
  paper.enumerator("recharge", raw(observation.capability.recharge_enabled), 0, 2);
  paper.enumerator("discharge", raw(observation.capability.discharge_enabled), 0, 2);
  write_reserve(paper, "reserve", observation.battery.reserve);
  write_reserve(paper, "state of charge", observation.battery.state_of_charge);
  paper.enumerator("activity", raw(observation.battery.activity), 0, 4);
  paper.enumerator("charge inhibited", raw(observation.battery.charge_inhibited), 0, 2);
  paper.enumerator("discharge inhibited", raw(observation.battery.discharge_inhibited), 0, 2);
  paper.enumerator("fault present", raw(observation.fault_present), 0, 2);
  paper.flag("contradictory", observation.contradictory);
  paper.text("contradiction detail", observation.contradiction_detail, 512);
}

void write_obligation(Paper& paper, const ProtectedLoadObligation& obligation) {
  paper.text("obligation ref", obligation.ref.value(), 128);
  paper.text("obligation load", obligation.load.value(), 128);
  paper.enumerator("obligation tier", raw(obligation.tier), 1, 4);
  paper.enumerator("obligation protection", raw(obligation.protection), 1, 3);
  paper.text("obligation authority", obligation.asserted_by.value(), 128);
  paper.number("obligation epoch", 8, obligation.epoch.value());
  paper.number("obligation incarnation", 8, obligation.incarnation.value());
  paper.instant("obligation asserted at", obligation.asserted_at);
  paper.flag("obligation expires", obligation.expires_at.has_value());
  paper.instant("obligation expires at", obligation.expires_at.value_or(Tick{0}));
  paper.enumerator("obligation state", raw(obligation.state), 1, 3);
  paper.flag("obligation released", obligation.released_by.has_value());
  paper.text("obligation released by", obligation.released_by.value_or(AuthorityRef{}).value(), 128);
  paper.instant("obligation released at", obligation.released_at.value_or(Tick{0}));
  paper.text("obligation reason", obligation.release_reason, 512);
  paper.number("obligation revision", 8, obligation.revision.value());
}

void write_grant(Paper& paper, const AuthorityGrant& grant) {
  paper.text("grant ref", grant.ref.value(), 128);
  paper.enumerator("grant scope", raw(grant.scope), 1, 8);
  paper.text("grant authority", grant.granted_by.value(), 128);
  paper.number("grant epoch", 8, grant.epoch.value());
  paper.number("grant incarnation", 8, grant.incarnation.value());
  paper.instant("grant issued at", grant.issued_at);
  paper.flag("grant expires", grant.expires_at.has_value());
  paper.instant("grant expires at", grant.expires_at.value_or(Tick{0}));
  paper.flag("grant allowed", grant.allowed);
  write_quantity(paper, "grant floor", grant.reserve_floor);
  paper.flag("grant revoked", grant.revoked_by.has_value());
  paper.text("grant revoked by", grant.revoked_by.value_or(AuthorityRef{}).value(), 128);
  paper.instant("grant revoked at", grant.revoked_at.value_or(Tick{0}));
  paper.text("grant note", grant.note, 512);
  paper.number("grant revision", 8, grant.revision.value());
}

void write_unit(Paper& paper, const UpsRecord& unit) {
  paper.text("unit id", unit.id.value(), 128);
  paper.text("unit label", unit.label, 256);
  paper.number("unit hardware", 4, unit.hardware.value());
  paper.enumerator("unit lifecycle", raw(unit.lifecycle), 1, 8);
  paper.enumerator("unit operating", raw(unit.operating), 0, 12);
  paper.enumerator("unit basis", raw(unit.basis), 1, 4);
  paper.number("unit revision", 8, unit.revision.value());
  paper.instant("unit state since", unit.state_since);
  paper.instant("unit registered at", unit.registered_at);
  paper.text("unit note", unit.registration_note, 512);
  paper.flag("unit observed", unit.observation.has_value());
  if (unit.observation.has_value()) {
    write_observation(paper, unit.observation.value());
  }
  write_quantity(paper, "policy floor", unit.reserve_policy.discharge_floor);
  paper.span("policy age", unit.reserve_policy.max_evidence_age);
  paper.span("policy skew", unit.reserve_policy.max_future_skew);
  paper.enumerator("policy quality", raw(unit.reserve_policy.minimum_quality), 0, 3);
  paper.count("obligation count", unit.obligations.size(), 4096);
  for (const ProtectedLoadObligation& obligation : unit.obligations) {
    write_obligation(paper, obligation);
  }
  paper.count("grant count", unit.grants.size(), 512);
  for (const AuthorityGrant& grant : unit.grants) {
    write_grant(paper, grant);
  }
  paper.flag("unit in flight", unit.in_flight.has_value());
  paper.number("unit attempt", 8, unit.in_flight.value_or(AttemptId{0}).value());
  paper.instant("unit last verified at", unit.last_verified_at);
}

void write_attempt(Paper& paper, const AttemptRecord& attempt) {
  paper.number("attempt id", 8, attempt.id.value());
  paper.text("attempt key", attempt.key.value(), 64);
  paper.text("attempt unit", attempt.ups.value(), 128);
  paper.number("attempt hardware", 4, attempt.hardware.value());
  paper.number("attempt epoch", 8, attempt.epoch.value());
  paper.number("attempt incarnation", 8, attempt.incarnation.value());
  paper.number("attempt revision", 8, attempt.planned_revision.value());
  paper.enumerator("attempt command", raw(attempt.command), 1, 14);
  paper.flag("attempt asserts a target", attempt.parameters.asserted_target.has_value());
  if (attempt.parameters.asserted_target.has_value()) {
    paper.enumerator("attempt asserted target", raw(attempt.parameters.asserted_target.value()), 1,
                     12);
  } else {
    paper.number("attempt asserted target", 1, 0);
  }
  std::optional<ReserveQuantity> minimum;
  if (attempt.parameters.reserve_requirement.has_value()) {
    minimum = attempt.parameters.reserve_requirement->minimum;
  }
  write_quantity(paper, "attempt reserve", minimum);
  paper.span("attempt dwell", attempt.parameters.verification_dwell);
  paper.enumerator("attempt target", raw(attempt.target), 0, 12);
  paper.instant("attempt submitted at", attempt.submitted_at);
  paper.enumerator("attempt phase", raw(attempt.phase), 1, 8);
  paper.number("attempt plan digest", 8, attempt.plan_digest);
  const RefusalRecord refusal = attempt.refusal.value_or(RefusalRecord{RefusalCode::None, ""});
  paper.flag("attempt refused", attempt.refusal.has_value());
  paper.enumerator("attempt refusal", raw(refusal.code), 0, 36);
  paper.text("attempt refusal detail", refusal.detail, 512);
  paper.enumerator("attempt ack", raw(attempt.ack), 0, 5);
  paper.text("attempt ack detail", attempt.ack_detail, 512);
  paper.instant("attempt acknowledged at", attempt.acknowledged_at);
  paper.enumerator("attempt observed", raw(attempt.observed), 0, 4);
  paper.instant("attempt observed at", attempt.observed_at);
  paper.enumerator("attempt observed state", raw(attempt.observed_state), 0, 12);
  paper.enumerator("attempt recharge", raw(attempt.observed_capability.recharge_enabled), 0, 2);
  paper.enumerator("attempt discharge", raw(attempt.observed_capability.discharge_enabled), 0, 2);
  paper.enumerator("attempt verification", raw(attempt.verification), 0, 4);
  paper.text("attempt verification detail", attempt.verification_detail, 512);
  paper.instant("attempt verified at", attempt.verified_at);
  paper.flag("attempt has evidence", attempt.verification_evidence.has_value());
  paper.text("attempt evidence", attempt.verification_evidence.value_or(EvidenceId{}).value(), 128);
  paper.number("attempt rounds", 4, attempt.verification_rounds);
  paper.enumerator("attempt evidence class", raw(attempt.evidence), 0, 2);
  paper.text("attempt adapter", attempt.adapter.value(), 128);
  paper.text("attempt terminal detail", attempt.terminal_detail, 512);
}

Paper state_from_the_document(const UpsState& state) {
  Paper paper;
  paper.number("format version", 4, 1);
  paper.number("byte order", 4, 0x01020304u);
  paper.number("generation", 8, state.generation.value());
  paper.number("epoch", 8, state.epoch.value());
  paper.number("incarnation", 8, state.incarnation.value());
  paper.instant("created at", state.created_at);
  paper.instant("updated at", state.updated_at);
  paper.instant("revalidated at", state.revalidated_at);
  paper.number("last attempt", 8, state.last_attempt.value());
  paper.number("operation count", 8, state.operation_count);
  paper.count("unit count", state.units.size(), 20000);
  for (const UpsRecord& unit : state.units) {
    write_unit(paper, unit);
  }
  paper.count("attempt count", state.attempts.size(), 20000);
  for (const AttemptRecord& attempt : state.attempts) {
    write_attempt(paper, attempt);
  }
  paper.count("idempotency count", state.idempotency.size(), 20000);
  for (const IdempotencyEntry& entry : state.idempotency) {
    paper.text("binding key", entry.key.value(), 64);
    paper.number("binding attempt", 8, entry.attempt.value());
    paper.number("binding digest", 8, entry.plan_digest);
    paper.instant("binding recorded at", entry.recorded_at);
  }
  paper.count("commit count", state.commit_log.size(), 4096);
  for (const CommitLogEntry& entry : state.commit_log) {
    paper.number("commit generation", 8, entry.generation.value());
    paper.number("commit attempt", 8, entry.attempt.value());
    paper.text("commit key", entry.key.value(), 64);
    paper.enumerator("commit operation", raw(entry.operation), 0, 17);
    paper.text("commit unit", entry.ups.value(), 128);
    paper.number("commit revision", 8, entry.revision.value());
    paper.instant("commit at", entry.at);
  }
  return paper;
}

Status decoded(const Bytes& bytes, const ResourceLimits& limits = ResourceLimits::defaults()) {
  return detail::decode_state(bytes, limits).status();
}

// Forges one value into every field of a kind and expects the given refusal.
void every_field_refuses(Kind kind, std::size_t width, std::uint64_t value, StatusCode expected) {
  const Paper paper = state_from_the_document(sample_state());
  std::size_t looked_at = 0;
  for (const Mark& mark : paper.marks) {
    if (mark.kind != kind) {
      continue;
    }
    ++looked_at;
    Bytes bytes = paper.bytes;
    put(bytes, mark.at, width, value);
    const Status status = decoded(bytes);
    UC_CHECK_MSG(status.code() == expected, mark.name + " at " + std::to_string(mark.at) +
                                                " with " + std::to_string(value) + ": " +
                                                status.to_string());
  }
  UC_CHECK(looked_at > 0);
}

}  // namespace

UC_TEST(contract_layout, head_marker_lies_where_the_table_says) {
  const Bytes expected = head_from_the_table();
  const Bytes written = UC_REQUIRE_OK(detail::encode_head(sample_head()));
  UC_CHECK_EQ(written.size(), std::size_t{128});
  UC_CHECK(written == expected);
  const detail::HeadRecord read = UC_REQUIRE_OK(detail::decode_head(expected));
  const detail::HeadRecord head = sample_head();
  UC_CHECK_EQ(read.identity, head.identity);
  UC_CHECK_EQ(read.generation, head.generation);
  UC_CHECK_EQ(read.epoch, head.epoch);
  UC_CHECK_EQ(read.incarnation, head.incarnation);
  UC_CHECK_EQ(read.payload_bytes, head.payload_bytes);
  UC_CHECK_EQ(read.payload_crc32c, head.payload_crc32c);
  UC_CHECK_EQ(read.path_crc32c, head.path_crc32c);
  UC_CHECK_EQ(read.head_sequence, head.head_sequence);
  UC_CHECK_EQ(read.committed_at, head.committed_at);
  UC_CHECK_EQ(read.created_at, head.created_at);
}

UC_TEST(contract_layout, head_marker_refuses_every_forged_field_under_a_right_checksum) {
  UC_CHECK_EQ(forged_head(0, 1, 'V'), StatusCode::Corruption);
  UC_CHECK_EQ(forged_head(7, 1, '2'), StatusCode::Corruption);
  UC_CHECK_EQ(forged_head(8, 4, 2), StatusCode::IncompatibleVersion);
  UC_CHECK_EQ(forged_head(8, 4, 0), StatusCode::IncompatibleVersion);
  UC_CHECK_EQ(forged_head(12, 4, 0x04030201u), StatusCode::EndianMismatch);
  UC_CHECK_EQ(forged_head(32, 8, 0), StatusCode::Corruption);
  UC_CHECK_EQ(forged_head(40, 8, 0), StatusCode::Corruption);
  UC_CHECK_EQ(forged_head(48, 8, 0), StatusCode::Corruption);
  for (std::size_t at = 96; at < 120; ++at) {
    UC_CHECK_EQ(forged_head(at, 1, 1), StatusCode::Corruption);
    UC_CHECK_EQ(forged_head(at, 1, 0x80), StatusCode::Corruption);
  }
  UC_CHECK_EQ(forged_head(120, 4, 2), StatusCode::Corruption);
  UC_CHECK_EQ(forged_head(120, 4, 0), StatusCode::Corruption);
  Bytes nameless = head_from_the_table();
  put(nameless, 16, 8, 0);
  put(nameless, 24, 8, 0);
  put(nameless, 124, 4, plain_crc32c(std::span<const std::byte>(nameless).first(124)));
  UC_CHECK(!detail::decode_head(nameless).ok());
}

UC_TEST(contract_layout, head_marker_refuses_every_flipped_bit_and_every_other_length) {
  const Bytes bytes = head_from_the_table();
  for (std::size_t bit = 0; bit < bytes.size() * 8; ++bit) {
    Bytes flipped = bytes;
    flipped[bit / 8] ^= static_cast<std::byte>(1u << (bit % 8));
    UC_CHECK_MSG(!detail::decode_head(flipped).ok(), "bit " + std::to_string(bit));
  }
  Bytes longer = bytes;
  longer.resize(260);
  for (std::size_t size = 0; size <= longer.size(); ++size) {
    const auto read = detail::decode_head(std::span<const std::byte>(longer).first(size));
    UC_CHECK_MSG(read.ok() == (size == 128), "length " + std::to_string(size));
  }
}

UC_TEST(contract_layout, head_marker_with_a_negative_instant_is_refused) {
  for (const std::size_t at : {std::size_t{80}, std::size_t{88}}) {
    UC_CHECK_EQ(forged_head(at, 8, kCountMax), StatusCode::Corruption);
    UC_CHECK_EQ(forged_head(at, 8, 0x8000000000000000ull), StatusCode::Corruption);
    UC_CHECK_EQ(forged_head(at, 8, 0x7FFFFFFFFFFFFFFFull), StatusCode::Ok);
    UC_CHECK_EQ(forged_head(at, 8, 0), StatusCode::Ok);
  }
}

UC_TEST(contract_layout, head_marker_that_nobody_could_read_is_not_written) {
  detail::HeadRecord head = sample_head();
  head.generation = StoreGeneration{0};
  UC_REQUIRE_STATUS(detail::encode_head(head), StatusCode::InvalidArgument);
  head = sample_head();
  head.epoch = ControlEpoch{0};
  UC_REQUIRE_STATUS(detail::encode_head(head), StatusCode::InvalidArgument);
  head = sample_head();
  head.incarnation = Incarnation{0};
  UC_REQUIRE_STATUS(detail::encode_head(head), StatusCode::InvalidArgument);
  head = sample_head();
  head.identity = StoreIdentity{};
  UC_REQUIRE_STATUS(detail::encode_head(head), StatusCode::InvalidArgument);
}

UC_TEST(contract_layout, state_is_written_field_by_field_as_documented) {
  const UpsState state = sample_state();
  const Paper paper = state_from_the_document(state);
  const Bytes written = UC_REQUIRE_OK(encode_canonical_state(state, ResourceLimits::defaults()));
  UC_CHECK_EQ(written.size(), paper.bytes.size());
  const std::size_t common = std::min(written.size(), paper.bytes.size());
  for (std::size_t at = 0; at < common; ++at) {
    if (written[at] != paper.bytes[at]) {
      std::string field;
      for (const Mark& mark : paper.marks) {
        if (mark.at <= at) {
          field = mark.name;
        }
      }
      UC_CHECK_MSG(false, "byte " + std::to_string(at) + " differs, in " + field);
      break;
    }
  }
  const UpsState read = UC_REQUIRE_OK(detail::decode_state(paper.bytes, ResourceLimits::defaults()));
  UC_CHECK(read == state);
}

UC_TEST(contract_layout, enumerators_and_flags_outside_their_range_are_corruption) {
  const Paper paper = state_from_the_document(sample_state());
  for (const Mark& mark : paper.marks) {
    if (mark.kind != Kind::Enumerator && mark.kind != Kind::Flag) {
      continue;
    }
    const std::uint64_t last = kFullRounds ? 255 : mark.highest + 1;
    for (std::uint64_t value = 0; value <= last; ++value) {
      if (value >= mark.lowest && value <= mark.highest) {
        continue;
      }
      Bytes bytes = paper.bytes;
      put(bytes, mark.at, 1, value);
      const Status status = decoded(bytes);
      UC_CHECK_MSG(status.code() == StatusCode::Corruption,
                   mark.name + " with " + std::to_string(value) + ": " + status.to_string());
    }
  }
}

UC_TEST(contract_layout, negative_instant_in_any_field_is_corruption) {
  every_field_refuses(Kind::Instant, 8, kCountMax, StatusCode::Corruption);
  every_field_refuses(Kind::Instant, 8, 0x8000000000000000ull, StatusCode::Corruption);
}

UC_TEST(contract_layout, negative_duration_in_any_field_is_refused) {
  every_field_refuses(Kind::Span, 8, kCountMax, StatusCode::InvalidArgument);
}

UC_TEST(contract_layout, declared_length_and_count_above_its_bound_is_refused) {
  every_field_refuses(Kind::Length, 4, 0xFFFFFFFFu, StatusCode::LimitExceeded);
  every_field_refuses(Kind::Count, 4, 0xFFFFFFFFu, StatusCode::LimitExceeded);
  const Paper paper = state_from_the_document(sample_state());
  for (const Mark& mark : paper.marks) {
    if (mark.kind != Kind::Length && mark.kind != Kind::Count) {
      continue;
    }
    Bytes bytes = paper.bytes;
    put(bytes, mark.at, 4, mark.highest + 1);
    UC_CHECK_MSG(decoded(bytes).code() == StatusCode::LimitExceeded, mark.name);
  }
}

UC_TEST(contract_layout, count_that_the_bytes_cannot_hold_reserves_no_memory) {
  ResourceLimits limits;
  constexpr std::size_t kAny = (std::numeric_limits<std::size_t>::max)();
  limits.max_ups_units = kAny;
  limits.max_obligations_per_ups = kAny;
  limits.max_grants_per_ups = kAny;
  limits.max_attempt_journal = kAny;
  limits.max_idempotency_records = kAny;
  limits.max_commit_log = kAny;
  const Paper paper = state_from_the_document(sample_state());
  std::size_t looked_at = 0;
  for (const Mark& mark : paper.marks) {
    if (mark.kind != Kind::Count) {
      continue;
    }
    ++looked_at;
    Bytes bytes = paper.bytes;
    put(bytes, mark.at, 4, 0xFFFFFFFFu);
    std::string outcome;
    try {
      outcome = decoded(bytes, limits).ok() ? "accepted" : "refused";
    } catch (const std::exception& error) {
      outcome = error.what();
    }
    UC_CHECK_MSG(outcome == "refused", mark.name + ": " + outcome);
  }
  UC_CHECK_EQ(looked_at, std::size_t{8});
}

UC_TEST(contract_layout, state_cut_or_extended_at_any_byte_is_refused) {
  const Bytes bytes = state_from_the_document(sample_state()).bytes;
  const std::size_t step = kFullRounds ? 1 : 7;
  for (std::size_t size = 0; size < bytes.size(); size += step) {
    const auto read = detail::decode_state(std::span<const std::byte>(bytes).first(size),
                                           ResourceLimits::defaults());
    UC_CHECK_MSG(!read.ok(), "cut at " + std::to_string(size));
  }
  Bytes longer = bytes;
  longer.push_back(std::byte{0});
  UC_REQUIRE_STATUS(decoded(longer), StatusCode::Corruption);
}

UC_TEST(contract_layout, flipped_byte_is_refused_or_read_as_what_it_says) {
  const UpsState state = sample_state();
  const Bytes bytes = state_from_the_document(state).bytes;
  const std::uint64_t digest = canonical_state_digest(state);
  const std::array<unsigned, 4> patterns = {0x01u, 0x80u, 0x20u, 0xFFu};
  const std::size_t step = kFullRounds ? 1 : 5;
  std::size_t accepted = 0;
  for (std::size_t at = 0; at < bytes.size(); at += step) {
    for (const unsigned pattern : patterns) {
      Bytes flipped = bytes;
      flipped[at] ^= static_cast<std::byte>(pattern);
      const auto read = detail::decode_state(flipped, ResourceLimits::defaults());
      if (!read.ok()) {
        continue;
      }
      ++accepted;
      const auto again = encode_canonical_state(read.value(), ResourceLimits::defaults());
      UC_CHECK_MSG(again.ok() && again.value() == flipped,
                   "byte " + std::to_string(at) + " with " + std::to_string(pattern) + ": " +
                       again.status().to_string());
      UC_CHECK(!(read.value() == state));
      UC_CHECK_NE(canonical_state_digest(read.value()), digest);
    }
  }
  UC_CHECK(accepted > 100);
}

UC_TEST(contract_layout, checksum_is_crc32c_of_the_published_vectors) {
  UC_CHECK_EQ(detail::crc32c(Bytes{}), 0u);
  UC_CHECK_EQ(detail::crc32c(bytes_of("123456789")), 0xE3069283u);
  UC_CHECK_EQ(detail::crc32c(Bytes(32, std::byte{0})), 0x8A9136AAu);
  UC_CHECK_EQ(detail::crc32c(Bytes(32, std::byte{0xFF})), 0x62A8AB43u);
  Bytes rising;
  for (unsigned value = 0; value < 32; ++value) {
    rising.push_back(static_cast<std::byte>(value));
  }
  UC_CHECK_EQ(detail::crc32c(rising), 0x46DD794Eu);
  const Bytes falling(rising.rbegin(), rising.rend());
  UC_CHECK_EQ(detail::crc32c(falling), 0x113FDB5Cu);
  // The seed continues a checksum, wherever the bytes are divided.
  const Bytes whole = state_from_the_document(sample_state()).bytes;
  const std::span<const std::byte> all(whole);
  UC_CHECK_EQ(detail::crc32c(whole), plain_crc32c(whole));
  for (std::size_t cut = 0; cut <= whole.size(); cut += 97) {
    UC_CHECK_EQ(detail::crc32c(all.subspan(cut), detail::crc32c(all.first(cut))),
                plain_crc32c(whole));
  }
}

UC_TEST(contract_layout, digest_is_fnv1a_and_keeps_neighbouring_texts_apart) {
  const auto digest_of = [](std::string_view text) {
    detail::Digest64 digest;
    digest.update(bytes_of(text));
    return digest.value();
  };
  UC_CHECK_EQ(digest_of(""), 0xCBF29CE484222325ull);
  UC_CHECK_EQ(digest_of("a"), 0xAF63DC4C8601EC8Cull);
  UC_CHECK_EQ(digest_of("foobar"), 0x85944171F73967E8ull);
  const auto digest_of_two = [](std::string_view first, std::string_view second) {
    detail::Digest64 digest;
    digest.update_text(first);
    digest.update_text(second);
    return digest.value();
  };
  UC_CHECK_NE(digest_of_two("ab", "c"), digest_of_two("a", "bc"));
  UC_CHECK_NE(digest_of_two("ab", ""), digest_of_two("", "ab"));
  detail::Digest64 number;
  number.update_u64(0x0807060504030201ull);
  UC_CHECK_EQ(number.value(), digest_of("\x01\x02\x03\x04\x05\x06\x07\x08"));
}

UC_TEST(contract_layout, integers_are_little_endian_and_never_read_beyond_the_end) {
  detail::ByteWriter writer;
  writer.u8(0xAB);
  writer.u32(0x01020304u);
  writer.u64(0x1112131415161718ull);
  writer.i64(-2);
  UC_REQUIRE_STATUS(writer.text("four", 4), StatusCode::Ok);
  UC_REQUIRE_STATUS(writer.text("fives", 4), StatusCode::LimitExceeded);
  const Bytes bytes = writer.take();
  Bytes expected(29, std::byte{0});
  put(expected, 0, 1, 0xAB);
  put(expected, 1, 4, 0x01020304u);
  put(expected, 5, 8, 0x1112131415161718ull);
  put(expected, 13, 8, 0xFFFFFFFFFFFFFFFEull);
  put(expected, 21, 4, 4);
  put(expected, 25, 4, 0x72756F66u);
  UC_CHECK(bytes == expected);
  for (std::size_t size = 0; size <= bytes.size(); ++size) {
    detail::ByteReader reader(std::span<const std::byte>(bytes).first(size));
    const auto byte = reader.u8();
    UC_CHECK_EQ(byte.ok(), size >= 1);
    if (!byte.ok()) continue;
    const auto small = reader.u32();
    UC_CHECK_EQ(small.ok(), size >= 5);
    if (!small.ok()) continue;
    UC_CHECK_EQ(small.value(), 0x01020304u);
    const auto large = reader.u64();
    UC_CHECK_EQ(large.ok(), size >= 13);
    if (!large.ok()) continue;
    UC_CHECK_EQ(large.value(), 0x1112131415161718ull);
    const auto negative = reader.i64();
    UC_CHECK_EQ(negative.ok(), size >= 21);
    if (!negative.ok()) continue;
    UC_CHECK_EQ(negative.value(), std::int64_t{-2});
    const auto text = reader.text(4);
    UC_CHECK_EQ(text.ok(), size >= 29);
    if (!text.ok()) continue;
    UC_CHECK_EQ(text.value(), std::string("four"));
    UC_CHECK(reader.at_end());
  }
}
