// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Summon Software Labs.
//
// The file operations under the store.

#include <string>

#include "contract/store_tools.hpp"
#include "detail/platform_io.hpp"
#include "fixture.hpp"
#include "test_harness.hpp"

using namespace ups_control;
using namespace uc_test;

UC_TEST(contract_files, a_file_is_read_up_to_its_bound_and_not_beyond) {
  const Scratch scratch;
  const std::filesystem::path path = scratch.path() / "file.bin";
  put(path, std::string(1000, 'x'));
  UC_CHECK_EQ(UC_REQUIRE_OK(detail::read_file_bounded(path, 1000)).size(), std::size_t{1000});
  UC_REQUIRE_STATUS(detail::read_file_bounded(path, 999), StatusCode::LimitExceeded);
  put(path, std::string());
  UC_CHECK(UC_REQUIRE_OK(detail::read_file_bounded(path, 0)).empty());
  UC_REQUIRE_STATUS(detail::read_file_bounded(scratch.path() / "none.bin", 10), StatusCode::NotFound);
}

UC_TEST(contract_files, a_file_in_a_missing_folder_is_missing) {
  const Scratch scratch;
  UC_REQUIRE_STATUS(detail::file_size(scratch.path() / "none" / "file.bin"), StatusCode::NotFound);
  UC_REQUIRE_STATUS(detail::read_file_bounded(scratch.path() / "none" / "file.bin", 10), StatusCode::NotFound);
}

UC_TEST(contract_files, a_replacement_takes_the_place_of_the_old_file) {
  const Scratch scratch;
  const std::filesystem::path from = scratch.path() / "new.bin";
  const std::filesystem::path to = scratch.path() / "file.bin";
  put(from, std::string("new"));
  put(to, std::string("older"));
  UC_CHECK(detail::atomic_replace(from, to).ok());
  UC_CHECK_EQ(bytes_of(to).size(), std::size_t{3});
  UC_CHECK(!std::filesystem::exists(from));
  UC_REQUIRE_STATUS(detail::atomic_replace(from, to), StatusCode::IoFailure);
  std::filesystem::create_directories(scratch.path() / "folder" / "full");
  UC_REQUIRE_STATUS(detail::atomic_replace(to, scratch.path() / "folder"), StatusCode::IoFailure);
  UC_CHECK_EQ(bytes_of(to).size(), std::size_t{3});
}

UC_TEST(contract_files, a_link_that_resolves_nowhere_is_no_free_name) {
  const Scratch scratch;
  const std::filesystem::path link = scratch.path() / "link.store";
  std::error_code error;
  create_file_link(scratch.path() / "nowhere.store", link, error);
  if (error) {
    return;  // this place has no links
  }
  UC_REQUIRE_STATUS(detail::validate_store_path(link), StatusCode::InvalidArgument);
}

UC_TEST(contract_files, reserved_names_and_shapes_are_refused) {
  const Scratch scratch;
  for (const char* name : {"CON", "nul.store", "Com1", "lpt9.x.y", "clock$"}) {
    UC_CHECK_MSG(detail::validate_store_path(scratch.path() / name).code() == StatusCode::InvalidArgument, name);
  }
  UC_CHECK(detail::validate_store_path(scratch.path() / "com10.store").ok());
  UC_REQUIRE_STATUS(detail::validate_store_path(scratch.path()), StatusCode::InvalidArgument);
  UC_REQUIRE_STATUS(detail::validate_store_path(scratch.path() / "none" / "a.store"), StatusCode::NotFound);
  UC_REQUIRE_STATUS(detail::validate_raw_path(std::filesystem::path(), 10), StatusCode::InvalidArgument);
  UC_REQUIRE_STATUS(detail::validate_raw_path("abcdefghijk", 10), StatusCode::LimitExceeded);
  UC_CHECK(detail::validate_raw_path("abcdefghij", 10).ok());
}
