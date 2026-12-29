#include "detail/platform_io.hpp"

#include <cerrno>
#include <chrono>
#include <cstring>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <fcntl.h>
#include <io.h>
#include <process.h>
#include <stdio.h>
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#endif

#include "detail/crash.hpp"

namespace ups_control::detail {
namespace {

Status error_from_errno(const std::filesystem::path& path, const char* what, int error) {
  StatusCode code = StatusCode::IoFailure;
  if (error == EACCES || error == EPERM) {
    code = StatusCode::PermissionDenied;
  } else if (error == ENOENT) {
    code = StatusCode::NotFound;
  }
  return Status::error(code, std::string(what) + " '" + path_utf8(path) + "' failed: " +
                                 std::generic_category().message(error));
}

#if defined(_WIN32)
Status error_from_system(const std::filesystem::path& path, const char* what, DWORD error) {
  StatusCode code = StatusCode::IoFailure;
  if (error == ERROR_ACCESS_DENIED || error == ERROR_SHARING_VIOLATION || error == ERROR_LOCK_VIOLATION) {
    code = StatusCode::PermissionDenied;
  } else if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) {
    return Status::error(StatusCode::NotFound, "file not found: '" + path_utf8(path) + "'");
  }
  return Status::error(code, std::string(what) + " '" + path_utf8(path) + "' failed: " +
                                 std::system_category().message(static_cast<int>(error)));
}

/// Another program (a reader, a backup, a scan, a writer that replaces the file) can
/// stand in the way of an operation for a moment. Waits a little and says whether to
/// try again, for about two seconds altogether. A directory or a read-only file in the
/// way does not pass by itself and is reported at once.
class Patience {
 public:
  bool wait_out(DWORD error, const std::filesystem::path& path) {
    if (error != ERROR_ACCESS_DENIED && error != ERROR_SHARING_VIOLATION &&
        error != ERROR_LOCK_VIOLATION) {
      return false;
    }
    const DWORD attributes = ::GetFileAttributesW(path.wstring().c_str());
    if (attributes != INVALID_FILE_ATTRIBUTES &&
        (attributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_READONLY)) != 0) {
      return false;
    }
    if (std::chrono::steady_clock::now() - started_ > std::chrono::seconds(2)) {
      return false;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(pause_));
    pause_ = pause_ < 16 ? pause_ * 2 : 16;
    return true;
  }

 private:
  std::chrono::steady_clock::time_point started_ = std::chrono::steady_clock::now();
  int pause_ = 1;
};
#endif

}  // namespace

std::uint64_t current_process_id() noexcept {
#if defined(_WIN32)
  return static_cast<std::uint64_t>(_getpid());
#else
  return static_cast<std::uint64_t>(::getpid());
#endif
}

std::string path_utf8(const std::filesystem::path& path) {
  const std::u8string utf8 = path.u8string();
  return std::string(utf8.begin(), utf8.end());
}

Result<std::uint64_t> file_size(const std::filesystem::path& path) {
#if defined(_WIN32)
  // Asked of the opened file: a library may give the size of a link instead, or one for a
  // link that resolves nowhere.
  HANDLE file = INVALID_HANDLE_VALUE;
  for (Patience patience;;) {
    file = ::CreateFileW(path.wstring().c_str(), FILE_READ_ATTRIBUTES,
                         FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                         FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (file != INVALID_HANDLE_VALUE) {
      break;
    }
    const DWORD open_error = ::GetLastError();
    if (!patience.wait_out(open_error, path)) {
      return error_from_system(path, "inspecting", open_error);
    }
  }
  BY_HANDLE_FILE_INFORMATION found{};
  const BOOL answered = ::GetFileInformationByHandle(file, &found);
  const DWORD failure = ::GetLastError();
  ::CloseHandle(file);
  if (answered == 0) {
    return error_from_system(path, "reading the size of", failure);
  }
  if ((found.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
    return Status::error(StatusCode::IoFailure, "'" + path_utf8(path) + "' is a directory");
  }
  return (static_cast<std::uint64_t>(found.nFileSizeHigh) << 32u) | found.nFileSizeLow;
#else
  std::error_code error;
  const std::uintmax_t size = std::filesystem::file_size(path, error);
  if (error) {
    if (error == std::errc::no_such_file_or_directory) {
      return Status::error(StatusCode::NotFound, "file not found: '" + path_utf8(path) + "'");
    }
    return Status::error(StatusCode::IoFailure,
                         "could not read the size of '" + path_utf8(path) + "': " + error.message());
  }
  return static_cast<std::uint64_t>(size);
#endif
}

Result<std::vector<std::byte>> read_file_bounded(const std::filesystem::path& path,
                                                 std::uint64_t max_bytes) {
  const auto too_large = [&](std::uint64_t size) {
    return Status::error(StatusCode::LimitExceeded,
                         "artifact '" + path_utf8(path) + "' is " + std::to_string(size) +
                             " bytes, above the configured limit of " +
                             std::to_string(max_bytes) + " bytes");
  };
  // The size is that of the file that is open, not of whatever carries the name now.
  std::vector<std::byte> buffer;
#if defined(_WIN32)
  // Shared with everybody: a reader refuses neither another reader nor the writer.
  HANDLE file = INVALID_HANDLE_VALUE;
  for (Patience patience;;) {
    file = ::CreateFileW(path.wstring().c_str(), GENERIC_READ,
                         FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                         FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file != INVALID_HANDLE_VALUE) {
      break;
    }
    const DWORD open_error = ::GetLastError();
    if (!patience.wait_out(open_error, path)) {
      return error_from_system(path, "opening", open_error);
    }
  }
  LARGE_INTEGER size{};
  if (::GetFileSizeEx(file, &size) == 0 || size.QuadPart < 0) {
    const DWORD size_error = ::GetLastError();
    ::CloseHandle(file);
    return error_from_system(path, "reading the size of", size_error);
  }
  if (static_cast<std::uint64_t>(size.QuadPart) > max_bytes) {
    ::CloseHandle(file);
    return too_large(static_cast<std::uint64_t>(size.QuadPart));
  }
  buffer.resize(static_cast<std::size_t>(size.QuadPart));
  std::size_t total = 0;
  while (total < buffer.size()) {
    const std::size_t left = buffer.size() - total;
    DWORD read_bytes = 0;
    const BOOL read = ::ReadFile(file, buffer.data() + total,
                                 static_cast<DWORD>(left < 0x1000000u ? left : 0x1000000u), &read_bytes, nullptr);
    if (read == 0) {
      const DWORD read_error = ::GetLastError();
      ::CloseHandle(file);
      return error_from_system(path, "reading", read_error);
    }
    if (read_bytes == 0) {
      ::CloseHandle(file);
      return Status::error(StatusCode::Corruption,
                           "artifact '" + path_utf8(path) + "' shrank while being read");
    }
    total += read_bytes;
  }
  ::CloseHandle(file);
#else
  const int descriptor = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
  if (descriptor < 0) {
    return error_from_errno(path, "opening", errno);
  }
  struct stat opened {};
  if (::fstat(descriptor, &opened) != 0) {
    const int stat_error = errno;
    ::close(descriptor);
    return error_from_errno(path, "reading the size of", stat_error);
  }
  if (static_cast<std::uint64_t>(opened.st_size) > max_bytes) {
    ::close(descriptor);
    return too_large(static_cast<std::uint64_t>(opened.st_size));
  }
  buffer.resize(static_cast<std::size_t>(opened.st_size));
  std::size_t total = 0;
  while (total < buffer.size()) {
    const ssize_t read_bytes = ::read(descriptor, buffer.data() + total, buffer.size() - total);
    if (read_bytes < 0 && errno == EINTR) {
      continue;
    }
    if (read_bytes < 0) {
      const int read_error = errno;
      ::close(descriptor);
      return error_from_errno(path, "reading", read_error);
    }
    if (read_bytes == 0) {
      ::close(descriptor);
      return Status::error(StatusCode::Corruption,
                           "artifact '" + path_utf8(path) + "' shrank while being read");
    }
    total += static_cast<std::size_t>(read_bytes);
  }
  ::close(descriptor);
#endif
  return buffer;
}

Status write_file(const std::filesystem::path& path, std::span<const std::byte> data,
                  std::uint64_t max_bytes, bool flush_to_device) {
  if (data.size() > max_bytes) {
    return Status::error(StatusCode::LimitExceeded,
                         "refusing to write " + std::to_string(data.size()) +
                             " bytes, above the configured limit of " +
                             std::to_string(max_bytes) + " bytes");
  }
#if defined(_WIN32)
  FILE* file = nullptr;
  const errno_t open_error = _wfopen_s(&file, path.wstring().c_str(), L"wbN");
  if (open_error != 0 || file == nullptr) {
    return error_from_errno(path, "creating", open_error == 0 ? EIO : open_error);
  }
  if (!data.empty() && std::fwrite(data.data(), 1, data.size(), file) != data.size()) {
    const int write_error = errno;
    std::fclose(file);
    remove_file(path);
    return error_from_errno(path, "writing", write_error == 0 ? EIO : write_error);
  }
  if (!flush_to_device) {
    if (std::fclose(file) != 0) {
      const int close_error = errno;
      remove_file(path);
      return error_from_errno(path, "closing", close_error == 0 ? EIO : close_error);
    }
    return Status::success();
  }
  if (std::fflush(file) != 0) {
    const int flush_error = errno;
    std::fclose(file);
    remove_file(path);
    return error_from_errno(path, "flushing", flush_error == 0 ? EIO : flush_error);
  }
  if (_commit(_fileno(file)) != 0) {
    const int commit_error = errno;
    std::fclose(file);
    remove_file(path);
    return error_from_errno(path, "committing", commit_error == 0 ? EIO : commit_error);
  }
  if (std::fclose(file) != 0) {
    const int close_error = errno;
    remove_file(path);
    return error_from_errno(path, "closing", close_error == 0 ? EIO : close_error);
  }
#else
  const int descriptor = ::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0666);
  if (descriptor < 0) {
    return error_from_errno(path, "creating", errno);
  }
  std::size_t total = 0;
  while (total < data.size()) {
    const ssize_t written = ::write(descriptor, data.data() + total, data.size() - total);
    if (written < 0 && errno == EINTR) {
      continue;
    }
    if (written < 0) {
      const int write_error = errno;
      ::close(descriptor);
      remove_file(path);
      return error_from_errno(path, "writing", write_error);
    }
    total += static_cast<std::size_t>(written);
  }
  if (flush_to_device && ::fsync(descriptor) != 0) {
    const int sync_error = errno;
    ::close(descriptor);
    remove_file(path);
    return error_from_errno(path, "flushing", sync_error);
  }
  if (::close(descriptor) != 0) {
    const int close_error = errno;
    remove_file(path);
    return error_from_errno(path, "closing", close_error);
  }
#endif
  return Status::success();
}

Status write_file_durable(const std::filesystem::path& path, std::span<const std::byte> data,
                          std::uint64_t max_bytes) {
  return write_file(path, data, max_bytes, true);
}

Status flush_file(const std::filesystem::path& path) {
#if defined(_WIN32)
  FILE* file = nullptr;
  const errno_t open_error = _wfopen_s(&file, path.wstring().c_str(), L"r+bN");
  if (open_error != 0 || file == nullptr) {
    return error_from_errno(path, "opening for flush", open_error == 0 ? EIO : open_error);
  }
  if (std::fflush(file) != 0) {
    const int flush_error = errno;
    std::fclose(file);
    return error_from_errno(path, "flushing", flush_error == 0 ? EIO : flush_error);
  }
  if (_commit(_fileno(file)) != 0) {
    const int commit_error = errno;
    std::fclose(file);
    return error_from_errno(path, "committing", commit_error == 0 ? EIO : commit_error);
  }
  if (std::fclose(file) != 0) {
    const int close_error = errno;
    return error_from_errno(path, "closing", close_error == 0 ? EIO : close_error);
  }
#else
  const int descriptor = ::open(path.c_str(), O_RDWR | O_CLOEXEC);
  if (descriptor < 0) {
    return error_from_errno(path, "opening for flush", errno);
  }
  if (::fsync(descriptor) != 0) {
    const int sync_error = errno;
    ::close(descriptor);
    return error_from_errno(path, "flushing", sync_error);
  }
  if (::close(descriptor) != 0) {
    const int close_error = errno;
    return error_from_errno(path, "closing", close_error);
  }
#endif
  return Status::success();
}

Status sync_directory(const std::filesystem::path& directory) {
#if defined(_WIN32)
  (void)directory;
  return Status::error(StatusCode::Unsupported,
                       "directory flush is not available on this platform without opening a "
                       "directory handle with backup semantics");
#else
  const int descriptor = ::open(directory.empty() ? "." : directory.c_str(), O_RDONLY | O_CLOEXEC);
  if (descriptor < 0) {
    return error_from_errno(directory, "opening directory", errno);
  }
  const int result = ::fsync(descriptor);
  const int sync_error = errno;
  ::close(descriptor);
  if (result != 0) {
    return error_from_errno(directory, "flushing directory", sync_error);
  }
  return Status::success();
#endif
}

Status atomic_replace(const std::filesystem::path& from, const std::filesystem::path& to) {
#if defined(_WIN32)
  // While a reader has the target open (an inspection, a backup, an antivirus or
  // indexing scan) the rename fails until the reader closes it, so it is retried for a
  // bounded time (about 2 s). The new name is on the device when the call returns.
  for (Patience patience;;) {
    if (::MoveFileExW(from.wstring().c_str(), to.wstring().c_str(),
                      MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0) {
      return Status::success();
    }
    const DWORD error = ::GetLastError();
    if (!patience.wait_out(error, to)) {
      return Status::error(StatusCode::IoFailure,
                           "atomic publish of '" + path_utf8(to) + "' from '" + path_utf8(from) +
                               "' failed: " + std::system_category().message(static_cast<int>(error)));
    }
  }
#else
  if (::rename(from.c_str(), to.c_str()) != 0) {
    return Status::error(StatusCode::IoFailure,
                         "atomic publish of '" + path_utf8(to) + "' from '" + path_utf8(from) +
                             "' failed: " + std::generic_category().message(errno));
  }
  // The new name survives an operating-system crash once its directory is flushed.
  return sync_directory(to.parent_path());
#endif
}

Result<bool> path_exists(const std::filesystem::path& path) {
#if defined(_WIN32)
  for (Patience patience;;) {
    if (::GetFileAttributesW(path.wstring().c_str()) != INVALID_FILE_ATTRIBUTES) {
      return true;
    }
    const DWORD error = ::GetLastError();
    if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND || error == ERROR_BAD_NETPATH ||
        error == ERROR_INVALID_NAME) {
      return false;
    }
    if (!patience.wait_out(error, path)) {
      return error_from_system(path, "inspecting", error);
    }
  }
#else
  struct stat found {};
  if (::lstat(path.c_str(), &found) == 0) {
    return true;
  }
  if (errno == ENOENT || errno == ENOTDIR) {
    return false;
  }
  return error_from_errno(path, "inspecting", errno);
#endif
}

bool is_utf8(std::string_view text) noexcept {
  std::size_t index = 0;
  while (index < text.size()) {
    const auto lead = static_cast<unsigned char>(text[index]);
    const std::size_t length = lead < 0x80u ? 1u
                               : lead >= 0xC2u && lead <= 0xDFu ? 2u
                               : (lead & 0xF0u) == 0xE0u        ? 3u
                               : lead >= 0xF0u && lead <= 0xF4u ? 4u
                                                                : 0u;
    if (length == 0u || text.size() - index < length) {
      return false;
    }
    std::uint32_t value = length == 1u ? lead : lead & (0xFFu >> (length + 1u));
    for (std::size_t offset = 1; offset < length; ++offset) {
      const auto next = static_cast<unsigned char>(text[index + offset]);
      if ((next & 0xC0u) != 0x80u) {
        return false;
      }
      value = (value << 6u) | (next & 0x3Fu);
    }
    if ((length == 3u && value < 0x800u) || (length == 4u && (value < 0x10000u || value > 0x10FFFFu)) ||
        (value >= 0xD800u && value <= 0xDFFFu)) {
      return false;
    }
    index += length;
  }
  return true;
}

bool same_path_text(std::string_view left, std::string_view right) {
#if defined(_WIN32)
  // The platform tells no letters from their capitals in a path.
  if (is_utf8(left) && is_utf8(right)) {
    const std::wstring first = std::filesystem::path(std::u8string(left.begin(), left.end())).wstring();
    const std::wstring second = std::filesystem::path(std::u8string(right.begin(), right.end())).wstring();
    return ::CompareStringOrdinal(first.c_str(), static_cast<int>(first.size()), second.c_str(),
                                  static_cast<int>(second.size()), TRUE) == CSTR_EQUAL;
  }
#endif
  return left == right;
}

Status remove_file(const std::filesystem::path& path) noexcept {
  std::error_code error;
  const bool removed = std::filesystem::remove(path, error);
  if (error) {
    return Status::error(StatusCode::IoFailure,
                         "could not remove '" + path_utf8(path) + "': " + error.message());
  }
  if (!removed) {
    return Status::error(StatusCode::NotFound, "nothing to remove at '" + path_utf8(path) + "'");
  }
  return Status::success();
}

namespace {

/// True for a Windows reserved device name, with or without an extension. These
/// names address a device rather than a file on every Windows version that still
/// honours the legacy namespace, so a store must never be published through one.
bool is_reserved_device_name(const std::string& name) {
  std::string stem = name;
  const std::size_t dot = stem.find('.');
  if (dot != std::string::npos) {
    stem = stem.substr(0, dot);
  }
  for (char& character : stem) {
    if (character >= 'a' && character <= 'z') {
      character = static_cast<char>(character - 'a' + 'A');
    }
  }
  if (stem == "CON" || stem == "PRN" || stem == "AUX" || stem == "NUL" || stem == "CLOCK$") {
    return true;
  }
  if (stem.size() == 4 && (stem.compare(0, 3, "COM") == 0 || stem.compare(0, 3, "LPT") == 0)) {
    return stem[3] >= '1' && stem[3] <= '9';
  }
  return false;
}

#if defined(_WIN32)
bool has_reparse_attribute(const std::filesystem::path& path) {
  const DWORD attributes = ::GetFileAttributesW(path.wstring().c_str());
  if (attributes == INVALID_FILE_ATTRIBUTES) {
    return false;
  }
  return (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
}
#endif

}  // namespace

Status validate_raw_path(const std::filesystem::path& target, std::size_t max_bytes) {
  if (target.empty()) {
    return Status::error(StatusCode::InvalidArgument, "a store path must not be empty");
  }
  std::string text;
  try {
    text = path_utf8(target);
  } catch (const std::system_error&) {
    return Status::error(StatusCode::InvalidArgument, "a store path must have a rendering in UTF-8");
  }
  if (!is_utf8(text)) {
    return Status::error(StatusCode::InvalidArgument, "a store path must be valid UTF-8");
  }
  if (text.empty()) {
    return Status::error(StatusCode::InvalidArgument,
                         "a store path must not be empty once encoded as UTF-8");
  }
  if (text.find('\0') != std::string::npos) {
    return Status::error(StatusCode::InvalidArgument,
                         "a store path must not contain an embedded NUL; the operating system would "
                         "truncate it at that point");
  }
  if (text.size() > max_bytes) {
    return Status::error(StatusCode::LimitExceeded,
                         "the store path is " + std::to_string(text.size()) +
                             " bytes, above the configured limit of " + std::to_string(max_bytes));
  }
  return Status::success();
}

Result<std::filesystem::path> canonical_store_path(const std::filesystem::path& target) {
  std::error_code error;
  // Made absolute first: a relative name of which nothing exists yet stays relative.
  const std::filesystem::path whole = std::filesystem::absolute(target, error);
  if (error || whole.empty()) {
    return Status::error(StatusCode::IoFailure,
                         "could not resolve '" + path_utf8(target) + "' to an absolute path: " +
                             error.message());
  }
  std::filesystem::path resolved = std::filesystem::weakly_canonical(whole, error);
  if (error || resolved.empty()) {
    resolved = whole.lexically_normal();
  }
  return resolved;
}

std::filesystem::path derived_path(const std::filesystem::path& target, std::string_view suffix) {
  std::filesystem::path result = target;
  std::string name = path_utf8(target.filename());
  name.append(suffix.begin(), suffix.end());
  result.replace_filename(std::filesystem::path(std::u8string(name.begin(), name.end())));
  return result;
}

void terminate_process_now(int exit_code) noexcept {
#if defined(_WIN32)
  ::TerminateProcess(::GetCurrentProcess(), static_cast<UINT>(exit_code));
  // TerminateProcess is asynchronous with respect to this thread only in the
  // sense that it never returns control to it; the exit below is unreachable and
  // exists so that the function is well formed if the call is ever intercepted.
  ::_exit(exit_code);
#else
  ::_exit(exit_code);
#endif
}

void maybe_crash(const CrashInjection& injection, DurableCrashPoint point,
                 std::uint64_t commit_ordinal) noexcept {
  if (!injection.armed() || injection.point != point) {
    return;
  }
  if (injection.after_commits != 0 && injection.after_commits != commit_ordinal) {
    return;
  }
  terminate_process_now(kCrashExitCode);
}

Status validate_store_path(const std::filesystem::path& target) {
  if (target.empty() || !target.has_filename()) {
    return Status::error(StatusCode::InvalidArgument,
                         "store path must name a file, got '" + path_utf8(target) + "'");
  }
  if (is_reserved_device_name(path_utf8(target.filename()))) {
    return Status::error(StatusCode::InvalidArgument,
                         "store path '" + path_utf8(target) +
                             "' names a reserved platform device; refusing to use it as a file");
  }
  const std::filesystem::path parent = target.parent_path();
  if (!parent.empty()) {
    std::error_code error;
    const std::filesystem::file_status status = std::filesystem::status(parent, error);
    if (error) {
      return Status::error(StatusCode::NotFound,
                           "store directory '" + path_utf8(parent) + "' is not accessible: " +
                               error.message());
    }
    if (!std::filesystem::is_directory(status)) {
      return Status::error(StatusCode::InvalidArgument,
                           "store directory '" + path_utf8(parent) + "' is not a directory");
    }
  }

  std::error_code error;
  std::filesystem::file_status status = std::filesystem::symlink_status(target, error);
#if defined(_WIN32)
  // A file that another process deletes or replaces right now answers nobody for a moment.
  for (Patience patience;
       error == std::errc::permission_denied && patience.wait_out(ERROR_ACCESS_DENIED, target);) {
    status = std::filesystem::symlink_status(target, error);
  }
#endif
  if (!error && std::filesystem::is_symlink(status)) {
    return Status::error(StatusCode::InvalidArgument,
                         "store path '" + path_utf8(target) +
                             "' is a symbolic link; refusing to publish through it");
  }
#if defined(_WIN32)
  // Asked before anything else is believed: a library that looks through links finds
  // nothing at one that resolves nowhere.
  if (has_reparse_attribute(target)) {
    return Status::error(StatusCode::InvalidArgument,
                         "store path '" + path_utf8(target) +
                             "' carries a reparse attribute (a junction, mount point, or other "
                             "name surrogate); refusing to publish through it");
  }
#endif
  if (error) {
    if (error == std::errc::no_such_file_or_directory) {
      return Status::success();
    }
    return Status::error(StatusCode::IoFailure,
                         "could not inspect '" + path_utf8(target) + "': " + error.message());
  }
  if (status.type() == std::filesystem::file_type::not_found) {
    return Status::success();
  }
  if (std::filesystem::is_directory(status)) {
    return Status::error(StatusCode::InvalidArgument,
                         "store path '" + path_utf8(target) + "' is a directory");
  }
  if (!std::filesystem::is_regular_file(status)) {
    return Status::error(StatusCode::InvalidArgument,
                         "store path '" + path_utf8(target) + "' is not a regular file");
  }
  return Status::success();
}

}  // namespace ups_control::detail
