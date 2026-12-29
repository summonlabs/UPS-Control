// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Summon Software Labs.

// Identifiers, labels, keys, references, fingerprints and ordinals at their bounds.

#include "test_harness.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <limits>
#include <random>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "contract/sample_state.hpp"
#include "ups_control/ids.hpp"
#include "ups_control/limits.hpp"
#include "ups_control/status.hpp"

using namespace ups_control;
using namespace uc_test;

namespace {

constexpr std::string_view kAlphabet =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789._-:@";

std::string text_of(std::initializer_list<unsigned> bytes) {
  std::string text;
  for (const unsigned value : bytes) {
    text.push_back(static_cast<char>(static_cast<unsigned char>(value)));
  }
  return text;
}

// The table of well-formed byte sequences of RFC 3629, without the control characters.
bool is_label_text(std::string_view text) {
  const auto at = [text](std::size_t index) -> unsigned {
    return index < text.size() ? static_cast<unsigned char>(text[index]) : 0x100u;
  };
  const auto tail = [&at](std::size_t index) { return at(index) >= 0x80 && at(index) <= 0xBF; };
  std::size_t index = 0;
  while (index < text.size()) {
    const unsigned lead = at(index);
    const unsigned second = at(index + 1);
    if (lead >= 0x20 && lead <= 0x7E) {
      index += 1;
    } else if (lead >= 0xC2 && lead <= 0xDF && tail(index + 1)) {
      index += 2;
    } else if (((lead == 0xE0 && second >= 0xA0 && second <= 0xBF) ||
                (lead >= 0xE1 && lead <= 0xEC && tail(index + 1)) ||
                (lead == 0xED && second >= 0x80 && second <= 0x9F) ||
                (lead >= 0xEE && lead <= 0xEF && tail(index + 1))) &&
               tail(index + 2)) {
      index += 3;
    } else if (((lead == 0xF0 && second >= 0x90 && second <= 0xBF) ||
                (lead >= 0xF1 && lead <= 0xF3 && tail(index + 1)) ||
                (lead == 0xF4 && second >= 0x80 && second <= 0x8F)) &&
               tail(index + 2) && tail(index + 3)) {
      index += 4;
    } else {
      return false;
    }
  }
  return true;
}

void label_matches(const std::string& text) {
  const Status status = validate_label(text, 256);
  if (status.ok() != is_label_text(text)) {
    std::string bytes;
    for (const char character : text) {
      bytes += " " + std::to_string(static_cast<unsigned>(static_cast<unsigned char>(character)));
    }
    UC_CHECK_MSG(false, "label of the bytes" + bytes + ": " + status.to_string());
  }
}

template <typename Id>
void family_holds_its_bounds() {
  UC_CHECK(Id{}.empty());
  UC_REQUIRE_STATUS(Id::parse(""), StatusCode::InvalidArgument);
  UC_REQUIRE_STATUS(Id::parse(std::string(128, 'a')), StatusCode::Ok);
  UC_REQUIRE_STATUS(Id::parse(std::string(129, 'a')), StatusCode::LimitExceeded);
  UC_REQUIRE_STATUS(Id::parse(std::string(300, 'a'), 300), StatusCode::Ok);
  UC_REQUIRE_STATUS(Id::parse(std::string(301, 'a'), 300), StatusCode::LimitExceeded);
  UC_REQUIRE_STATUS(Id::parse("a", 1), StatusCode::Ok);
  UC_REQUIRE_STATUS(Id::parse("a", 0), StatusCode::LimitExceeded);
  for (const char* text : {" a", "a ", "a\n", "\ta", "a b", "\xC3\xBC", "a/b", "a\\b", "a,b"}) {
    UC_REQUIRE_STATUS(Id::parse(text), StatusCode::InvalidArgument);
  }
  // Nothing is trimmed, folded or completed: the text comes back as it was given.
  for (const char* text : {"A", "a", ".", "..", "-", "@:_", "0", "00", "Aa", "aA"}) {
    UC_CHECK_EQ(UC_REQUIRE_OK(Id::parse(text)).value(), std::string(text));
  }
  UC_CHECK(UC_REQUIRE_OK(Id::parse("A")) != UC_REQUIRE_OK(Id::parse("a")));
  UC_CHECK(UC_REQUIRE_OK(Id::parse("0")) != UC_REQUIRE_OK(Id::parse("00")));
}

}  // namespace

UC_TEST(contract_identities, identifier_takes_its_alphabet_at_every_position) {
  for (unsigned value = 0; value < 256; ++value) {
    const char byte = static_cast<char>(static_cast<unsigned char>(value));
    const bool expected = kAlphabet.find(byte) != std::string_view::npos;
    for (std::size_t length = 1; length <= 5; ++length) {
      for (std::size_t at = 0; at < length; ++at) {
        std::string text(length, 'x');
        text[at] = byte;
        const Status status = validate_identifier(text, 5);
        UC_CHECK_MSG(status.code() == (expected ? StatusCode::Ok : StatusCode::InvalidArgument),
                     "byte " + std::to_string(value) + " at " + std::to_string(at) + ": " +
                         status.to_string());
      }
    }
  }
}

UC_TEST(contract_identities, every_family_holds_the_same_bounds) {
  family_holds_its_bounds<UpsId>();
  family_holds_its_bounds<LoadId>();
  family_holds_its_bounds<ObligationRef>();
  family_holds_its_bounds<EvidenceId>();
  family_holds_its_bounds<SourceId>();
  family_holds_its_bounds<AuthorityRef>();
  family_holds_its_bounds<IdempotencyKey>();
  family_holds_its_bounds<AdapterId>();
}

UC_TEST(contract_identities, identifiers_are_ordered_by_their_bytes) {
  std::vector<std::string> texts = {"A", "AA", "AB", "Z", "_", "a", "aa", "b", "-", ".", "0", "9",
                                    ":", "@", "ups-1", "ups-10", "ups-2"};
  for (const std::string& left : texts) {
    for (const std::string& right : texts) {
      const UpsId one = id_of<UpsId>(left);
      const UpsId two = id_of<UpsId>(right);
      UC_CHECK_EQ(one < two, left < right);
      UC_CHECK_EQ(one == two, left == right);
      UC_CHECK_EQ(one > two, left > right);
    }
  }
}

UC_TEST(contract_identities, label_is_well_formed_text_without_control_characters) {
  for (unsigned first = 0; first < 256; ++first) {
    label_matches(text_of({first}));
    label_matches(text_of({'a', first, 'b'}));
    for (unsigned second = 0; second < 256; ++second) {
      label_matches(text_of({first, second}));
      if (first < 0xC0) {
        continue;
      }
      for (const unsigned third : {0x00u, 0x41u, 0x7Fu, 0x80u, 0x9Fu, 0xBFu, 0xC0u, 0xFFu}) {
        label_matches(text_of({first, second, third}));
        for (const unsigned fourth : {0x20u, 0x7Fu, 0x80u, 0xBFu, 0xC2u}) {
          label_matches(text_of({first, second, third, fourth}));
        }
      }
    }
  }
}

UC_TEST(contract_identities, random_label_is_judged_like_the_table) {
  std::mt19937_64 random(2350001);
  const std::vector<std::string> pieces = {"a",
                                           "\xC2\x80",
                                           "\xC3\xBC",
                                           "\xE0\xA0\x80",
                                           "\xED\x9F\xBF",
                                           "\xEF\xBF\xBF",
                                           "\xF0\x90\x80\x80",
                                           "\xF4\x8F\xBF\xBF",
                                           "\xED\xA0\x80",
                                           "\xC3",
                                           "\x80",
                                           "\x1F",
                                           " "};
  const int rounds = kFullRounds ? 200000 : 20000;
  for (int round = 0; round < rounds; ++round) {
    std::string text;
    for (std::uint64_t left = random() % 6; left > 0; --left) {
      const std::size_t among = random() % 3 == 0 ? pieces.size() : 8u;
      text += pieces[static_cast<std::size_t>(random() % among)];
    }
    label_matches(text);
  }
}

UC_TEST(contract_identities, label_bound_counts_bytes) {
  const ResourceLimits limits;
  UC_CHECK_EQ(limits.max_label_bytes, std::size_t{256});
  UC_REQUIRE_STATUS(validate_label("", 0), StatusCode::Ok);
  UC_REQUIRE_STATUS(validate_label("a", 0), StatusCode::LimitExceeded);
  std::string label;
  for (int index = 0; index < 85; ++index) {
    label += "\xE2\x82\xAC";
  }
  UC_REQUIRE_STATUS(validate_label(label + "a", 256), StatusCode::Ok);
  UC_REQUIRE_STATUS(validate_label(label + "ab", 256), StatusCode::LimitExceeded);
  UC_REQUIRE_STATUS(validate_label(label + "\xC3", 256), StatusCode::InvalidArgument);
}

UC_TEST(contract_identities, fingerprint_is_read_as_it_is_written) {
  std::mt19937_64 random(2350002);
  for (int round = 0; round < 2000; ++round) {
    const std::uint64_t high = round % 5 == 0 ? 0 : random();
    const std::uint64_t low = round % 7 == 0 ? 0 : random();
    const auto made = StoreIdentity::from_components(high, low);
    UC_CHECK_EQ(made.ok(), high != 0 || low != 0);
    if (!made.ok()) {
      continue;
    }
    const std::string hex = made.value().to_hex();
    UC_CHECK_EQ(hex.size(), std::size_t{32});
    const StoreIdentity read = UC_REQUIRE_OK(StoreIdentity::parse(hex));
    UC_CHECK(read == made.value());
    UC_CHECK_EQ(read.high(), high);
    UC_CHECK_EQ(read.low(), low);
  }
  const std::string good = "0123456789abcdeffedcba9876543210";
  for (unsigned value = 0; value < 256; ++value) {
    const char byte = static_cast<char>(static_cast<unsigned char>(value));
    const bool expected = (byte >= '0' && byte <= '9') || (byte >= 'a' && byte <= 'f');
    for (std::size_t at = 0; at < good.size(); at += 5) {
      std::string text = good;
      text[at] = byte;
      UC_CHECK_EQ(StoreIdentity::parse(text).ok(), expected);
    }
  }
  std::set<std::string> drawn;
  for (int round = 0; round < 500; ++round) {
    drawn.insert(StoreIdentity::generate().to_hex());
    drawn.insert(SessionId::generate().to_hex());
  }
  UC_CHECK_EQ(drawn.size(), std::size_t{1000});
}

UC_TEST(contract_identities, status_codes_keep_their_numbers_and_tokens) {
  std::set<std::string> tokens;
  for (int code = 0; code <= 40; ++code) {
    const std::string token = to_string(static_cast<StatusCode>(code));
    UC_CHECK_MSG(token != "unknown_status_code", std::to_string(code));
    UC_CHECK_MSG(tokens.insert(token).second, "token used twice: " + token);
    const Status status = Status::error(static_cast<StatusCode>(code), "why");
    UC_CHECK_EQ(status.ok(), code == 0);
    UC_CHECK_EQ(status.to_string(), code == 0 ? std::string("ok") : token + ": why");
  }
  UC_CHECK_EQ(std::string(to_string(static_cast<StatusCode>(41))), std::string("unknown_status_code"));
  UC_CHECK_EQ(static_cast<int>(StatusCode::Corruption), 11);
  UC_CHECK_EQ(static_cast<int>(StatusCode::LimitExceeded), 12);
  UC_CHECK_EQ(static_cast<int>(StatusCode::EndianMismatch), 30);
  UC_CHECK_EQ(static_cast<int>(StatusCode::AuthorityDenied), 40);
  const Result<int> refused = Status::error(StatusCode::Refused, "no");
  UC_CHECK(!refused.ok());
  bool thrown = false;
  try {
    (void)refused.value();
  } catch (const std::logic_error&) {
    thrown = true;
  }
  UC_CHECK(thrown);
}
