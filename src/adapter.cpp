#include "ups_control/adapter.hpp"

#include <fstream>
#include <mutex>
#include <string>

namespace ups_control {
namespace {

/// The engine calls an adapter with no lock held, so several threads may be in the
/// simulator at once. One lock for all instances: two of them may share a log.
std::mutex& issue_mutex() {
  static std::mutex mutex;
  return mutex;
}

}  // namespace

bool AdapterCapabilities::supports(CommandKind kind) const noexcept {
  return (supported_commands & command_kind_bit(kind)) != 0;
}

std::uint32_t command_kind_bit(CommandKind kind) noexcept {
  const auto index = static_cast<unsigned>(kind);
  if (index >= 32u) {
    return 0;
  }
  return 1u << index;
}

std::uint32_t all_command_kinds_mask() noexcept {
  std::uint32_t mask = 0;
  for (int index = 1; index <= static_cast<int>(CommandKind::ClearFaults); ++index) {
    mask |= command_kind_bit(static_cast<CommandKind>(index));
  }
  return mask;
}

SyntheticAdapter::SyntheticAdapter(Script script) : script_(std::move(script)) {
  if (script_.supported_commands == 0xFFFFFFFFu) {
    script_.supported_commands = all_command_kinds_mask();
  }
}

AdapterCapabilities SyntheticAdapter::capabilities() const {
  AdapterCapabilities capabilities;
  capabilities.id = AdapterId::parse("synthetic").value();
  capabilities.supported_commands = script_.supported_commands;
  capabilities.reports_transfer_status = true;
  capabilities.reports_battery_evidence = true;
  capabilities.evidence = EvidenceClass::Synthetic;
  return capabilities;
}

std::uint64_t SyntheticAdapter::issue_count() const noexcept {
  const std::lock_guard<std::mutex> guard(issue_mutex());
  return issue_count_;
}

AdapterIssueResult SyntheticAdapter::issue(const AdapterPlan& plan) {
  AdapterIssueResult result;
  if (!capabilities().supports(plan.command)) {
    result.outcome = AckOutcome::Unsupported;
    result.detail = "the synthetic device does not implement " + std::string(to_string(plan.command));
    return result;
  }
  const std::lock_guard<std::mutex> guard(issue_mutex());
  if (!script_.effects_log.empty()) {
    std::ofstream stream(script_.effects_log, std::ios::binary | std::ios::app);
    stream << "issue attempt=" << plan.attempt.value() << " ups=" << plan.ups.value()
           << " hardware=" << plan.hardware.value() << " command=" << to_string(plan.command)
           << " at=" << plan.issued_at.value() << "\n";
    stream.flush();
    if (!stream) {
      // Nothing is acknowledged that an observer of the log could not see.
      result.outcome = AckOutcome::Rejected;
      result.detail = "the synthetic device did not act: its effects log cannot be written";
      return result;
    }
  }
  ++issue_count_;
  const auto found = script_.acknowledgements.find(plan.command);
  result.outcome = found == script_.acknowledgements.end() ? AckOutcome::Accepted : found->second;
  result.detail = script_.detail.empty() ? std::string("synthetic adapter acknowledgement")
                                         : script_.detail;
  return result;
}

}  // namespace ups_control
