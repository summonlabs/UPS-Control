// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Summon Software Labs.

// The command line tool as README describes it: every command in a process of its own.

#include <string>
#include <utility>
#include <vector>

#include "contract/tool.hpp"
#include "test_harness.hpp"

namespace {

using namespace uc_test;
using Words = std::vector<std::string>;

// A command that is refused with this exit code and leaves every file of the store as it was.
void refused_unchanged(const Tool& tool, const Words& words, int code) {
  std::string name;
  for (const std::string& word : words) {
    name += word + " ";
  }
  const auto before = tool.files();
  const Finished finished = tool.run(words);
  UC_CHECK_MSG(finished.code == code, name + "-> " + shown(finished));
  UC_CHECK_MSG(!finished.err.empty(), name + "-> says nothing about the reason");
  UC_CHECK_MSG(tool.files() == before, name + "-> changed the store");
}

}  // namespace

UC_TEST(contract_tool, an_option_the_command_does_not_know_is_refused_and_changes_nothing) {
  const Tool tool;
  UC_REQUIRE(tool.prepare());
  // Ignored, the first one would issue a grant that never expires.
  refused_unchanged(tool, {"grant", "--now", "140", "--ups", "u1", "--ref", "g2", "--scope",
                           "bypass_transfer", "--expire", "500"}, 1);
  refused_unchanged(tool, {"grant", "--now", "140", "--ups", "u1", "--ref", "g2", "--scope",
                           "bypass_transfer", "--suspend"}, 1);
  refused_unchanged(tool, {"set-lifecycle", "--now", "140", "--ups", "u1", "--lifecycle",
                           "maintenance", "--operating", "isolated"}, 1);
  refused_unchanged(tool, {"revalidate", "--now", "140", "--ups", "u1"}, 1);
}

UC_TEST(contract_tool, an_option_given_twice_is_refused) {
  const Tool tool;
  UC_REQUIRE(tool.prepare());
  refused_unchanged(tool, {"grant", "--now", "140", "--ups", "u1", "--ref", "g2", "--scope",
                           "bypass_transfer", "--expires", "500", "--expires", "5000"}, 1);
  refused_unchanged(tool, {"revalidate", "--now", "140", "--now", "9000"}, 1);
}

UC_TEST(contract_tool, an_option_without_its_value_never_swallows_the_next_option) {
  const Tool tool;
  UC_REQUIRE(tool.prepare());
  UC_REQUIRE(tool.run({"bind-obligation", "--now", "135", "--ups", "u1", "--ref", "o1", "--load",
                       "l1"}).code == 0);
  // A denial must not become a permission, a suspension not a release.
  refused_unchanged(tool, {"grant", "--now", "140", "--ups", "u1", "--ref", "g2", "--scope",
                           "bypass_transfer", "--authority", "--deny"}, 1);
  refused_unchanged(tool, {"release-obligation", "--now", "140", "--ups", "u1", "--ref", "o1",
                           "--revision", "1", "--authority", "a1", "--reason", "--suspend"}, 1);
  refused_unchanged(tool, {"grant", "--now", "140", "--ups", "u1", "--ref", "g2", "--scope",
                           "bypass_transfer", "--expires"}, 1);
}

UC_TEST(contract_tool, a_number_that_is_none_is_refused_instead_of_replaced_by_the_default) {
  const Tool tool;
  UC_REQUIRE(tool.prepare());
  for (const std::string wrong : {"abc", "5O0", "0x500", "", " 500", "500 ",
                                  "99999999999999999999", "-99999999999999999999"}) {
    refused_unchanged(tool, {"grant", "--now", "140", "--ups", "u1", "--ref", "g2", "--scope",
                             "bypass_transfer", "--expires", wrong}, 1);
  }
  const Words bypass = {"run", "--now", "140", "--ups", "u1", "--command", "enter_static_bypass",
                        "--authority", "g1", "--key", "k1"};
  for (const std::string name :
       {"--epoch", "--incarnation", "--hardware", "--revision", "--dwell"}) {
    Words words = bypass;
    words.insert(words.end(), {name, "1x"});
    refused_unchanged(tool, words, 1);
  }
  refused_unchanged(tool, {"policy", "--now", "140", "--ups", "u1", "--max-age", "6OO"}, 1);
  refused_unchanged(tool, {"observe", "--now", "140", "--ups", "u1", "--observed-at", "x"}, 1);
  refused_unchanged(tool, {"attempts", "--limit", "x"}, 1);
  refused_unchanged(tool, {"history", "--limit", "99999999999999999999"}, 1);
  refused_unchanged(tool, {"status", "--now", "140", "--min-generation", "x"}, 1);
}

UC_TEST(contract_tool, a_negative_epoch_or_incarnation_is_never_adopted) {
  const Tool tool;
  UC_REQUIRE(tool.prepare());
  refused_unchanged(tool, {"adopt-authority", "--now", "140", "--epoch", "-1", "--incarnation",
                           "1"}, 1);
  refused_unchanged(tool, {"adopt-authority", "--now", "140", "--epoch", "1", "--incarnation",
                           "-5"}, 1);
  refused_unchanged(tool, {"adopt-authority", "--now", "140", "--epoch", "2", "--incarnation",
                           "1", "--from-epoch", "-1"}, 1);
  const Finished adopted =
      tool.run({"adopt-authority", "--now", "140", "--epoch", "2", "--incarnation", "1"});
  UC_CHECK_MSG(adopted.code == 0, shown(adopted));
}

UC_TEST(contract_tool, both_halves_of_the_requesting_authority_are_compared) {
  const Tool tool;
  UC_REQUIRE(tool.prepare());
  const Finished finished =
      tool.run({"adopt-authority", "--now", "140", "--epoch", "2", "--incarnation", "1",
                "--from-epoch", "1", "--from-incarnation", "9"});
  UC_CHECK_MSG(finished.code == 2, shown(finished));
  UC_CHECK_EQ(Tool::value(tool.run({"store-audit"}), "epoch"), std::string("1"));
}

UC_TEST(contract_tool, a_mistyped_command_leaves_the_store_as_it_is) {
  const Tool tool;
  UC_REQUIRE(tool.prepare());
  const std::vector<Words> all = {
      {"register", "--ups", "u2", "--hardware", "1", "--lifecycle", "nonsense"},
      {"register", "--ups", "u2", "--hardware", "0"},
      {"grant", "--ups", "u1", "--ref", "g2", "--scope", "nonsense"},
      {"grant", "--ups", "u1", "--ref", "no blanks", "--scope", "bypass_transfer"},
      {"grant", "--ups", "u1", "--ref", "g2"},
      {"revoke-grant", "--ups", "u1", "--ref", "g1"},
      {"bind-obligation", "--ups", "u1", "--ref", "o1", "--load", "l1", "--tier", "nonsense"},
      {"release-obligation", "--ups", "u1", "--ref", "o1", "--authority", "a1"},
      {"policy", "--ups", "u1", "--min-quality", "nonsense"},
      {"observe", "--ups", "u1", "--operating", "nonsense"},
      {"observe", "--ups", "u1", "--bypass-available", "maybe"},
      {"evaluate", "--ups", "u1", "--command", "nonsense"},
      {"run", "--ups", "u1", "--command", "enter_static_bypass", "--key", "a b"},
      {"ack", "--attempt", "1", "--outcome", "nonsense"},
      {"verify", "--attempt", "0"},
      {"abandon", "--attempt", "-1"},
      {"adopt-state", "--ups", "u1", "--operating", "nonsense"},
      {"set-lifecycle", "--ups", "u1", "--lifecycle", "nonsense"},
      {"revalidate", "--epoch", "0"},
  };
  for (Words words : all) {
    words.insert(words.end(), {"--now", "140"});
    refused_unchanged(tool, words, 1);
  }
}

UC_TEST(contract_tool, half_a_quantity_is_refused_instead_of_dropped) {
  const Tool tool;
  UC_REQUIRE(tool.prepare());
  const std::vector<Words> all = {
      {"policy", "--ups", "u1", "--floor-value", "600"},
      {"policy", "--ups", "u1", "--floor-unit", "s"},
      {"grant", "--ups", "u1", "--ref", "g2", "--scope", "test_execution", "--floor-value", "600"},
      {"register", "--ups", "u2", "--hardware", "1", "--floor-value", "600"},
      {"observe", "--ups", "u1", "--reserve-value", "900"},
      {"observe", "--ups", "u1", "--reserve-quality", "measured"},
      {"observe", "--ups", "u1", "--reserve-unknown", "sensor_fault", "--reserve-unit", "s",
       "--reserve-value", "900"},
      {"observe", "--ups", "u1", "--soc-unknown", "sensor_fault", "--soc-value", "9000"},
  };
  for (Words words : all) {
    words.insert(words.end(), {"--now", "140"});
    refused_unchanged(tool, words, 1);
  }
}

UC_TEST(contract_tool, an_empty_value_never_drops_the_check_it_belongs_to) {
  const Tool tool;
  UC_REQUIRE(tool.prepare());
  refused_unchanged(tool, {"status", "--now", "140", "--expect-identity", ""}, 1);
  refused_unchanged(tool, {"revalidate", "--now", "140", "--expect-identity", ""}, 1);
  refused_unchanged(tool, {"policy", "--now", "140", "--ups", "u1", "--min-quality", ""}, 1);
  refused_unchanged(tool, {"observe", "--now", "140", "--ups", "u1", "--reserve-unknown", ""}, 1);
}

UC_TEST(contract_tool, the_identity_and_the_generation_floor_hold_for_every_command) {
  const Tool tool;
  UC_REQUIRE(tool.prepare());
  const std::string other(32, 'a');
  for (const Words& command : std::vector<Words>{
           {"verify-store"},
           {"init", "--now", "500", "--epoch", "1", "--incarnation", "1"},
           {"store-audit"},
           {"history"},
           {"revalidate", "--now", "500"}}) {
    for (const Words& check : std::vector<Words>{{"--min-generation", "1000"},
                                                 {"--expect-identity", other}}) {
      Words words = command;
      words.insert(words.end(), check.begin(), check.end());
      refused_unchanged(tool, words, 1);
    }
  }
  const Finished floor = tool.run({"verify-store", "--min-generation", "7"});
  UC_CHECK_MSG(floor.code == 0, shown(floor));
}

UC_TEST(contract_tool, a_read_only_init_creates_nothing) {
  const Tool tool;
  const Finished finished = tool.run(
      {"init", "--now", "100", "--epoch", "1", "--incarnation", "1", "--read-only"});
  UC_CHECK_MSG(finished.code == 1, shown(finished));
  UC_CHECK(tool.scratch.names("stores").empty());
}

UC_TEST(contract_tool, a_missing_store_is_created_by_init_alone) {
  const Tool tool;
  const std::vector<Words> all = {
      {"register", "--ups", "u1", "--hardware", "1"},
      {"status"},
      {"status", "--ups", "u1"},
      {"battery", "--ups", "u1"},
      {"obligations", "--ups", "u1"},
      {"bind-obligation", "--ups", "u1", "--ref", "o1", "--load", "l1"},
      {"release-obligation", "--ups", "u1", "--ref", "o1", "--revision", "1", "--authority",
       "a1"},
      {"grant", "--ups", "u1", "--ref", "g1", "--scope", "bypass_transfer"},
      {"revoke-grant", "--ups", "u1", "--ref", "g1", "--authority", "a1"},
      {"policy", "--ups", "u1"},
      {"observe", "--ups", "u1"},
      {"readiness", "--ups", "u1"},
      {"evaluate", "--ups", "u1", "--command", "enter_static_bypass"},
      {"run", "--ups", "u1", "--command", "enter_static_bypass", "--key", "k1"},
      {"ack", "--attempt", "1"},
      {"verify", "--attempt", "1"},
      {"abandon", "--attempt", "1", "--reason", "r"},
      {"attempts"},
      {"replay", "--key", "k1"},
      {"adopt-authority", "--epoch", "2", "--incarnation", "1"},
      {"adopt-state", "--ups", "u1", "--operating", "online_normal"},
      {"set-lifecycle", "--ups", "u1", "--lifecycle", "maintenance"},
      {"revalidate"},
      {"history"},
      {"verify-store"},
      {"store-audit"},
  };
  for (Words words : all) {
    words.insert(words.end(), {"--now", "140"});
    const Finished finished = tool.run(words);
    UC_CHECK_MSG(finished.code == 1 && finished.err.find("not_found") != std::string::npos,
                 words.front() + ": " + shown(finished));
    UC_CHECK_MSG(tool.scratch.names("stores").empty(), words.front() + " left a file behind");
  }
}

UC_TEST(contract_tool, every_command_answers_with_one_json_object) {
  const Tool tool;
  const std::vector<std::pair<Words, Words>> all = {
      {{"version"}, {"version"}},
      {{"init", "--now", "100", "--epoch", "1", "--incarnation", "1"}, {"store_identity"}},
      {{"register", "--now", "110", "--ups", "u1", "--hardware", "1", "--lifecycle", "in_service",
        "--operating", "online_normal", "--label", "a \"quoted\" \\ label"}, {"state_revision"}},
      {{"bind-obligation", "--now", "111", "--ups", "u1", "--ref", "o1", "--load", "l1"},
       {"obligation", "load", "revision", "state", "binds"}},
      {{"obligations", "--now", "112", "--ups", "u1"}, {"obligations"}},
      {{"release-obligation", "--now", "113", "--ups", "u1", "--ref", "o1", "--revision", "1",
        "--authority", "a1", "--reason", "a \"reason\" \\"}, {"obligation", "state", "revision"}},
      {{"grant", "--now", "114", "--ups", "u1", "--ref", "g1", "--scope", "bypass_transfer"},
       {"grant", "scope", "allowed", "epoch", "incarnation", "revision"}},
      {{"grant", "--now", "114", "--ups", "u1", "--ref", "g2", "--scope", "bypass_transfer",
        "--deny"}, {"allowed"}},
      {{"revoke-grant", "--now", "115", "--ups", "u1", "--ref", "g2", "--authority", "a1"},
       {"grant", "revoked_at"}},
      {{"policy", "--now", "116", "--ups", "u1", "--max-age", "600"}, {"ups", "state_revision"}},
      {{"observe", "--now", "117", "--ups", "u1", "--operating", "online_normal",
        "--bypass-kind", "static", "--bypass-available", "true", "--bypass-qualified", "true",
        "--synchronized", "true", "--transfer-ready", "true", "--battery-ready", "true"},
       {"evidence", "contradictory", "generation"}},
      {{"status", "--now", "118"}, {"unit_list", "units"}},
      {{"status", "--now", "118", "--ups", "u1"}, {"label", "state_basis"}},
      {{"battery", "--now", "118", "--ups", "u1"}, {"reserve_outcome", "observation_age"}},
      {{"readiness", "--now", "118", "--ups", "u1"}, {"blockers"}},
      {{"evaluate", "--now", "118", "--ups", "u1", "--command", "enter_static_bypass",
        "--authority", "g1"}, {"allowed", "findings", "warnings"}},
      {{"run", "--now", "119", "--ups", "u1", "--command", "enter_static_bypass", "--authority",
        "g1", "--key", "k1", "--ack", "no-response"}, {"attempt", "phase", "evidence_class"}},
      {{"ack", "--now", "120", "--attempt", "1", "--detail", "a \"detail\" \\"}, {"ack"}},
      {{"attempts"}, {"attempts"}},
      {{"replay", "--key", "k1"}, {"attempt"}},
      {{"observe", "--now", "121", "--ups", "u1", "--operating", "static_bypass"}, {"evidence"}},
      {{"verify", "--now", "122", "--attempt", "1"}, {"verified"}},
      {{"adopt-state", "--now", "123", "--ups", "u1", "--operating", "online_normal"},
       {"ups", "operating", "state_basis", "state_revision"}},
      {{"set-lifecycle", "--now", "124", "--ups", "u1", "--lifecycle", "maintenance"},
       {"ups", "lifecycle", "state_revision"}},
      {{"adopt-authority", "--now", "125", "--epoch", "2", "--incarnation", "1"},
       {"epoch", "incarnation", "generation"}},
      {{"revalidate", "--now", "126"}, {"revalidated_at"}},
      {{"history"}, {"store", "generation", "operation_count", "commits"}},
      {{"verify-store"}, {"store", "verified", "generation", "canonical_digest"}},
      {{"store-audit"}, {"canonical_digest", "recorded_path"}},
  };
  for (const auto& [command, fields] : all) {
    Words words = command;
    words.push_back("--json");
    const Finished finished = command.front() == "version" ? tool.words(words) : tool.run(words);
    UC_CHECK_MSG(finished.code == 0, command.front() + ": " + shown(finished));
    const auto object = JsonReader::object(finished.out);
    UC_CHECK_MSG(object.has_value(), command.front() + " is no JSON object: " + finished.out);
    for (const std::string& field : fields) {
      UC_CHECK_MSG(object.has_value() && object->count(field) == 1,
                   command.front() + " has no field " + field + ": " + finished.out);
    }
  }
}

UC_TEST(contract_tool, every_error_is_a_json_object_as_well) {
  const Tool tool;
  UC_REQUIRE(tool.prepare());
  const std::vector<std::pair<Words, int>> all = {
      {{"nonsense", "--json"}, 1},
      {{"status", "--json"}, 1},
      {{"status", "--now", "x\"\\\x01", "--json"}, 1},
      {{"status", "--now", "140", "extra\nword", "--json"}, 1},
      {{"status", "--now", "140", "--ups", "missing", "--json"}, 1},
      {{"replay", "--key", "missing", "--json"}, 1},
      {{"verify", "--now", "140", "--attempt", "7", "--json"}, 1},
      {{"set-lifecycle", "--now", "141", "--ups", "u1", "--lifecycle", "commissioning", "--json"},
       2},
      {{"adopt-authority", "--now", "142", "--epoch", "1", "--incarnation", "1", "--json"}, 2},
      {{"grant", "--now", "50", "--ups", "u1", "--ref", "g2", "--scope", "test_execution", "--json"},
       2},
  };
  for (const auto& [words, code] : all) {
    const Finished finished = tool.run(words);
    UC_CHECK_MSG(finished.code == code, words.front() + ": " + shown(finished));
    const auto object = JsonReader::object(finished.out);
    UC_CHECK_MSG(object.has_value() && object->count("error") == 1 &&
                     !object->at("error").empty(),
                 words.front() + ": no error object: " + shown(finished));
  }
}

UC_TEST(contract_tool, labels_reasons_and_paths_of_any_letters_come_back_as_they_were_given) {
  const Tool tool("Z\xC3\xBCrich \xE6\x9D\xB1\xE4\xBA\xAC (1).upsstore");
  const std::string label = "Geb\xC3\xA4ude \xE2\x82\xAC \xF0\x9F\x94\x8B \"A\" \\ {b}";
  const Finished init =
      tool.run({"init", "--now", "100", "--epoch", "1", "--incarnation", "1", "--json"});
  UC_CHECK_MSG(init.code == 0, shown(init));
  const Finished registered = tool.run({"register", "--now", "110", "--ups", "u1", "--hardware",
                                        "1", "--label", label, "--note", label, "--json"});
  UC_CHECK_MSG(registered.code == 0, shown(registered));
  for (const Words& words : std::vector<Words>{{"status", "--now", "120", "--json"},
                                               {"history", "--json"},
                                               {"verify-store", "--json"},
                                               {"store-audit", "--json"}}) {
    const Finished finished = tool.run(words);
    const auto object = JsonReader::object(finished.out);
    UC_CHECK_MSG(finished.code == 0 && object.has_value() && object->count("store") == 1 &&
                     object->at("store") == tool.store,
                 words.front() + ": " + shown(finished));
  }
  const auto status =
      JsonReader::object(tool.run({"status", "--now", "120", "--ups", "u1", "--json"}).out);
  UC_CHECK(status.has_value() && status->count("label") == 1 && status->at("label") == label);
}

UC_TEST(contract_tool, a_relative_store_path_names_the_same_store) {
  const Tool tool("a b.upsstore");
  UC_REQUIRE(tool.prepare());
  for (const std::string name : {"a b.upsstore", "./a b.upsstore", "../stores/a b.upsstore"}) {
    const Finished finished = tool.words({"store-audit", "--store", name});
    UC_CHECK_MSG(finished.code == 0 && Tool::value(finished, "path_binding_matches") == "true",
                 name + ": " + shown(finished));
    const Finished bound = tool.words({"history", "--store", name, "--enforce-path-binding"});
    UC_CHECK_MSG(bound.code == 0, name + ": " + shown(bound));
  }
}

UC_TEST(contract_tool, a_request_the_model_refuses_exits_with_two) {
  const Tool tool;
  UC_REQUIRE(tool.prepare());
  UC_REQUIRE(tool.run({"bind-obligation", "--now", "131", "--ups", "u1", "--ref", "o1", "--load",
                       "l1"}).code == 0);
  const std::vector<Words> all = {
      {"register", "--now", "140", "--ups", "u1", "--hardware", "1"},
      {"grant", "--now", "140", "--ups", "u1", "--ref", "g1", "--scope", "bypass_transfer"},
      {"set-lifecycle", "--now", "140", "--ups", "u1", "--lifecycle", "commissioning"},
      {"set-lifecycle", "--now", "140", "--ups", "u1", "--lifecycle", "decommissioned"},
      {"adopt-authority", "--now", "140", "--epoch", "1", "--incarnation", "1"},
      {"release-obligation", "--now", "140", "--ups", "u1", "--ref", "o1", "--revision", "9",
       "--authority", "a1"},
      {"observe", "--now", "140", "--ups", "u1", "--epoch", "9"},
      {"observe", "--now", "140", "--ups", "u1", "--incarnation", "9"},
      {"observe", "--now", "140", "--ups", "u1", "--hardware", "9"},
      {"policy", "--now", "140", "--ups", "u1", "--revision", "1"},
      {"observe", "--now", "139", "--ups", "u1"},
  };
  for (const Words& words : all) {
    const Finished finished = tool.run(words);
    UC_CHECK_MSG(finished.code == 2 && finished.err.compare(0, 7, "error: ") == 0,
                 words.front() + ": " + shown(finished));
  }
  const Finished missing = tool.run({"evaluate", "--now", "140", "--ups", "none", "--command",
                                     "enter_static_bypass"});
  UC_CHECK_MSG(missing.code == 1, shown(missing));
}

UC_TEST(contract_tool, every_override_produces_its_stale_refusal) {
  const Tool tool;
  UC_REQUIRE(tool.prepare());
  UC_REQUIRE(tool.run({"adopt-authority", "--now", "131", "--epoch", "3", "--incarnation", "3"})
                 .code == 0);
  const std::vector<Words> all = {{"--epoch", "2", "stale_epoch"},
                                  {"--incarnation", "2", "stale_incarnation"},
                                  {"--hardware", "2", "stale_hardware_generation"},
                                  {"--revision", "1", "stale_revision"}};
  for (const Words& one : all) {
    const Finished evaluated =
        tool.run({"evaluate", "--now", "140", "--ups", "u1", "--command", "enter_static_bypass",
                  "--authority", "g1", one[0], one[1]});
    UC_CHECK_MSG(evaluated.code == 2 && Tool::value(evaluated, "primary") == one[2],
                 shown(evaluated));
    const Finished submitted = tool.enter_bypass("140", "k" + one[0], {one[0], one[1]});
    UC_CHECK_MSG(submitted.code == 2 && Tool::value(submitted, "refusal") == one[2],
                 shown(submitted));
  }
}

UC_TEST(contract_tool, a_command_needs_the_key_that_identifies_it) {
  const Tool tool;
  UC_REQUIRE(tool.prepare());
  // A key of the tool's own would answer the next command with the result of this one.
  refused_unchanged(tool, {"run", "--now", "140", "--ups", "u1", "--command",
                           "enter_static_bypass", "--authority", "g1"}, 1);
  UC_CHECK_EQ(Tool::value(tool.run({"attempts"}), "count"), std::string("0"));
}

UC_TEST(contract_tool, the_same_command_repeated_later_returns_its_first_result) {
  const Tool tool;
  UC_REQUIRE(tool.prepare());
  const std::string effects = tool.scratch.file("effects.log");
  const Finished first = tool.enter_bypass("140", "k1", {"--effects-log", effects});
  UC_CHECK_MSG(first.code == 0, shown(first));
  UC_REQUIRE(tool.observe("150", "static_bypass", "ev-2").code == 0);
  const std::string line = read_bytes(effects);
  UC_CHECK(!line.empty());
  const auto before = tool.files();
  // Word for word the first command, although the store has moved on to a later instant.
  const Finished second = tool.enter_bypass("140", "k1", {"--effects-log", effects});
  UC_CHECK_MSG(second.code == 0 && Tool::value(second, "attempt") == "1", shown(second));
  UC_CHECK(tool.files() == before);
  UC_CHECK_EQ(read_bytes(effects), line);
}

UC_TEST(contract_tool, a_used_key_with_another_request_is_refused_and_changes_nothing) {
  const Tool tool;
  UC_REQUIRE(tool.prepare());
  UC_REQUIRE(tool.enter_bypass("140", "k1").code == 0);
  refused_unchanged(tool, {"run", "--now", "150", "--ups", "u1", "--command", "start_self_test",
                           "--authority", "g1", "--key", "k1"}, 1);
  refused_unchanged(tool, {"run", "--now", "150", "--ups", "u1", "--command",
                           "enter_static_bypass", "--authority", "g1", "--dwell", "5", "--key",
                           "k1"}, 1);
}

UC_TEST(contract_tool, the_limit_of_the_history_counts_the_commits_it_shows) {
  const Tool tool;
  UC_REQUIRE(tool.prepare());
  const Finished finished = tool.run({"history", "--ups", "u1", "--limit", "3"});
  UC_CHECK_MSG(finished.code == 0, shown(finished));
  std::size_t shown_commits = 0;
  for (std::size_t at = finished.out.find("commit generation="); at != std::string::npos;
       at = finished.out.find("commit generation=", at + 1)) {
    ++shown_commits;
  }
  UC_CHECK_MSG(shown_commits == 3, shown(finished));
}

UC_TEST(contract_tool, a_result_that_cannot_be_written_is_an_error) {
  const Tool tool;
  UC_REQUIRE(tool.prepare());
  for (const Words& words : std::vector<Words>{
           {"version"},
           {"help"},
           {"status", "--store", tool.store, "--now", "140"},
           {"status", "--store", tool.store, "--now", "140", "--json"},
           {"store-audit", "--store", tool.store}}) {
    const Finished finished = tool.words(words, false);
    UC_CHECK_MSG(finished.code == 1 && !finished.err.empty(),
                 words.front() + ": " + shown(finished));
  }
}

UC_TEST(contract_tool, an_explicit_unknown_stays_unknown_and_keeps_its_reason) {
  const Tool tool;
  UC_REQUIRE(tool.prepare());
  UC_REQUIRE(tool.run({"observe", "--now", "140", "--ups", "u1", "--operating", "online_normal",
                       "--reserve-unknown", "sensor_fault", "--soc-unknown",
                       "communication_lost"}).code == 0);
  const Finished text = tool.run({"battery", "--now", "141", "--ups", "u1"});
  UC_CHECK_EQ(Tool::value(text, "reserve"), std::string("unknown"));
  UC_CHECK_EQ(Tool::value(text, "reserve_unknown_reason"), std::string("sensor_fault"));
  UC_CHECK_EQ(Tool::value(text, "state_of_charge"), std::string("unknown"));
  const auto object =
      JsonReader::object(tool.run({"battery", "--now", "141", "--ups", "u1", "--json"}).out);
  UC_CHECK(object.has_value() && object->at("reserve_state") == "unknown" &&
           object->at("reserve_unknown_reason") == "sensor_fault");
  UC_REQUIRE(tool.run({"grant", "--now", "142", "--ups", "u1", "--ref", "gt", "--scope",
                       "test_execution"}).code == 0);
  const Finished test = tool.run({"evaluate", "--now", "143", "--ups", "u1", "--command",
                                  "start_battery_test", "--authority", "gt"});
  UC_CHECK_MSG(test.code == 2 && Tool::value(test, "reserve") == "indeterminate", shown(test));
}

UC_TEST(contract_tool, an_acknowledgement_is_labelled_synthetic_and_never_shown_as_an_effect) {
  const Tool tool;
  UC_REQUIRE(tool.prepare());
  const Finished issued = tool.enter_bypass("140", "k1");
  UC_CHECK_EQ(Tool::value(issued, "phase"), std::string("acknowledged"));
  UC_CHECK_EQ(Tool::value(issued, "verified"), std::string("not_evaluated"));
  UC_CHECK_EQ(Tool::value(issued, "evidence_class"), std::string("SYNTHETIC"));
  for (const Words& words : std::vector<Words>{{"attempts"}, {"replay", "--key", "k1"}}) {
    UC_CHECK(tool.run(words).out.find("evidence_class=SYNTHETIC") != std::string::npos);
  }
  UC_CHECK_EQ(Tool::value(tool.run({"status", "--now", "141", "--ups", "u1"}), "operating"),
              std::string("online_normal"));
}
