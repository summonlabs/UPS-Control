#pragma once

// The store file of an example. An example starts from an empty store every time, so
// it removes the one its last run left behind, and nothing else.

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <system_error>
#include <vector>

#include "ups_control/engine.hpp"

namespace example {

/// Removes the store an earlier run of the same example left at `path`. A file that
/// is no store, a store that is in use, and a store with any unit other than the
/// example's own stay as they are and are reported.
inline ups_control::Status remove_previous_store(const std::filesystem::path& path,
                                                 const std::string& unit) {
  using namespace ups_control;
  std::error_code error;
  const std::filesystem::file_type type = std::filesystem::symlink_status(path, error).type();
  if (type == std::filesystem::file_type::not_found) {
    return Status::success();
  }
  // The open engine holds the writer lock until the files are gone, so a store another
  // run is working on is never touched. The lock file itself stays for the next run.
  EngineOpenOptions options;
  options.store.path = path;
  options.store.access = StoreAccess::ReadWrite;
  const Result<std::shared_ptr<UpsControlEngine>> opened = UpsControlEngine::open(options);
  if (opened.status().code() == StatusCode::NotFound) {
    return Status::success();  // another run has just removed it
  }
  if (!opened.ok()) {
    return opened.status();
  }
  const Result<std::vector<UpsRecord>> units = opened.value()->units();
  if (!units.ok()) {
    return units.status();
  }
  for (const UpsRecord& record : units.value()) {
    if (record.id.value() != unit) {
      return Status::error(StatusCode::AlreadyExists,
                           "'" + path_to_utf8(path) + "' is a store this example did not make");
    }
  }
  std::uint64_t generation = opened.value()->info().generation.value();
  std::string digits(16, '0');
  for (std::size_t index = digits.size(); index-- > 0; generation >>= 4u) {
    digits[index] = "0123456789abcdef"[generation & 0xFu];
  }
  for (const std::string& suffix : {std::string(), ".g" + digits}) {
    std::filesystem::path file = path;
    file += suffix;
    std::filesystem::remove(file, error);
    if (error) {
      return Status::error(StatusCode::IoFailure, "could not remove '" + path_to_utf8(file) +
                                                      "': " + error.message());
    }
  }
  return opened.value()->close();
}

}  // namespace example
