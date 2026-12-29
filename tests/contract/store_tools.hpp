// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Summon Software Labs.

#ifndef UPS_CONTROL_TESTS_CONTRACT_STORE_TOOLS_HPP
#define UPS_CONTROL_TESTS_CONTRACT_STORE_TOOLS_HPP

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "contract/scratch.hpp"
#include "detail/codec.hpp"
#include "detail/crc32c.hpp"
#include "detail/serialization.hpp"
#include "ups_control/engine.hpp"
#include "ups_control/store.hpp"

namespace uc_test {

using Bytes = std::vector<std::byte>;

inline ups_control::StoreOpenOptions store_options(const std::filesystem::path& path, bool create = true) {
  ups_control::StoreOpenOptions options;
  options.path = path;
  options.create_if_missing = create;
  options.created_at = ups_control::Tick{1000};
  options.epoch = ups_control::ControlEpoch{1};
  options.incarnation = ups_control::Incarnation{1};
  return options;
}

// The state after another operation: one generation further, with its line in the commit log.
inline ups_control::UpsState next_state(const ups_control::UpsState& state) {
  ups_control::UpsState next = state;
  next.generation = ups_control::StoreGeneration{state.generation.value() + 1};
  next.updated_at = ups_control::Tick{state.updated_at.value() + 1};
  ups_control::CommitLogEntry entry;
  entry.generation = next.generation;
  entry.operation = ups_control::OperationKind::Revalidated;
  entry.at = next.updated_at;
  next.commit_log.push_back(entry);
  return next;
}

// A store with that many generations, closed again. Gives the last state.
inline ups_control::UpsState make_store(const std::filesystem::path& path, int generations) {
  auto store = ups_control::UpsStore::open(store_options(path)).value();
  ups_control::UpsState state = *store->opened_state();
  for (int generation = 1; generation < generations; ++generation) {
    state = next_state(state);
    (void)store->commit(state).value();
  }
  (void)store->close();
  return state;
}

inline std::filesystem::path beside(const std::filesystem::path& store, const std::string& suffix) {
  std::filesystem::path result = store;
  result += suffix;
  return result;
}

inline std::filesystem::path payload_of(const std::filesystem::path& store, std::uint64_t generation) {
  static const char* const digits = "0123456789abcdef";
  std::string suffix = ".g";
  for (int shift = 60; shift >= 0; shift -= 4) {
    suffix.push_back(digits[(generation >> static_cast<unsigned>(shift)) & 15u]);
  }
  return beside(store, suffix);
}

inline Bytes bytes_of(const std::filesystem::path& path) {
  std::ifstream stream(path, std::ios::binary);
  const std::string text((std::istreambuf_iterator<char>(stream)), std::istreambuf_iterator<char>());
  Bytes bytes;
  for (const char character : text) {
    bytes.push_back(static_cast<std::byte>(character));
  }
  return bytes;
}

inline void put(const std::filesystem::path& path, const Bytes& bytes) {
  std::ofstream stream(path, std::ios::binary | std::ios::trunc);
  stream.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
}

inline void put(const std::filesystem::path& path, const std::string& text) {
  std::ofstream stream(path, std::ios::binary | std::ios::trunc);
  stream << text;
}

// Writes both files of a store by docs/persistence-format.md, every checksum right.
inline void forge(const std::filesystem::path& path, const ups_control::UpsState& state,
                  const std::string& recorded_path, ups_control::ControlEpoch head_epoch) {
  const Bytes body =
      ups_control::detail::encode_state(state, ups_control::ResourceLimits::defaults()).value();
  const auto identity = ups_control::StoreIdentity::generate();
  const std::span<const std::byte> recorded(reinterpret_cast<const std::byte*>(recorded_path.data()),
                                            recorded_path.size());
  ups_control::detail::ByteWriter writer;
  for (const char character : std::string("UPSPAY01")) {
    writer.u8(static_cast<std::uint8_t>(character));
  }
  writer.u32(1);
  writer.u32(0x01020304u);
  writer.u64(state.generation.value());
  writer.u64(head_epoch.value());
  writer.u64(state.incarnation.value());
  writer.u64(identity.high());
  writer.u64(identity.low());
  writer.u32(static_cast<std::uint32_t>(recorded_path.size()));
  writer.u32(static_cast<std::uint32_t>(body.size()));
  writer.u32(ups_control::detail::crc32c(body));
  writer.u32(0);
  writer.raw(recorded);
  writer.raw(body);
  Bytes payload = writer.take();
  const std::uint32_t trailer = ups_control::detail::crc32c(payload);
  ups_control::detail::ByteWriter end;
  for (const char character : std::string("UPSEND01")) {
    end.u8(static_cast<std::uint8_t>(character));
  }
  end.u32(trailer);
  const Bytes tail = end.take();
  payload.insert(payload.end(), tail.begin(), tail.end());

  ups_control::detail::HeadRecord head;
  head.identity = identity;
  head.generation = state.generation;
  head.epoch = head_epoch;
  head.incarnation = state.incarnation;
  head.payload_bytes = payload.size();
  head.payload_crc32c =
      ups_control::detail::crc32c(std::span<const std::byte>(payload.data() + 72, payload.size() - 72));
  head.path_crc32c = ups_control::detail::crc32c(recorded);
  head.head_sequence = 1;
  head.committed_at = state.updated_at;
  head.created_at = state.created_at;
  put(payload_of(path, state.generation.value()), payload);
  put(path, ups_control::detail::encode_head(head).value());
}

inline ups_control::UpsState first_state() {
  ups_control::UpsState state;
  state.generation = ups_control::StoreGeneration{1};
  state.epoch = ups_control::ControlEpoch{1};
  state.incarnation = ups_control::Incarnation{1};
  state.created_at = ups_control::Tick{1000};
  state.updated_at = ups_control::Tick{1000};
  ups_control::CommitLogEntry entry;
  entry.generation = state.generation;
  entry.operation = ups_control::OperationKind::StoreCreated;
  entry.at = state.created_at;
  state.commit_log.push_back(entry);
  return state;
}

}  // namespace uc_test

#endif
