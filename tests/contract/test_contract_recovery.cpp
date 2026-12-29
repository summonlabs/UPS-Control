// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Summon Software Labs.
//
// What an open does with what earlier writers and other programs left beside a store.

#include <string>
#include <vector>

#include "contract/store_tools.hpp"
#include "fixture.hpp"
#include "test_harness.hpp"

using namespace ups_control;
using namespace uc_test;

UC_TEST(contract_recovery, a_store_that_lost_its_head_is_not_built_over) {
  const Scratch scratch;
  const std::filesystem::path path = scratch.path() / "unit.store";
  (void)make_store(path, 3);
  const Bytes payload = bytes_of(payload_of(path, 3));
  std::filesystem::remove(path);
  UC_REQUIRE_STATUS(UpsStore::open(store_options(path)), StatusCode::Corruption);
  UC_CHECK(!std::filesystem::exists(path));
  UC_CHECK(bytes_of(payload_of(path, 3)) == payload);
}

UC_TEST(contract_recovery, a_creation_that_died_before_its_head_can_be_repeated) {
  const Scratch scratch;
  const std::filesystem::path path = scratch.path() / "unit.store";
  (void)make_store(path, 1);
  std::filesystem::remove(path);
  put(beside(path, ".staging-77-1"), std::string("half"));
  put(beside(path, ".head-tmp"), std::string("half"));
  const auto store = UC_REQUIRE_OK(UpsStore::open(store_options(path)));
  UC_CHECK(store->info().created);
  UC_CHECK(store->close().ok());
  UC_CHECK_EQ(scratch.names().size(), std::size_t{3});
  UC_REQUIRE_OK(UpsStore::read_file(path, StoreReadOptions{}));
}

UC_TEST(contract_recovery, only_the_files_of_a_writer_are_residue) {
  const Scratch scratch;
  const std::filesystem::path path = scratch.path() / "unit.store";
  const UpsState state = make_store(path, 2);
  const std::vector<std::string> foreign = {".gz", ".g2.bak", ".good", ".g00000000000000CD", ".g0123456789abcdef.old",
                                            ".staging-notes", ".staging-5", ".head-tmp.txt", ".txt"};
  for (const std::string& suffix : foreign) {
    put(beside(path, suffix), std::string("not of the store"));
  }
  const std::vector<std::string> residue = {".g0000000000000001", ".g00000000000000ab", ".staging-12-3", ".head-tmp"};
  for (const std::string& suffix : residue) {
    put(beside(path, suffix), std::string("left by a writer"));
  }
  auto store = UC_REQUIRE_OK(UpsStore::open(store_options(path, false)));
  for (const std::string& suffix : residue) {
    UC_CHECK_MSG(!std::filesystem::exists(beside(path, suffix)), suffix + " was left behind");
  }
  UC_REQUIRE_OK(store->commit(next_state(state)));
  for (const std::string& suffix : foreign) {
    UC_CHECK_MSG(std::filesystem::exists(beside(path, suffix)), suffix + " was removed");
  }
}

UC_TEST(contract_recovery, residue_that_stays_is_told) {
  const Scratch scratch;
  const std::filesystem::path path = scratch.path() / "unit.store";
  const UpsState state = make_store(path, 2);
  // A folder with something in it cannot be retired like a file.
  std::filesystem::create_directories(payload_of(path, 1));
  put(payload_of(path, 1) / "inside.txt", std::string("x"));
  const auto store = UC_REQUIRE_OK(UpsStore::open(store_options(path, false)));
  const auto told = [](const StoreInfo& information) {
    if constexpr (requires { information.residue_failures; }) {
      return information.residue_failures.size();
    } else {
      return std::size_t{0};
    }
  };
  UC_CHECK_EQ(told(store->info()), std::size_t{1});
  UC_REQUIRE_OK(store->commit(next_state(state)));
  UC_CHECK_EQ(told(store->info()), std::size_t{1});
  std::filesystem::remove_all(payload_of(path, 1));
  UC_REQUIRE_OK(store->commit(next_state(next_state(state))));
  UC_CHECK_EQ(told(store->info()), std::size_t{0});
}

#if defined(_WIN32)
UC_TEST(contract_recovery, a_foreign_name_without_text_does_not_break_a_commit) {
  const Scratch scratch;
  const std::filesystem::path path = scratch.path() / "unit.store";
  put(scratch.path() / std::wstring(L"foreign\xDC00.txt"), std::string("x"));
  put(scratch.path() / std::wstring(L"unit.store.g\xD800"), std::string("x"));
  bool completed = false;
  try {
    auto store = UC_REQUIRE_OK(UpsStore::open(store_options(path)));
    UC_REQUIRE_OK(store->commit(next_state(*store->opened_state())));
    UC_CHECK(store->close().ok());
    completed = UpsStore::open(store_options(path, false)).ok();
  } catch (const std::exception& error) {
    UC_CHECK_MSG(false, std::string("the store threw: ") + error.what());
  }
  UC_CHECK(completed);
}
#endif

UC_TEST(contract_recovery, an_open_that_may_not_create_never_does) {
  const Scratch scratch;
  const std::filesystem::path path = scratch.path() / "unit.store";
  UC_REQUIRE_STATUS(UpsStore::open(store_options(path, false)), StatusCode::NotFound);
  StoreOpenOptions observer = store_options(path);
  observer.access = StoreAccess::ReadOnly;
  UC_REQUIRE_STATUS(UpsStore::open(observer), StatusCode::NotFound);
  UC_REQUIRE_STATUS(UpsStore::read_file(path, StoreReadOptions{}), StatusCode::NotFound);
  UC_CHECK(scratch.names().empty());
}
