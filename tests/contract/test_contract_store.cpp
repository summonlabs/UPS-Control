// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Summon Software Labs.
//
// What a store records about itself and what it asks of whoever opens it, as store.hpp and
// docs/persistence-format.md promise it.

#include <string>

#include "contract/store_tools.hpp"
#include "fixture.hpp"
#include "test_harness.hpp"

using namespace ups_control;
using namespace uc_test;

namespace {

// Moves both files of a store with one generation into another folder.
std::filesystem::path moved_store(const Scratch& scratch) {
  const std::filesystem::path from = scratch.path() / "first" / "unit.store";
  const std::filesystem::path to = scratch.path() / "second" / "unit.store";
  std::filesystem::create_directories(from.parent_path());
  std::filesystem::create_directories(to.parent_path());
  (void)make_store(from, 1);
  std::filesystem::rename(from, to);
  std::filesystem::rename(payload_of(from, 1), payload_of(to, 1));
  return to;
}

}  // namespace

UC_TEST(contract_store, a_moved_store_opens_after_its_next_commit) {
  const Scratch scratch;
  const std::filesystem::path path = moved_store(scratch);
  auto store = UC_REQUIRE_OK(UpsStore::open(store_options(path, false)));
  const std::string recorded = store->info().recorded_path;
  UC_REQUIRE_OK(store->commit(next_state(*store->opened_state())));
  UC_CHECK(store->close().ok());
  const auto again = UpsStore::open(store_options(path, false));
  UC_CHECK_MSG(again.ok(), again.status().to_string());
  if (again.ok()) {
    UC_CHECK_EQ(again.value()->info().generation.value(), 2u);
    UC_CHECK_EQ(again.value()->info().recorded_path, recorded);
  }
}

UC_TEST(contract_store, the_recorded_path_is_that_of_the_creation_and_its_binding_is_told_truthfully) {
  const Scratch scratch;
  const std::filesystem::path path = moved_store(scratch);
  const auto store = UC_REQUIRE_OK(UpsStore::open(store_options(path, false)));
  UC_CHECK(store->info().recorded_path.find("first") != std::string::npos);
  UC_CHECK(!store->info().path_binding_matches);
  UC_CHECK(store->close().ok());
  StoreOpenOptions observer = store_options(path, false);
  observer.access = StoreAccess::ReadOnly;
  UC_CHECK(!UC_REQUIRE_OK(UpsStore::open(observer))->info().path_binding_matches);
  const std::filesystem::path home = scratch.path() / "home.store";
  (void)make_store(home, 2);
  UC_CHECK(UC_REQUIRE_OK(UpsStore::open(store_options(home, false)))->info().path_binding_matches);
}

UC_TEST(contract_store, a_commit_does_not_adopt_a_moved_store_at_its_new_path) {
  const Scratch scratch;
  const std::filesystem::path path = moved_store(scratch);
  StoreOpenOptions bound = store_options(path, false);
  bound.enforce_path_binding = true;
  UC_REQUIRE_STATUS(UpsStore::open(bound), StatusCode::Conflict);
  auto store = UC_REQUIRE_OK(UpsStore::open(store_options(path, false)));
  UC_REQUIRE_OK(store->commit(next_state(*store->opened_state())));
  UC_CHECK(store->close().ok());
  UC_REQUIRE_STATUS(UpsStore::open(bound), StatusCode::Conflict);
}

#if defined(_WIN32)
UC_TEST(contract_store, capitals_make_no_other_path_on_windows) {
  const Scratch scratch;
  const std::filesystem::path small = scratch.path() / "unit.store";
  const std::filesystem::path capital = scratch.path() / "UNIT.STORE";
  (void)make_store(small, 1);
  auto store = UC_REQUIRE_OK(UpsStore::open(store_options(capital, false)));
  UC_REQUIRE_OK(store->commit(next_state(*store->opened_state())));
  UC_CHECK(store->close().ok());
  StoreOpenOptions bound = store_options(small, false);
  bound.enforce_path_binding = true;
  const auto again = UpsStore::open(bound);
  UC_CHECK_MSG(again.ok(), again.status().to_string());
}

UC_TEST(contract_store, a_path_without_a_rendering_in_text_is_refused) {
  const Scratch scratch;
  const std::filesystem::path path = scratch.path() / std::wstring(L"unit\xD800.store");
  UC_REQUIRE_STATUS(UpsStore::open(store_options(path)), StatusCode::InvalidArgument);
  UC_REQUIRE_STATUS(UpsStore::read_file(path, StoreReadOptions{}), StatusCode::InvalidArgument);
  UC_REQUIRE_STATUS(UpsStore::verify_file(path), StatusCode::InvalidArgument);
  UC_CHECK(scratch.names().empty());
}
#endif

UC_TEST(contract_store, a_caller_that_requires_an_identity_is_not_given_a_new_store) {
  const Scratch scratch;
  StoreOpenOptions options = store_options(scratch.path() / "unit.store");
  options.expected_store_identity = StoreIdentity::generate();
  UC_REQUIRE_STATUS(UpsStore::open(options), StatusCode::StaleAuthority);
  UC_CHECK(scratch.names().empty());
}

UC_TEST(contract_store, a_caller_past_a_generation_is_not_given_a_new_store) {
  const Scratch scratch;
  StoreOpenOptions options = store_options(scratch.path() / "unit.store");
  options.minimum_generation = StoreGeneration{2};
  UC_REQUIRE_STATUS(UpsStore::open(options), StatusCode::StaleGeneration);
  UC_CHECK(scratch.names().empty());
  options.minimum_generation = StoreGeneration{1};
  UC_REQUIRE_OK(UpsStore::open(options));
}

UC_TEST(contract_store, a_refused_creation_leaves_nothing_behind) {
  const Scratch scratch;
  const std::filesystem::path path = scratch.path() / "unit.store";
  StoreOpenOptions options = store_options(path);
  options.epoch = ControlEpoch{0};
  UC_REQUIRE_STATUS(UpsStore::open(options), StatusCode::InvalidArgument);
  options = store_options(path);
  options.incarnation = Incarnation{0};
  UC_REQUIRE_STATUS(UpsStore::open(options), StatusCode::InvalidArgument);
  options = store_options(path);
  options.created_at = Tick{0};
  UC_REQUIRE_STATUS(UpsStore::open(options), StatusCode::InvalidArgument);
  UC_CHECK(scratch.names().empty());
}

UC_TEST(contract_store, a_resolved_path_above_the_bound_is_refused_before_it_is_recorded) {
  const Scratch scratch;
  const std::filesystem::path before = std::filesystem::current_path();
  std::filesystem::current_path(scratch.path());
  StoreOpenOptions options = store_options("unit.store");
  options.limits.max_path_bytes = 16;
  const auto created = UpsStore::open(options);
  std::filesystem::current_path(before);
  UC_REQUIRE_STATUS(created, StatusCode::LimitExceeded);
  UC_CHECK(scratch.names().empty());
}

UC_TEST(contract_store, a_store_created_by_a_relative_name_is_bound_to_its_place) {
  const Scratch scratch;
  const std::filesystem::path before = std::filesystem::current_path();
  std::filesystem::current_path(scratch.path());
  auto created = UpsStore::open(store_options("unit.store"));
  if (created.ok()) {
    UC_CHECK(std::filesystem::path(created.value()->info().recorded_path).is_absolute());
    UC_CHECK(created.value()->info().path_binding_matches);
    UC_CHECK(created.value()->close().ok());
  }
  std::filesystem::current_path(before);
  UC_REQUIRE_OK(created);
  StoreOpenOptions bound = store_options(scratch.path() / "unit.store", false);
  bound.enforce_path_binding = true;
  const auto again = UpsStore::open(bound);
  UC_CHECK_MSG(again.ok(), again.status().to_string());
}

UC_TEST(contract_store, a_commit_writes_nothing_that_no_open_accepts) {
  const Scratch scratch;
  const std::filesystem::path path = scratch.path() / "unit.store";
  auto store = UC_REQUIRE_OK(UpsStore::open(store_options(path)));
  const std::uint64_t first = store->info().payload_bytes;
  UC_CHECK(store->close().ok());
  StoreOpenOptions options = store_options(path, false);
  options.limits.max_payload_bytes = first + 8;
  store = UC_REQUIRE_OK(UpsStore::open(options));
  UC_REQUIRE_STATUS(store->commit(next_state(*store->opened_state())), StatusCode::LimitExceeded);
  UC_CHECK(store->close().ok());
  const auto again = UpsStore::open(options);
  UC_CHECK_MSG(again.ok(), again.status().to_string());
  if (again.ok()) {
    UC_CHECK_EQ(again.value()->info().generation.value(), 1u);
  }
}

UC_TEST(contract_store, the_bound_on_the_store_file_holds_for_reading_too) {
  const Scratch scratch;
  const std::filesystem::path path = scratch.path() / "unit.store";
  auto store = UC_REQUIRE_OK(UpsStore::open(store_options(path)));
  const std::uint64_t size = store->info().payload_bytes;
  UC_CHECK(store->close().ok());
  StoreReadOptions options;
  options.limits.max_store_bytes = size;
  UC_REQUIRE_OK(UpsStore::read_file(path, options));
  options.limits.max_store_bytes = size - 1;
  UC_REQUIRE_STATUS(UpsStore::read_file(path, options), StatusCode::LimitExceeded);
}

UC_TEST(contract_store, only_successful_commits_are_counted) {
  const Scratch scratch;
  const std::filesystem::path path = scratch.path() / "unit.store";
  auto store = UC_REQUIRE_OK(UpsStore::open(store_options(path)));
  StoreOpenOptions narrow = store_options(path, false);
  narrow.limits.max_store_bytes = store->info().payload_bytes + 8;
  UC_CHECK(store->close().ok());
  store = UC_REQUIRE_OK(UpsStore::open(narrow));
  UC_CHECK_EQ(store->info().commit_count, 0u);
  UpsState next = next_state(*store->opened_state());
  UC_REQUIRE_STATUS(store->commit(next), StatusCode::LimitExceeded);
  UC_REQUIRE_STATUS(store->commit(next), StatusCode::LimitExceeded);
  // With the oldest line of its log gone the state fits.
  next.commit_log.erase(next.commit_log.begin());
  UC_REQUIRE_OK(store->commit(next));
  UC_CHECK_EQ(store->info().commit_count, 1u);
}

UC_TEST(contract_store, a_recorded_path_is_measured_in_its_own_bytes) {
  const Scratch scratch;
  std::string name;
  for (int letter = 0; letter < 60; ++letter) {
    name += "\xC3\xA4";
  }
  const std::filesystem::path path =
      scratch.path() / std::filesystem::path(std::u8string(name.begin(), name.end()));
  auto store = UC_REQUIRE_OK(UpsStore::open(store_options(path)));
  const std::size_t recorded = store->info().recorded_path.size();
  UC_CHECK(store->close().ok());
  StoreReadOptions options;
  options.limits.max_path_bytes = std::max(recorded, path_to_utf8(path).size());
  const auto read = UpsStore::read_file(path, options);
  UC_CHECK_MSG(read.ok(), read.status().to_string());
}

UC_TEST(contract_store, a_recorded_path_that_is_no_text_is_refused) {
  const Scratch scratch;
  const std::filesystem::path path = scratch.path() / "unit.store";
  forge(path, first_state(), path_to_utf8(path), ControlEpoch{1});
  UC_REQUIRE_OK(UpsStore::read_file(path, StoreReadOptions{}));
  forge(path, first_state(), "C:/stores/\xE4\xE4/unit.store", ControlEpoch{1});
  UC_REQUIRE_STATUS(UpsStore::read_file(path, StoreReadOptions{}), StatusCode::Corruption);
  forge(path, first_state(), "C:/stores/\xED\xA0\x80/unit.store", ControlEpoch{1});
  UC_REQUIRE_STATUS(UpsStore::read_file(path, StoreReadOptions{}), StatusCode::Corruption);
}

UC_TEST(contract_store, the_epoch_of_the_state_agrees_with_the_head) {
  const Scratch scratch;
  const std::filesystem::path path = scratch.path() / "unit.store";
  forge(path, first_state(), path_to_utf8(path), ControlEpoch{7});
  UC_REQUIRE_STATUS(UpsStore::read_file(path, StoreReadOptions{}), StatusCode::Corruption);
  UC_REQUIRE_STATUS(UpsStore::open(store_options(path, false)), StatusCode::Corruption);
}

UC_TEST(contract_store, authority_and_generations_only_move_forward) {
  const Scratch scratch;
  StoreOpenOptions options = store_options(scratch.path() / "unit.store");
  options.epoch = ControlEpoch{3};
  options.incarnation = Incarnation{4};
  const auto store = UC_REQUIRE_OK(UpsStore::open(options));
  UpsState next = next_state(*store->opened_state());
  next.epoch = ControlEpoch{2};
  UC_REQUIRE_STATUS(store->commit(next), StatusCode::StaleAuthority);
  next = next_state(*store->opened_state());
  next.incarnation = Incarnation{3};
  UC_REQUIRE_STATUS(store->commit(next), StatusCode::StaleAuthority);
  next = next_state(next_state(*store->opened_state()));
  UC_REQUIRE_STATUS(store->commit(next), StatusCode::StaleGeneration);
  UC_REQUIRE_STATUS(store->commit(*store->opened_state()), StatusCode::StaleGeneration);
  UC_CHECK_EQ(store->info().generation.value(), 1u);
  next = next_state(*store->opened_state());
  next.epoch = ControlEpoch{4};
  next.incarnation = Incarnation{1};
  UC_REQUIRE_OK(store->commit(next));
}

UC_TEST(contract_store, a_store_that_was_moved_from_or_closed_answers_without_a_store) {
  const Scratch scratch;
  UpsStore empty;
  UC_CHECK(!empty.is_open());
  UC_REQUIRE_STATUS(empty.commit(first_state()), StatusCode::Closed);
  UC_CHECK(empty.close().ok());
  const auto store = UC_REQUIRE_OK(UpsStore::open(store_options(scratch.path() / "unit.store")));
  UpsStore target(std::move(*store));
  UC_CHECK(!store->is_open());
  UC_REQUIRE_STATUS(store->commit(first_state()), StatusCode::Closed);
  UC_CHECK(store->close().ok());
  UC_REQUIRE_OK(target.commit(next_state(*target.opened_state())));
  UC_CHECK(target.close().ok());
  UC_CHECK(target.close().ok());
  UC_REQUIRE_STATUS(target.commit(first_state()), StatusCode::Closed);
}
