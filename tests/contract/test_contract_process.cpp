// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Summon Software Labs.

// Processes on one store, a process that dies at every durable stage, the helpers the test
// programs start others with, and the check of the installed package.

#include <memory>
#include <string>
#include <vector>

#include "contract/tool.hpp"
#include "proc.hpp"
#include "test_harness.hpp"

#if !defined(_WIN32)
#include <cstdlib>
#endif

namespace {

using namespace uc_test;
using Words = std::vector<std::string>;

}  // namespace

#ifdef PROGRAM_PROBE
UC_TEST(contract_process, an_argument_reaches_a_started_program_as_it_is) {
  const Scratch scratch;
  // The probe names the word it does not understand.
  for (const std::string word : {"plain", "two words", "", "a folder\\", "two \\\\ \\\"quotes\\\"",
                                 "one&two", "%TEMP%", "it's", "a^b (c)", "\\\\server\\share\\"}) {
    const std::filesystem::path output = scratch.path() / "output.txt";
    int code = -1;
    std::string error;
    UC_CHECK_MSG(run_captured(probe_path(), {"hold", word}, output, code, error), error);
    const std::vector<std::string> lines = read_lines(output);
    UC_CHECK_MSG(code == 1 && lines.size() == 1 &&
                     lines.front() == "probe: '" + word + "' is not of the form key=value",
                 word + ": exit " + std::to_string(code) + " " +
                     (lines.empty() ? std::string("no output") : lines.front()));
  }
}
#endif

#if defined(PROGRAM_CLI) && defined(PROGRAM_PROBE)
UC_TEST(contract_process, a_second_writer_is_turned_away_and_readers_go_on) {
  const Tool tool;
  UC_REQUIRE(tool.prepare());
  const auto before = tool.files();
  const std::string ready = tool.scratch.file("ready");
  const std::string release = tool.scratch.file("release");
  Program holder(tool.scratch, PROGRAM_PROBE,
                 {"hold", "store=" + tool.store, "ready=" + ready, "release=" + release},
                 tool.scratch.file("stores"));
  std::string error;
  UC_REQUIRE(wait_for_file(from_utf8(ready), 1000000, error));
  for (const Words& words : std::vector<Words>{
           {"observe", "--now", "140", "--ups", "u1"},
           {"evaluate", "--now", "140", "--ups", "u1", "--command", "enter_static_bypass"},
           {"init", "--now", "140", "--epoch", "1", "--incarnation", "1"}}) {
    const Finished finished = tool.run(words);
    UC_CHECK_MSG(finished.code == 1 && finished.err.find("lock_conflict") != std::string::npos,
                 words.front() + ": " + shown(finished));
  }
  for (const Words& words : std::vector<Words>{{"status", "--now", "140"},
                                               {"verify-store"},
                                               {"history"},
                                               {"readiness", "--now", "140", "--ups", "u1"}}) {
    const Finished finished = tool.run(words);
    UC_CHECK_MSG(finished.code == 0, words.front() + ": " + shown(finished));
  }
  UC_CHECK(tool.files() == before);
  UC_CHECK(write_bytes(release, "go"));
  UC_CHECK_EQ(holder.finish().code, 0);
}

UC_TEST(contract_process, a_killed_writer_leaves_the_store_free_at_once) {
  const Tool tool;
  UC_REQUIRE(tool.prepare());
  const std::string ready = tool.scratch.file("ready");
  std::string error;
  UC_REQUIRE(spawn_nowait(PROGRAM_PROBE, {"hold", "store=" + tool.store, "ready=" + ready,
                                          "release=" + tool.scratch.file("never")},
                          error));
  UC_REQUIRE(wait_for_file(from_utf8(ready), 1000000, error));
  UC_CHECK_MSG(terminate_process(read_pid(from_utf8(ready)), error), error);
  const Finished finished = tool.run({"revalidate", "--now", "140"});
  UC_CHECK_MSG(finished.code == 0, shown(finished));
}

UC_TEST(contract_process, writers_side_by_side_leave_one_whole_state) {
  const Tool tool;
  UC_REQUIRE(tool.prepare());
  const std::int64_t before = std::stoll(Tool::value(tool.run({"verify-store"}), "generation"));
  std::vector<std::unique_ptr<Program>> writers;
  for (int index = 0; index < 6; ++index) {
    writers.push_back(std::make_unique<Program>(
        tool.scratch, PROGRAM_CLI,
        Words{"observe", "--store", tool.store, "--now", "200", "--ups", "u1", "--operating",
              "online_normal", "--evidence", "side-" + std::to_string(index)},
        tool.scratch.file("stores")));
  }
  std::int64_t done = 0;
  for (const auto& writer : writers) {
    const Finished finished = writer->finish();
    if (finished.code == 0) {
      ++done;
    } else {
      UC_CHECK_MSG(finished.code == 1 && finished.err.find("lock_conflict") != std::string::npos,
                   shown(finished));
    }
  }
  UC_CHECK(done > 0);
  const Finished verified = tool.run({"verify-store"});
  UC_CHECK_MSG(verified.code == 0, shown(verified));
  // Each of them made two commits, the revalidation and its observation, or none.
  UC_CHECK_EQ(Tool::value(verified, "generation"), std::to_string(before + 2 * done));
}

UC_TEST(contract_process, a_death_at_any_durable_stage_never_sends_a_command_twice) {
  const Tool tool;
  UC_REQUIRE(tool.prepare());
  const auto prepared = tool.files();
  // The second commit of the probe holds the plan, the third one the acknowledgement.
  for (const std::string nth : {"2", "3"}) {
    for (const std::string stage : {"before_staging_write", "after_staging_write",
                                    "after_staging_flush", "after_staging_verify",
                                    "after_head_commit"}) {
      const std::string name = "commit " + nth + " " + stage;
      for (const std::string& file : tool.scratch.names("stores")) {
        std::filesystem::remove(from_utf8(tool.scratch.file("stores")) / from_utf8(file));
      }
      for (const auto& [file, bytes] : prepared) {
        UC_REQUIRE(write_bytes(
            Scratch::utf8(from_utf8(tool.scratch.file("stores")) / from_utf8(file)), bytes));
      }
      const std::string effects = tool.scratch.file("effects.log");
      write_bytes(effects, "");
      const Finished died =
          Program(tool.scratch, PROGRAM_PROBE,
                  {"submit", "store=" + tool.store, "effects=" + effects, "tick=140", "epoch=1",
                   "incarnation=1", "ups=u1", "hardware=1", "revision=3", "key=k1",
                   "authority=g1", "revalidate=1", "crash=" + stage, "nth=" + nth},
                  tool.scratch.file("stores"))
              .finish();
      UC_CHECK_MSG(died.code == 0x00C0DE01, name + ": " + shown(died));
      const Finished verified = tool.run({"verify-store"});
      UC_CHECK_MSG(verified.code == 0, name + ": " + shown(verified));
      const Finished retried = tool.enter_bypass("140", "k1", {"--effects-log", effects});
      UC_CHECK_MSG(retried.code == 0 && Tool::value(retried, "attempt") == "1",
                   name + ": " + shown(retried));
      const std::string sent = read_bytes(effects);
      const bool planned = nth == "3" || stage == "after_head_commit";
      const std::size_t lines = sent.empty() ? 0 : read_lines(from_utf8(effects)).size();
      UC_CHECK_MSG(lines == (planned && nth == "2" ? 0U : 1U), name + ": sent " + sent);
      UC_CHECK_EQ(Tool::value(tool.run({"attempts"}), "count"), std::string("1"));
    }
  }
}
#endif

#ifdef PROGRAM_PROBE
namespace {

// What the build of this program recorded under a name in its cache.
std::string cached(const std::string& name) {
  for (std::filesystem::path folder = from_utf8(PROGRAM_PROBE).parent_path();
       folder.has_relative_path(); folder = folder.parent_path()) {
    if (std::filesystem::exists(folder / "CMakeCache.txt")) {
      for (const std::string& line : read_lines(folder / "CMakeCache.txt")) {
        if (line.compare(0, name.size() + 1, name + ":") == 0) {
          return line.substr(line.find('=') + 1);
        }
      }
      break;
    }
  }
  return std::string();
}

// The check of the installed package on a small project that needs no compiler and writes down
// what it was given.
struct PackageCheck {
  PackageCheck() {
    const std::filesystem::path consumer = scratch.path() / "source" / "downstream" / "consumer";
    std::filesystem::create_directories(consumer);
    std::filesystem::create_directories(scratch.path() / "prefix (x86)");
    write_bytes(Scratch::utf8(consumer / "CMakeLists.txt"),
                "cmake_minimum_required(VERSION 3.21)\n"
                "project(consumer NONE)\n"
                "if(NOT EXISTS \"${CMAKE_PREFIX_PATH}\")\n"
                "  message(FATAL_ERROR \"no prefix ${CMAKE_PREFIX_PATH}\")\n"
                "endif()\n"
                "file(WRITE \"${CMAKE_BINARY_DIR}/seen.txt\" \"${CMAKE_CXX_COMPILER}\")\n"
                "add_custom_target(run_consumer COMMAND \"${CMAKE_COMMAND}\" -E echo consumer)\n");
    write_bytes(scratch.file("tools (x86).bat"), "@echo off\r\n");
  }

  Finished run(const std::string& source, const std::string& binary,
               const std::string& prefix) const {
    const std::string script = Scratch::utf8(from_utf8(__FILE__).parent_path().parent_path()
                                                 .parent_path() / "cmake" /
                                             "RunDownstreamCheck.cmake");
    return Program(scratch, cached("CMAKE_COMMAND"),
                   {"-DUC_SOURCE_DIR=" + source, "-DUC_BINARY_DIR=" + binary,
                    "-DUC_PREFIX=" + prefix, "-DUC_GENERATOR=" + cached("CMAKE_GENERATOR"),
                    "-DUC_CONFIG=Release", "-DUC_CXX_COMPILER=the-compiler-of-the-build",
                    "-DUC_VCVARS=" + scratch.file("tools (x86).bat"), "-P", script},
                   scratch.file(""))
        .finish();
  }

  Scratch scratch;
};

}  // namespace

UC_TEST(contract_process, the_package_check_takes_relative_paths_and_any_folder_name) {
  const PackageCheck check;
  if (cached("CMAKE_GENERATOR") != "Ninja") {
    return;  // the project without a compiler needs a generator that asks for none
  }
  for (const std::string binary : {"out", "out (x86) 100%"}) {
    const Finished finished = check.run("source", binary, "prefix (x86)");
    UC_CHECK_MSG(finished.code == 0, binary + ": " + shown(finished));
    UC_CHECK_EQ(read_bytes(check.scratch.file(binary + "/seen.txt")),
                std::string("the-compiler-of-the-build"));
  }
}

UC_TEST(contract_process, the_package_check_never_empties_a_folder_it_reads_from) {
  const PackageCheck check;
  const std::string kept = check.scratch.file("source/downstream/consumer/CMakeLists.txt");
  for (const std::string binary : {"source", "source/", ".", "prefix (x86)"}) {
    const Finished finished = check.run(check.scratch.file("source"),
                                        check.scratch.file("") + binary,
                                        check.scratch.file("prefix (x86)"));
    UC_CHECK_MSG(finished.code != 0, binary + ": " + shown(finished));
    UC_CHECK_MSG(!read_bytes(kept).empty(), binary + ": the source was deleted");
    UC_CHECK_MSG(std::filesystem::exists(check.scratch.path() / "prefix (x86)"),
                 binary + ": the prefix was deleted");
  }
}
#endif
