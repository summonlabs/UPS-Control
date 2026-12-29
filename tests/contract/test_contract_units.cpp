// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Summon Software Labs.

// Reserve and power quantities, their conversions and comparisons, and checked arithmetic at both
// ends of its range.

#include "test_harness.hpp"

#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <random>
#include <string>
#include <vector>

#include "contract/sample_state.hpp"
#include "ups_control/arith.hpp"
#include "ups_control/battery.hpp"
#include "ups_control/limits.hpp"
#include "ups_control/units.hpp"

using namespace ups_control;
using namespace uc_test;

namespace {

const std::vector<ReserveUnit> kEnergy = {ReserveUnit::MilliwattHours, ReserveUnit::WattHours,
                                          ReserveUnit::KilowattHours};
const std::vector<PowerUnit> kPower = {PowerUnit::Milliwatts, PowerUnit::Watts,
                                       PowerUnit::Kilowatts, PowerUnit::Megawatts};

std::int64_t scale_of(ReserveUnit unit) {
  switch (unit) {
    case ReserveUnit::WattHours: return 1000;
    case ReserveUnit::KilowattHours: return 1000000;
    default: return 1;
  }
}

std::int64_t scale_of(PowerUnit unit) {
  switch (unit) {
    case PowerUnit::Watts: return 1000;
    case PowerUnit::Kilowatts: return 1000000;
    case PowerUnit::Megawatts: return 1000000000;
    default: return 1;
  }
}

ResourceLimits widest() {
  ResourceLimits limits;
  limits.max_reserve_milliwatt_hours = kInstantMax;
  limits.max_reserve_seconds = kInstantMax;
  return limits;
}

// A signed number of 128 bits as sign and magnitude, large enough for every sum and product.
struct Wide {
  bool negative = false;
  std::uint64_t high = 0;
  std::uint64_t low = 0;
};

std::uint64_t magnitude(std::int64_t value) {
  return value < 0 ? ~static_cast<std::uint64_t>(value) + 1 : static_cast<std::uint64_t>(value);
}

Wide product(std::int64_t left, std::int64_t right) {
  const std::uint64_t a = magnitude(left);
  const std::uint64_t b = magnitude(right);
  const std::uint64_t mask = 0xFFFFFFFFull;
  const std::uint64_t low = (a & mask) * (b & mask);
  const std::uint64_t cross = (a >> 32) * (b & mask) + (low >> 32);
  const std::uint64_t other = (a & mask) * (b >> 32) + (cross & mask);
  Wide wide;
  wide.low = (other << 32) | (low & mask);
  wide.high = (a >> 32) * (b >> 32) + (cross >> 32) + (other >> 32);
  wide.negative = (left < 0) != (right < 0) && (wide.low != 0 || wide.high != 0);
  return wide;
}

std::optional<std::int64_t> narrowed(const Wide& wide) {
  const std::uint64_t bound = wide.negative ? 0x8000000000000000ull : 0x7FFFFFFFFFFFFFFFull;
  if (wide.high != 0 || wide.low > bound) {
    return std::nullopt;
  }
  return static_cast<std::int64_t>(wide.negative ? ~wide.low + 1 : wide.low);
}

std::optional<std::int64_t> sum(std::int64_t left, std::int64_t right) {
  const std::uint64_t bits = static_cast<std::uint64_t>(left) + static_cast<std::uint64_t>(right);
  const auto result = static_cast<std::int64_t>(bits);
  if ((left < 0) == (right < 0) && (result < 0) != (left < 0)) {
    return std::nullopt;
  }
  return result;
}

std::vector<std::int64_t> borders() {
  std::vector<std::int64_t> values;
  for (std::int64_t near = -3; near <= 3; ++near) {
    values.push_back(near);
    values.push_back((std::int64_t{1} << 31) + near);
    values.push_back(-(std::int64_t{1} << 31) + near);
    values.push_back((std::int64_t{1} << 32) + near);
    values.push_back(3037000500 + near);
    values.push_back(-3037000500 + near);
    values.push_back((std::int64_t{1} << 62) + near);
    values.push_back(-(std::int64_t{1} << 62) + near);
  }
  for (std::int64_t near = 0; near <= 3; ++near) {
    values.push_back(kInstantMax - near);
    values.push_back(kInstantMin + near);
    values.push_back(kInstantMax / 1000 + near);
    values.push_back(kInstantMax / 1000000 + near);
  }
  return values;
}

void arithmetic_matches(std::int64_t left, std::int64_t right) {
  const std::string what = std::to_string(left) + " and " + std::to_string(right);
  const auto same = [&what](const char* name, const Result<std::int64_t>& result,
                            const std::optional<std::int64_t>& expected) {
    if (expected.has_value()) {
      UC_CHECK_MSG(result.ok() && result.value() == expected.value(),
                   std::string(name) + " of " + what + ": " + result.status().to_string());
    } else {
      UC_CHECK_MSG(result.status().code() == StatusCode::LimitExceeded,
                   std::string(name) + " of " + what + ": " + result.status().to_string());
    }
  };
  same("sum", checked_add(left, right), sum(left, right));
  same("product", checked_mul(left, right), narrowed(product(left, right)));
  if (right != kInstantMin) {
    // The most negative right operand is refused, as the older tests of the library expect.
    same("difference", checked_sub(left, right), sum(left, -right));
  }
  const Result<std::int64_t> quotient = checked_div_exact(left, right);
  if (right == 0) {
    UC_CHECK_EQ(quotient.status().code(), StatusCode::InvalidArgument);
  } else if (left == kInstantMin && right == -1) {
    UC_CHECK_EQ(quotient.status().code(), StatusCode::LimitExceeded);
  } else if (left % right != 0) {
    UC_CHECK_EQ(quotient.status().code(), StatusCode::Unsupported);
  } else {
    same("quotient", quotient, left / right);
  }
}

}  // namespace

UC_TEST(contract_units, checked_arithmetic_is_exact_or_refused_at_every_border) {
  const std::vector<std::int64_t> values = borders();
  for (const std::int64_t left : values) {
    for (const std::int64_t right : values) {
      arithmetic_matches(left, right);
    }
  }
  std::mt19937_64 random(2350003);
  const int rounds = kFullRounds ? 200000 : 10000;
  for (int round = 0; round < rounds; ++round) {
    const auto shift = static_cast<unsigned>(random() % 64);
    const auto other = static_cast<unsigned>(random() % 64);
    const auto left = static_cast<std::int64_t>(random()) >> shift;
    const auto right = static_cast<std::int64_t>(random()) >> other;
    arithmetic_matches(left, right);
  }
}

UC_TEST(contract_units, reserve_above_the_default_bound_converts_and_compares_exactly) {
  const ResourceLimits limits = widest();
  for (const ReserveUnit from : kEnergy) {
    const std::int64_t most = kInstantMax / scale_of(from);
    for (const std::int64_t value : {most, most - 1, 2000000000000000 / scale_of(from) + 1}) {
      const ReserveQuantity quantity = UC_REQUIRE_OK(make_reserve_quantity(from, value, limits));
      const auto finest = convert_reserve(quantity, ReserveUnit::MilliwattHours);
      UC_CHECK_MSG(finest.ok() && finest.value().value == value * scale_of(from),
                   format_reserve(quantity) + ": " + finest.status().to_string());
      if (!finest.ok()) {
        continue;
      }
      const auto back = convert_reserve(finest.value(), from);
      UC_CHECK_MSG(back.ok() && back.value() == quantity, format_reserve(quantity));
      const auto equal = compare_reserve(quantity, finest.value());
      UC_CHECK_MSG(equal.ok() && equal.value() == 0, format_reserve(quantity));
      const auto below = reserve_at_least(ReserveQuantity{from, value - 1}, finest.value());
      UC_CHECK_MSG(below.ok() && !below.value(), format_reserve(quantity));
    }
  }
  const ReserveQuantity long_time{ReserveUnit::Seconds, kInstantMax};
  const auto same = compare_reserve(long_time, long_time);
  UC_CHECK_MSG(same.ok() && same.value() == 0, same.status().to_string());
  UC_REQUIRE_STATUS(convert_reserve(ReserveQuantity{ReserveUnit::MilliwattHours, kInstantMax},
                                    ReserveUnit::WattHours),
                    StatusCode::Unsupported);
}

UC_TEST(contract_units, reserve_floor_above_the_default_bound_is_decided) {
  ReservePolicy policy;
  policy.discharge_floor = ReserveQuantity{ReserveUnit::MilliwattHours, 2000000000000000};
  policy.max_evidence_age = TickSpan{100};
  UC_REQUIRE_STATUS(validate_reserve_policy(policy, widest()), StatusCode::Ok);
  ObservationRecord observation = sample_observation();
  observation.contradictory = false;
  observation.observed_at = Tick{1000};
  const auto outcome_of = [&](std::int64_t watt_hours) {
    observation.battery.reserve = known_reserve(ReserveQuantity{ReserveUnit::WattHours, watt_hours},
                                                EvidenceQuality::Measured);
    return evaluate_reserve(std::nullopt, policy, &observation, std::nullopt, Tick{1001}, true)
        .outcome;
  };
  UC_CHECK_EQ(outcome_of(2000000000000), ReserveOutcome::Sufficient);
  UC_CHECK_EQ(outcome_of(3000000000000), ReserveOutcome::Sufficient);
  UC_CHECK_EQ(outcome_of(1999999999999), ReserveOutcome::Insufficient);
  UC_CHECK_EQ(outcome_of(0), ReserveOutcome::Insufficient);
}

UC_TEST(contract_units, power_above_the_default_bound_converts_exactly) {
  for (const PowerUnit from : kPower) {
    const std::int64_t most = kInstantMax / scale_of(from);
    const PowerQuantity quantity = UC_REQUIRE_OK(make_power_quantity(from, most, widest()));
    const auto finest = convert_power(quantity, PowerUnit::Milliwatts);
    UC_CHECK_MSG(finest.ok() && finest.value().value == most * scale_of(from),
                 format_power(quantity) + ": " + finest.status().to_string());
    if (!finest.ok()) {
      continue;
    }
    const auto back = convert_power(finest.value(), from);
    UC_CHECK_MSG(back.ok() && back.value() == quantity, format_power(quantity));
    UC_REQUIRE_STATUS(convert_power(PowerQuantity{from, -1}, from), StatusCode::InvalidArgument);
    if (scale_of(from) > 1) {
      UC_REQUIRE_STATUS(convert_power(PowerQuantity{from, most + 1}, PowerUnit::Milliwatts),
                        StatusCode::LimitExceeded);
    }
  }
}

UC_TEST(contract_units, conversion_is_exact_or_refused_between_all_units) {
  std::mt19937_64 random(2350004);
  const int rounds = kFullRounds ? 40000 : 4000;
  for (int round = 0; round < rounds; ++round) {
    const ReserveUnit from = kEnergy[static_cast<std::size_t>(random() % 3)];
    const ReserveUnit to = kEnergy[static_cast<std::size_t>(random() % 3)];
    std::int64_t value = static_cast<std::int64_t>(random() % 1000000000);
    if (random() % 2 == 0) {
      value = value / 1000000 * 1000000;
    }
    const std::int64_t finest = value * scale_of(from);
    const auto converted = convert_reserve(ReserveQuantity{from, value}, to);
    if (finest % scale_of(to) == 0) {
      UC_CHECK(converted.ok() &&
               converted.value() == (ReserveQuantity{to, finest / scale_of(to)}));
    } else {
      UC_CHECK_EQ(converted.status().code(), StatusCode::Unsupported);
    }
    const std::int64_t other = static_cast<std::int64_t>(random() % 1000000000);
    const std::int64_t against = other * scale_of(to);
    const int expected = finest < against ? -1 : finest > against ? 1 : 0;
    UC_CHECK_EQ(UC_REQUIRE_OK(compare_reserve(ReserveQuantity{from, value}, ReserveQuantity{to, other})),
                expected);
  }
  for (const ReserveUnit energy : kEnergy) {
    for (const ReserveUnit foreign : {ReserveUnit::Seconds, ReserveUnit::BasisPoints}) {
      UC_REQUIRE_STATUS(convert_reserve(ReserveQuantity{energy, 0}, foreign),
                        StatusCode::Unsupported);
      UC_REQUIRE_STATUS(convert_reserve(ReserveQuantity{foreign, 0}, energy),
                        StatusCode::Unsupported);
      UC_REQUIRE_STATUS(compare_reserve(ReserveQuantity{energy, 0}, ReserveQuantity{foreign, 0}),
                        StatusCode::Unsupported);
    }
  }
}

UC_TEST(contract_units, bound_of_a_coarse_unit_is_the_bound_of_the_finest) {
  ResourceLimits limits;
  for (const std::int64_t bound : {std::int64_t{0}, std::int64_t{999}, std::int64_t{1000},
                                   std::int64_t{1500}, std::int64_t{2999999}, kInstantMax}) {
    limits.max_reserve_milliwatt_hours = bound;
    for (const ReserveUnit unit : kEnergy) {
      const std::int64_t most = bound / scale_of(unit);
      UC_REQUIRE_STATUS(make_reserve_quantity(unit, most, limits), StatusCode::Ok);
      if (most < kInstantMax) {
        UC_REQUIRE_STATUS(make_reserve_quantity(unit, most + 1, limits), StatusCode::LimitExceeded);
      }
      UC_REQUIRE_STATUS(make_reserve_quantity(unit, -1, limits), StatusCode::InvalidArgument);
    }
    for (const PowerUnit unit : kPower) {
      const std::int64_t most = bound / scale_of(unit);
      UC_REQUIRE_STATUS(make_power_quantity(unit, most, limits), StatusCode::Ok);
      if (most < kInstantMax) {
        UC_REQUIRE_STATUS(make_power_quantity(unit, most + 1, limits), StatusCode::LimitExceeded);
      }
    }
  }
  UC_REQUIRE_STATUS(make_reserve_quantity(ReserveUnit::BasisPoints, 10000), StatusCode::Ok);
  UC_REQUIRE_STATUS(make_reserve_quantity(ReserveUnit::BasisPoints, 10001),
                    StatusCode::InvalidArgument);
  for (const unsigned value : {0u, 6u, 255u}) {
    const auto unit = static_cast<ReserveUnit>(value);
    UC_REQUIRE_STATUS(make_reserve_quantity(unit, 1), StatusCode::InvalidArgument);
    UC_CHECK(!convert_reserve(ReserveQuantity{unit, 1}, ReserveUnit::MilliwattHours).ok());
    UC_CHECK(!compare_reserve(ReserveQuantity{unit, 1}, ReserveQuantity{unit, 1}).ok());
    const auto power = static_cast<PowerUnit>(value);
    UC_CHECK(!make_power_quantity(power, 1).ok());
    UC_CHECK(!compare_power(PowerQuantity{power, 1}, PowerQuantity{power, 1}).ok());
  }
}
