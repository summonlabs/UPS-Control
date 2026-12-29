// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Summon Software Labs.
//
// Commits beside readers, other writers and files that stand in the way.

#include <atomic>
#include <string>
#include <thread>
#include <vector>

#include "contract/store_tools.hpp"
#include "fixture.hpp"
#include "proc.hpp"
#include "test_harness.hpp"

using namespace ups_control;
using namespace uc_test;

#if defined(_WIN32)
namespace {
// A file is read-only on Windows when nobody may write it.
constexpr std::filesystem::perms kWrite = static_cast<std::filesystem::perms>(0222);
}  // namespace
#endif

UC_TEST(contract_publication, readers_beside_a_writer_see_whole_generations) {
  const Scratch scratch;
  const std::filesystem::path path = scratch.path() / "unit.store";
  auto store = UC_REQUIRE_OK(UpsStore::open(store_options(path)));
  std::atomic<bool> done{false};
  std::atomic<int> refused{0};
  std::atomic<int> backwards{0};
  std::atomic<int> looks{0};
  std::vector<std::thread> readers;
  for (int reader = 0; reader < 3; ++reader) {
    readers.emplace_back([&] {
      std::uint64_t last = 0;
      while (!done) {
        const auto state = UpsStore::read_file(path, StoreReadOptions{});
        ++looks;
        if (!state.ok()) {
          ++refused;
          continue;
        }
        backwards += state.value()->generation.value() < last ? 1 : 0;
        last = state.value()->generation.value();
      }
    });
  }
  UpsState state = *store->opened_state();
  int failed = 0;
  for (int commit = 0; commit < 120; ++commit) {
    const UpsState next = next_state(state);
    if (store->commit(next).ok()) {
      state = next;
    } else {
      ++failed;
    }
  }
  while (looks == 0) {
    std::this_thread::yield();
  }
  done = true;
  for (std::thread& reader : readers) {
    reader.join();
  }
  UC_CHECK_EQ(failed, 0);
  UC_CHECK_EQ(refused.load(), 0);
  UC_CHECK_EQ(backwards.load(), 0);
}

UC_TEST(contract_publication, a_file_that_another_program_has_open_for_writing_is_still_read) {
  const Scratch scratch;
  const std::filesystem::path path = scratch.path() / "unit.store";
  (void)make_store(path, 2);
  const std::fstream head(path, std::ios::binary | std::ios::in | std::ios::out);
  const std::fstream payload(payload_of(path, 2), std::ios::binary | std::ios::in | std::ios::out);
  UC_CHECK(head.is_open() && payload.is_open());
  UC_REQUIRE_OK(UpsStore::read_file(path, StoreReadOptions{}));
}

UC_TEST(contract_publication, a_commit_that_cannot_replace_the_head_changes_nothing) {
  const Scratch scratch;
  const std::filesystem::path path = scratch.path() / "unit.store";
  auto store = UC_REQUIRE_OK(UpsStore::open(store_options(path)));
#if defined(_WIN32)
  std::filesystem::permissions(path, kWrite, std::filesystem::perm_options::remove);
  UC_CHECK(!store->commit(next_state(*store->opened_state())).ok());
  UC_CHECK_EQ(store->info().generation.value(), 1u);
  UC_CHECK_EQ(store->info().commit_count, 1u);
  std::filesystem::permissions(path, kWrite, std::filesystem::perm_options::add);
  UC_CHECK_EQ(scratch.names().size(), std::size_t{3});
#endif
  UC_REQUIRE_OK(store->commit(next_state(*store->opened_state())));
  UC_CHECK_EQ(store->info().commit_count, 2u);
  UC_CHECK(store->close().ok());
  UC_CHECK_EQ(UC_REQUIRE_OK(UpsStore::read_file(path, StoreReadOptions{}))->generation.value(), 2u);
}

#ifdef PROGRAM_PROBE
UC_TEST(contract_publication, a_child_process_does_not_keep_the_writer_lock) {
  const Scratch scratch;
  const std::filesystem::path path = scratch.path() / "unit.store";
  auto store = UC_REQUIRE_OK(UpsStore::open(store_options(path)));
  std::string error;
  const std::filesystem::path ready = scratch.path() / "ready.txt";
  const std::filesystem::path release = scratch.path() / "release.txt";
  UC_CHECK_MSG(spawn_nowait(PROGRAM_PROBE,
                            {"hold", "store=" + scratch.file("other.store"), "create=1", "ready=" + scratch.file("ready.txt"),
                             "release=" + scratch.file("release.txt")},
                            error),
               error);
  while (bytes_of(ready).empty()) {
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  UC_CHECK(store->close().ok());
  const auto again = UpsStore::open(store_options(path, false));
  UC_CHECK_MSG(again.ok(), again.status().to_string());
  put(release, std::string("go"));
  // The child has ended when its own store can be taken.
  while (!UpsStore::open(store_options(scratch.path() / "other.store", false)).ok()) {
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
}
#endif

UC_TEST(contract_publication, a_lock_that_cannot_be_taken_is_not_called_a_writer) {
  const Scratch scratch;
  const std::filesystem::path path = scratch.path() / "unit.store";
  std::filesystem::create_directories(beside(path, ".lock"));
  const auto refused = UpsStore::open(store_options(path));
  UC_CHECK(!refused.ok());
  UC_CHECK(refused.status().code() != StatusCode::LockConflict);
  std::filesystem::remove(beside(path, ".lock"));
#if defined(_WIN32)
  put(beside(path, ".lock"), std::string("pid=1\n"));
  std::filesystem::permissions(beside(path, ".lock"), kWrite,
                               std::filesystem::perm_options::remove);
  UC_REQUIRE_STATUS(UpsStore::open(store_options(path)), StatusCode::PermissionDenied);
  std::filesystem::permissions(beside(path, ".lock"), kWrite,
                               std::filesystem::perm_options::add);
#endif
  const auto holder = UC_REQUIRE_OK(UpsStore::open(store_options(path)));
  UC_REQUIRE_STATUS(UpsStore::open(store_options(path)), StatusCode::LockConflict);
}

UC_TEST(contract_publication, a_link_at_the_name_of_the_lock_empties_nothing) {
  const Scratch scratch;
  const std::filesystem::path path = scratch.path() / "unit.store";
  const std::filesystem::path precious = scratch.path() / "precious.txt";
  put(precious, std::string("do not lose this"));
  std::error_code error;
  create_file_link(precious, beside(path, ".lock"), error);
  if (error) {
    return;  // this place has no links
  }
  UC_REQUIRE_STATUS(UpsStore::open(store_options(path)), StatusCode::InvalidArgument);
  UC_CHECK_EQ(bytes_of(precious).size(), std::string("do not lose this").size());
}
