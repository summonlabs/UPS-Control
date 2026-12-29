#include "proc.hpp"

#include <chrono>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>
#include <thread>
#include <utility>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <process.h>
#include <windows.h>
#else
#include <cerrno>
#include <csignal>
#include <fcntl.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
extern char** environ;
#endif

namespace uc_test {
namespace {

void sleep_briefly() { std::this_thread::sleep_for(std::chrono::milliseconds(5)); }

#if defined(_WIN32)
/// One argument as the child's command-line parser reads it back: always in
/// quotes, so that an empty argument survives, with the backslashes in front of a
/// quote doubled.
std::wstring quote_argument(const std::string& value) {
  std::wstring quoted = L"\"";
  std::size_t backslashes = 0;
  for (const wchar_t character : std::filesystem::path(value).wstring()) {
    if (character == L'\\') {
      ++backslashes;
      continue;
    }
    quoted.append(character == L'"' ? backslashes * 2 + 1 : backslashes, L'\\');
    backslashes = 0;
    quoted += character;
  }
  quoted.append(backslashes * 2, L'\\');
  quoted += L'"';
  return quoted;
}

/// The children of this process end with it, however it ends.
HANDLE children_job() {
  static const HANDLE job = [] {
    const HANDLE created = ::CreateJobObjectW(nullptr, nullptr);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    ::SetInformationJobObject(created, JobObjectExtendedLimitInformation, &limits, sizeof(limits));
    return created;
  }();
  return job;
}

/// Starts a process, with both of its outputs in `output` when one is given.
/// Returns its handle, or a null pointer.
HANDLE start_process(const std::string& executable, const std::vector<std::string>& arguments,
                     HANDLE output) {
  std::wstring line = quote_argument(executable);
  for (const std::string& argument : arguments) {
    line += L' ';
    line += quote_argument(argument);
  }
  STARTUPINFOW startup{};
  startup.cb = sizeof(startup);
  if (output != nullptr) {
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdInput = ::GetStdHandle(STD_INPUT_HANDLE);
    startup.hStdOutput = output;
    startup.hStdError = output;
  }
  PROCESS_INFORMATION information{};
  if (::CreateProcessW(std::filesystem::path(executable).c_str(), line.data(), nullptr, nullptr,
                       TRUE, 0, nullptr, nullptr, &startup, &information) == 0) {
    return nullptr;
  }
  ::AssignProcessToJobObject(children_job(), information.hProcess);
  ::CloseHandle(information.hThread);
  return information.hProcess;
}

int finish_process(HANDLE process) {
  DWORD code = 0;
  ::WaitForSingleObject(process, INFINITE);
  ::GetExitCodeProcess(process, &code);
  ::CloseHandle(process);
  return static_cast<int>(code);
}
#else
/// Starts a process, with both of its outputs in `output_file` when one is given.
/// Returns its identifier, or zero.
pid_t start_process(const std::string& executable, const std::vector<std::string>& arguments,
                    const char* output_file) {
  std::vector<std::string> storage{executable};
  storage.insert(storage.end(), arguments.begin(), arguments.end());
  std::vector<char*> argv;
  for (std::string& argument : storage) {
    argv.push_back(argument.data());
  }
  argv.push_back(nullptr);
  posix_spawn_file_actions_t actions;
  if (posix_spawn_file_actions_init(&actions) != 0) {
    return 0;
  }
  bool ready = true;
  if (output_file != nullptr) {
    ready = posix_spawn_file_actions_addopen(&actions, 1, output_file,
                                             O_WRONLY | O_CREAT | O_TRUNC, 0600) == 0 &&
            posix_spawn_file_actions_adddup2(&actions, 1, 2) == 0;
  }
  pid_t pid = 0;
  if (!ready ||
      posix_spawn(&pid, executable.c_str(), &actions, nullptr, argv.data(), environ) != 0) {
    pid = 0;
  }
  posix_spawn_file_actions_destroy(&actions);
  return pid;
}

bool finish_process(pid_t pid, int& exit_code) {
  int status = 0;
  while (::waitpid(pid, &status, 0) < 0) {
    if (errno != EINTR) {
      return false;
    }
  }
  exit_code = WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
  return true;
}
#endif

}  // namespace

std::uint64_t current_pid() {
#if defined(_WIN32)
  return static_cast<std::uint64_t>(_getpid());
#else
  return static_cast<std::uint64_t>(::getpid());
#endif
}

std::string probe_path() { return std::string(UC_PROBE_EXECUTABLE); }

std::string cli_path() {
#if defined(UC_CLI_EXECUTABLE)
  return std::string(UC_CLI_EXECUTABLE);
#else
  return std::string();  // built without the tool
#endif
}

bool spawn_nowait(const std::string& executable, const std::vector<std::string>& arguments,
                  std::string& error) {
#if defined(_WIN32)
  // The handle is intentionally not closed: the test process owns at most a handful
  // of them, and while it is open the operating system gives the child's identifier,
  // which the child writes to its ready file, to no other process.
  const bool started = start_process(executable, arguments, nullptr) != nullptr;
#else
  const bool started = start_process(executable, arguments, nullptr) != 0;
#endif
  if (!started) {
    error = "could not start the probe process";
  }
  return started;
}

bool spawn_wait(const std::string& executable, const std::vector<std::string>& arguments,
                int& exit_code, std::string& error) {
#if defined(_WIN32)
  const HANDLE process = start_process(executable, arguments, nullptr);
  if (process == nullptr) {
    error = "could not start the probe process";
    return false;
  }
  exit_code = finish_process(process);
  return true;
#else
  const pid_t pid = start_process(executable, arguments, nullptr);
  if (pid == 0) {
    error = "could not start the probe process";
    return false;
  }
  if (!finish_process(pid, exit_code)) {
    error = "could not wait for the probe process";
    return false;
  }
  return true;
#endif
}

bool run_captured(const std::string& executable, const std::vector<std::string>& arguments,
                  const std::filesystem::path& output_file, int& exit_code, std::string& error) {
#if defined(_WIN32)
  // No shell in between: an argument reaches the program as it is, whatever
  // characters it holds.
  SECURITY_ATTRIBUTES inherited{};
  inherited.nLength = sizeof(inherited);
  inherited.bInheritHandle = TRUE;
  const HANDLE output =
      ::CreateFileW(output_file.c_str(), GENERIC_WRITE,
                    FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, &inherited,
                    CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (output == INVALID_HANDLE_VALUE) {
    error = "could not create '" + output_file.string() + "'";
    return false;
  }
  const HANDLE process = start_process(executable, arguments, output);
  ::CloseHandle(output);
  if (process == nullptr) {
    error = "could not run '" + executable + "'";
    return false;
  }
  exit_code = finish_process(process);
  return true;
#else
  const pid_t pid = start_process(executable, arguments, output_file.c_str());
  if (pid == 0 || !finish_process(pid, exit_code)) {
    error = "could not run '" + executable + "'";
    return false;
  }
  return true;
#endif
}

bool terminate_process(std::uint64_t pid, std::string& error) {
#if defined(_WIN32)
  const HANDLE process =
      ::OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, static_cast<DWORD>(pid));
  bool ended = false;
  if (process != nullptr) {
    ended = ::TerminateProcess(process, 1) != 0 &&
            ::WaitForSingleObject(process, INFINITE) == WAIT_OBJECT_0;
    ::CloseHandle(process);
  }
#else
  const bool ended = pid > 1 && ::kill(static_cast<pid_t>(pid), SIGKILL) == 0;
#endif
  if (!ended) {
    error = "could not terminate process " + std::to_string(pid);
  }
  return ended;
}

bool wait_for_file(const std::filesystem::path& path, int attempts, std::string& error) {
  for (int attempt = 0; attempt < attempts; ++attempt) {
    std::error_code status_error;
    const auto size = std::filesystem::file_size(path, status_error);
    if (!status_error && size > 0) {
      return true;
    }
    sleep_briefly();
  }
  error = "the probe never produced '" + path.string() + "'";
  return false;
}

std::vector<std::string> read_lines(const std::filesystem::path& path) {
  std::vector<std::string> lines;
  std::ifstream stream(path, std::ios::binary);
  std::string line;
  while (std::getline(stream, line)) {
    if (!line.empty() && line.back() == '\r') {
      line.pop_back();
    }
    lines.push_back(line);
  }
  return lines;
}

std::map<std::string, std::string> read_key_values(const std::filesystem::path& path) {
  std::map<std::string, std::string> values;
  std::ifstream stream(path, std::ios::binary);
  std::string line;
  while (std::getline(stream, line)) {
    if (!line.empty() && line.back() == '\r') {
      line.pop_back();
    }
    const std::size_t equals = line.find('=');
    if (equals == std::string::npos) {
      continue;
    }
    values[line.substr(0, equals)] = line.substr(equals + 1);
  }
  return values;
}

std::uint64_t read_pid(const std::filesystem::path& ready_file) {
  const std::map<std::string, std::string> values = read_key_values(ready_file);
  const auto found = values.find("pid");
  if (found == values.end()) {
    return 0;
  }
  return std::strtoull(found->second.c_str(), nullptr, 10);
}

}  // namespace uc_test
