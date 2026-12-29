// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Summon Software Labs.

// The four examples: run again and again, and what they delete.

#include <memory>
#include <string>
#include <vector>

#include "contract/tool.hpp"
#include "test_harness.hpp"

#ifdef PROGRAM_EXAMPLE_LIFECYCLE
namespace {

using namespace uc_test;

struct Example {
  std::string program;
  std::string store;
};

const std::vector<Example>& examples() {
  static const std::vector<Example> all = {
      {PROGRAM_EXAMPLE_LIFECYCLE, "example-lifecycle.upsstore"},
      {PROGRAM_EXAMPLE_BYPASS_REFUSAL, "example-bypass.upsstore"},
      {PROGRAM_EXAMPLE_STALE_EVIDENCE, "example-stale.upsstore"},
      {PROGRAM_EXAMPLE_RESTART, "example-restart.upsstore"}};
  return all;
}

}  // namespace

UC_TEST(contract_examples, every_example_runs_again_in_the_same_folder_with_the_same_answer) {
  const Scratch scratch;
  std::filesystem::create_directory(scratch.path() / "a folder");
  for (const Example& example : examples()) {
    std::string first;
    for (int run = 0; run < 3; ++run) {
      const Finished finished =
          Program(scratch, example.program, {}, scratch.file("a folder")).finish();
      UC_CHECK_MSG(finished.code == 0, example.store + ": " + shown(finished));
      UC_CHECK_MSG(run == 0 || finished.out == first, example.store + ": " + shown(finished));
      first = finished.out;
    }
    std::size_t files = 0;
    for (const std::string& name : scratch.names("a folder")) {
      files += name.compare(0, example.store.size(), example.store) == 0 ? 1U : 0U;
    }
    UC_CHECK_MSG(files == 3, example.store + " left " + std::to_string(files) + " files");
  }
}

UC_TEST(contract_examples, examples_side_by_side_take_turns_or_say_who_is_there) {
  const Scratch scratch;
  std::filesystem::create_directory(scratch.path() / "together");
  for (int round = 0; round < 3; ++round) {
    std::vector<std::unique_ptr<Program>> programs;
    for (int index = 0; index < 4; ++index) {
      programs.push_back(std::make_unique<Program>(scratch, PROGRAM_EXAMPLE_LIFECYCLE, std::vector<std::string>{},
                                                   scratch.file("together")));
    }
    int completed = 0;
    for (const auto& program : programs) {
      const Finished finished = program->finish();
      completed += finished.code == 0 ? 1 : 0;
      // Another run holds the store, or has made it anew in the meantime. Nothing else is wrong.
      const std::string text = finished.out + finished.err;
      const bool turned_away = finished.code == 1 && (text.find("lock_conflict") != std::string::npos ||
                                                      text.find("already_exists") != std::string::npos);
      UC_CHECK_MSG(finished.code == 0 || turned_away, shown(finished));
    }
    UC_CHECK(completed > 0);
  }
}

UC_TEST(contract_examples, an_example_never_deletes_a_file_it_did_not_make) {
  const Scratch scratch;
  const std::string notes = scratch.file("notes.txt");
  const std::string beside = scratch.file("notes.txt.g1");
  for (const Example& example : examples()) {
    write_bytes(notes, "not a store");
    write_bytes(beside, "something else");
    const Finished finished =
        Program(scratch, example.program, {notes}, scratch.file("")).finish();
    UC_CHECK_MSG(finished.code == 1 && !finished.err.empty(),
                 example.store + ": " + shown(finished));
    UC_CHECK_MSG(read_bytes(notes) == "not a store", example.store + " replaced the file");
    UC_CHECK_MSG(read_bytes(beside) == "something else", example.store + " deleted a neighbour");
  }
}

UC_TEST(contract_examples, an_example_that_cannot_print_its_answer_says_so) {
  const Scratch scratch;
  for (const Example& example : examples()) {
    const Finished finished =
        Program(scratch, example.program, {}, scratch.file(""), false).finish();
    UC_CHECK_MSG(finished.code == 1, example.store + ": exit " + std::to_string(finished.code));
  }
}

#ifdef PROGRAM_CLI
UC_TEST(contract_examples, an_example_never_replaces_the_store_of_somebody_else) {
  const Tool tool;
  UC_REQUIRE(tool.prepare());
  const auto before = tool.files();
  for (const Example& example : examples()) {
    const Finished finished =
        Program(tool.scratch, example.program, {tool.store}, tool.scratch.file("stores"))
            .finish();
    UC_CHECK_MSG(finished.code == 1, example.store + ": " + shown(finished));
    UC_CHECK_MSG(tool.files() == before, example.store + " changed the store");
  }
}
#endif
#endif
