// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Summon Software Labs.

// The benchmark: what it takes, what it says and what it deletes.

#include <cstdlib>
#include <memory>
#include <string>
#include <vector>

#include "contract/tool.hpp"
#include "test_harness.hpp"

#ifdef PROGRAM_BENCH
namespace {

using namespace uc_test;

void set_variable(const char* name, const std::string& value) {
#if defined(_WIN32)
  ::SetEnvironmentVariableW(std::filesystem::path(name).c_str(),
                            value.empty() ? nullptr : from_utf8(value).c_str());
#else
  if (value.empty()) {
    ::unsetenv(name);
  } else {
    ::setenv(name, value.c_str(), 1);
  }
#endif
}

// Programs started meanwhile have their temporary files in a folder of the case.
class Temporary {
 public:
  explicit Temporary(const Scratch& scratch) {
    std::filesystem::create_directory(scratch.path() / "temporary");
    before_ = Scratch::utf8(std::filesystem::temp_directory_path());
    set(scratch.file("temporary"));
  }
  ~Temporary() { set(before_); }
  Temporary(const Temporary&) = delete;
  Temporary& operator=(const Temporary&) = delete;

 private:
  static void set(const std::string& folder) {
    for (const char* const name : {"TMP", "TEMP", "TMPDIR"}) {
      set_variable(name, folder);
    }
  }
  std::string before_;
};

}  // namespace

UC_TEST(contract_report, the_benchmark_reports_completed_operations_and_cleans_up) {
  const Scratch scratch;
  const Temporary temporary(scratch);
  const Finished finished = Program(scratch, PROGRAM_BENCH, {"3"}, scratch.file("")).finish();
  UC_CHECK_MSG(finished.code == 0, shown(finished));
  std::size_t complete = 0;
  for (std::size_t at = finished.out.find("completed_operations=3"); at != std::string::npos;
       at = finished.out.find("completed_operations=3", at + 1)) {
    ++complete;
  }
  UC_CHECK_EQ(complete, static_cast<std::size_t>(4));
  for (const char* const line :
       {"cleanup_state=clean", "evidence=REAL(store) + SYNTHETIC(device)",
        "device_evidence=SYNTHETIC", "hardware_validation=UNSUPPORTED"}) {
    UC_CHECK_MSG(finished.out.find(line) != std::string::npos, line);
  }
  UC_CHECK(scratch.names("temporary").empty());
}

UC_TEST(contract_report, the_benchmark_deletes_nothing_it_did_not_make) {
  const Scratch scratch;
  const Temporary temporary(scratch);
  std::filesystem::create_directory(scratch.path() / "temporary" / "ups-control-bench");
  const std::string kept = scratch.file("temporary/ups-control-bench/kept.txt");
  write_bytes(kept, "somebody else's");
  const Finished finished = Program(scratch, PROGRAM_BENCH, {"1"}, scratch.file("")).finish();
  UC_CHECK_MSG(finished.code == 0, shown(finished));
  UC_CHECK_EQ(read_bytes(kept), std::string("somebody else's"));
}

UC_TEST(contract_report, benchmarks_run_side_by_side) {
  const Scratch scratch;
  const Temporary temporary(scratch);
  std::vector<std::unique_ptr<Program>> running;
  for (int index = 0; index < 3; ++index) {
    running.push_back(std::make_unique<Program>(scratch, PROGRAM_BENCH,
                                                std::vector<std::string>{"3"}, scratch.file("")));
  }
  for (const auto& program : running) {
    const Finished finished = program->finish();
    UC_CHECK_MSG(finished.code == 0 &&
                     finished.out.find("cleanup_state=clean") != std::string::npos,
                 shown(finished));
  }
}

UC_TEST(contract_report, a_repetition_count_that_is_none_is_refused) {
  const Scratch scratch;
  const Temporary temporary(scratch);
  for (const std::vector<std::string>& words : std::vector<std::vector<std::string>>{
           {"1x"}, {" 1"}, {"0x1"}, {"0"}, {"-1"}, {""}, {"99999999999"}, {"1", "2"}}) {
    const Finished finished = Program(scratch, PROGRAM_BENCH, words, scratch.file("")).finish();
    UC_CHECK_MSG(finished.code == 1 && finished.err.find("usage:") != std::string::npos,
                 words.front() + ": " + shown(finished));
  }
}

UC_TEST(contract_report, results_that_cannot_be_written_are_an_error) {
  const Scratch scratch;
  const Temporary temporary(scratch);
  const Finished finished =
      Program(scratch, PROGRAM_BENCH, {"1"}, scratch.file(""), false).finish();
  UC_CHECK_EQ(finished.code, 1);
  UC_CHECK(scratch.names("temporary").empty());
}
#endif
