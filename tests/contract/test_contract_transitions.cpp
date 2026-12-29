// The two graphs, the consistency of the two axes, and what they mean for every command.

#include <string>
#include <vector>

#include "contract/verdict.hpp"

using namespace ups_control;
using namespace uc_test;

UC_TEST(contract_transitions, every_operating_pair_follows_the_table) {
  for (const OperatingState from : all_operating()) {
    const States row = operating_row(from);
    std::vector<OperatingState> successors;
    for (const OperatingState to : all_operating()) {
      UC_CHECK_MSG(is_legal_operating_transition(from, to) == (row.count(to) != 0),
                   std::string(to_string(from)) + " -> " + to_string(to));
      if (row.count(to) != 0) {
        successors.push_back(to);
      }
    }
    UC_CHECK_MSG(legal_successors(from) == successors, std::string("successors of ") + to_string(from));
    UC_CHECK_EQ(is_terminal(from), from == OperatingState::Retired);
  }
}

UC_TEST(contract_transitions, every_lifecycle_pair_follows_the_table) {
  using L = LifecycleState;
  const std::vector<std::pair<L, std::set<L>>> table = {
      {L::Commissioning, {L::Standby, L::InService, L::Decommissioned}},
      {L::Standby, {L::InService, L::Maintenance, L::Faulted, L::Decommissioned}},
      {L::InService, {L::Maintenance, L::Degraded, L::Faulted, L::Standby, L::Isolated, L::Decommissioned}},
      {L::Maintenance, {L::InService, L::Standby, L::Isolated, L::Faulted, L::Decommissioned}},
      {L::Degraded, {L::InService, L::Maintenance, L::Faulted, L::Isolated, L::Decommissioned}},
      {L::Faulted, {L::InService, L::Degraded, L::Maintenance, L::Isolated, L::Decommissioned}},
      {L::Isolated, {L::Maintenance, L::Standby, L::Decommissioned}},
      {L::Decommissioned, {}}};
  for (const auto& [from, row] : table) {
    for (const L to : all_lifecycle()) {
      UC_CHECK_MSG(is_legal_lifecycle_transition(from, to) == (row.count(to) != 0),
                   std::string(to_string(from)) + " -> " + to_string(to));
    }
    UC_CHECK_EQ(lifecycle_permits_control(from), lifecycle_lets_control(from));
    UC_CHECK_EQ(is_terminal(from), from == L::Decommissioned);
  }
}

UC_TEST(contract_transitions, every_pair_of_the_two_axes_follows_the_table) {
  for (const LifecycleState lifecycle : all_lifecycle()) {
    for (const OperatingState operating : all_operating()) {
      UC_CHECK_MSG(is_consistent(lifecycle, operating) == pair_is_consistent(lifecycle, operating),
                   std::string(to_string(lifecycle)) + " with " + to_string(operating));
    }
  }
}

UC_TEST(contract_transitions, a_lifecycle_state_that_does_not_exist_is_consistent_with_nothing) {
  for (const int value : {0, 9, 255}) {
    for (const OperatingState operating : all_operating()) {
      UC_CHECK_MSG(!is_consistent(static_cast<LifecycleState>(value), operating),
                   std::to_string(value) + " with " + to_string(operating));
    }
  }
}

UC_TEST(contract_transitions, every_command_from_every_state_follows_both_tables) {
  for (const Operation& row : operations()) {
    UC_CHECK_EQ(canonical_target(row.kind).value(), row.target);
    UC_CHECK_EQ(required_scope(row.kind).value(), row.scope);
    UC_CHECK_EQ(requires_reserve(row.kind), row.reserve);
    UC_CHECK_EQ(drops_protection(row.kind), row.drops);
    for (const LifecycleState lifecycle : all_lifecycle()) {
      for (const OperatingState operating : all_operating()) {
        Unit unit;
        unit.record.lifecycle = lifecycle;
        unit.record.operating = operating;
        const ControlCommand request = unit.command(row.kind);
        check_report(unit.ask(request), lawful(unit, request),
                     std::string(to_string(row.kind)) + " in " + to_string(lifecycle) + "/" +
                         to_string(operating));
      }
    }
  }
}
