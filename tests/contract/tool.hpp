// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Summon Software Labs.

#ifndef UPS_CONTROL_TESTS_CONTRACT_TOOL_HPP
#define UPS_CONTROL_TESTS_CONTRACT_TOOL_HPP

#include <cstddef>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "contract/run_program.hpp"

namespace uc_test {

// Reads one JSON object as RFC 8259 defines it. The top fields come back by name: strings
// decoded to UTF-8, everything else as it is written. Nothing when the text is no such object.
class JsonReader {
 public:
  using Fields = std::map<std::string, std::string>;

  static std::optional<Fields> object(std::string text) {
    while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) {
      text.pop_back();
    }
    JsonReader reader(text);
    Fields fields;
    if (!reader.read_object(&fields) || reader.at_ != text.size()) {
      return std::nullopt;
    }
    return fields;
  }

 private:
  explicit JsonReader(const std::string& text) : text_(text) {}

  bool take(char wanted) {
    if (at_ < text_.size() && text_[at_] == wanted) {
      ++at_;
      return true;
    }
    return false;
  }

  bool read_object(Fields* fields) {
    if (!take('{')) {
      return false;
    }
    if (take('}')) {
      return true;
    }
    do {
      std::string key;
      if (!read_string(key) || !take(':')) {
        return false;
      }
      const std::size_t start = at_;
      std::string value;
      if (at_ < text_.size() && text_[at_] == '"') {
        if (!read_string(value)) {
          return false;
        }
      } else {
        if (!read_value()) {
          return false;
        }
        value = text_.substr(start, at_ - start);
      }
      if (fields != nullptr && !fields->emplace(key, value).second) {
        return false;
      }
    } while (take(','));
    return take('}');
  }

  bool read_value() {
    if (at_ >= text_.size()) {
      return false;
    }
    std::string ignored;
    switch (text_[at_]) {
      case '{': return read_object(nullptr);
      case '"': return read_string(ignored);
      case '[':
        ++at_;
        if (take(']')) {
          return true;
        }
        do {
          if (!read_value()) {
            return false;
          }
        } while (take(','));
        return take(']');
      default: break;
    }
    for (const char* const word : {"true", "false", "null"}) {
      const std::string name = word;
      if (text_.compare(at_, name.size(), name) == 0) {
        at_ += name.size();
        return true;
      }
    }
    take('-');
    const std::size_t digits = at_;
    while (at_ < text_.size() && text_[at_] >= '0' && text_[at_] <= '9') {
      ++at_;
    }
    return at_ > digits && (text_[digits] != '0' || at_ == digits + 1);
  }

  static void append(std::string& out, unsigned code) {
    if (code < 0x80U) {
      out += static_cast<char>(code);
    } else if (code < 0x800U) {
      out += static_cast<char>(0xC0U | (code >> 6U));
      out += static_cast<char>(0x80U | (code & 0x3FU));
    } else {
      out += static_cast<char>(0xE0U | (code >> 12U));
      out += static_cast<char>(0x80U | ((code >> 6U) & 0x3FU));
      out += static_cast<char>(0x80U | (code & 0x3FU));
    }
  }

  bool read_string(std::string& out) {
    if (!take('"')) {
      return false;
    }
    while (at_ < text_.size()) {
      const char letter = text_[at_];
      const auto byte = static_cast<unsigned char>(letter);
      if (letter == '"') {
        ++at_;
        return true;
      }
      if (byte < 0x20U) {
        return false;
      }
      if (letter == '\\') {
        if (!read_escape(out)) {
          return false;
        }
        continue;
      }
      std::size_t length = 1;
      unsigned lowest = 0;
      unsigned code = byte;
      if (byte >= 0x80U) {
        length = byte >= 0xF0U ? 4 : byte >= 0xE0U ? 3 : 2;
        lowest = length == 4 ? 0x10000U : length == 3 ? 0x800U : 0x80U;
        code = byte & (0x7FU >> length);
        if (byte < 0xC0U || byte > 0xF4U || at_ + length > text_.size()) {
          return false;
        }
        for (std::size_t next = 1; next < length; ++next) {
          const auto more = static_cast<unsigned char>(text_[at_ + next]);
          if ((more & 0xC0U) != 0x80U) {
            return false;
          }
          code = (code << 6U) | (more & 0x3FU);
        }
        if (code < lowest || code > 0x10FFFFU || (code >= 0xD800U && code <= 0xDFFFU)) {
          return false;
        }
      }
      out.append(text_, at_, length);
      at_ += length;
    }
    return false;
  }

  bool read_escape(std::string& out) {
    static const std::string names = "\"\\/bfnrt";
    static const std::string values = "\"\\/\b\f\n\r\t";
    ++at_;
    if (at_ >= text_.size()) {
      return false;
    }
    const char name = text_[at_++];
    if (const std::size_t found = names.find(name); found != std::string::npos) {
      out += values[found];
      return true;
    }
    if (name != 'u' || at_ + 4 > text_.size()) {
      return false;
    }
    unsigned code = 0;
    for (int digit = 0; digit < 4; ++digit) {
      const std::size_t value = std::string("0123456789abcdef").find(text_[at_++]);
      if (value == std::string::npos) {
        return false;
      }
      code = code * 16U + static_cast<unsigned>(value);
    }
    append(out, code);
    return true;
  }

  const std::string& text_;
  std::size_t at_ = 0;
};

inline std::string without_returns(std::string text) {
  std::string kept;
  for (const char letter : text) {
    if (letter != '\r') {
      kept += letter;
    }
  }
  return kept;
}

#ifdef PROGRAM_CLI
// The tool in processes of its own, on one store in a folder of its own.
class Tool {
 public:
  explicit Tool(const std::string& store_name = "unit.upsstore") {
    std::filesystem::create_directory(scratch.path() / "stores");
    store = Scratch::utf8(from_utf8(scratch.file("stores")) / from_utf8(store_name));
  }

  Finished words(const std::vector<std::string>& all, bool writable = true) const {
    Finished finished =
        Program(scratch, PROGRAM_CLI, all, scratch.file("stores"), writable).finish();
    finished.out = without_returns(finished.out);
    finished.err = without_returns(finished.err);
    return finished;
  }

  // The command with the store behind its name.
  Finished run(std::vector<std::string> all) const {
    all.insert(all.begin() + 1, {"--store", store});
    return words(all);
  }

  // init, register, one healthy observation and one grant: a unit that may enter static bypass.
  bool prepare() const {
    return run({"init", "--now", "100", "--epoch", "1", "--incarnation", "1"}).code == 0 &&
           run({"register", "--now", "110", "--ups", "u1", "--hardware", "1", "--lifecycle",
                "in_service", "--operating", "online_normal", "--floor-unit", "s",
                "--floor-value", "600", "--max-age", "600"}).code == 0 &&
           observe("120", "online_normal", "ev-1").code == 0 &&
           run({"grant", "--now", "130", "--ups", "u1", "--ref", "g1", "--scope",
                "bypass_transfer"}).code == 0;
  }

  Finished observe(const std::string& now, const std::string& state,
                   const std::string& evidence) const {
    return run({"observe", "--now", now, "--ups", "u1", "--operating", state, "--reserve-unit",
                "s", "--reserve-value", "900", "--bypass-kind", "static", "--bypass-available",
                "true", "--bypass-qualified", "true", "--synchronized", "true",
                "--transfer-ready", "true", "--battery-ready", "true", "--activity", "idle",
                "--evidence", evidence});
  }

  Finished enter_bypass(const std::string& now, const std::string& key,
                        const std::vector<std::string>& more = {}) const {
    std::vector<std::string> all = {"run", "--now", now, "--ups", "u1", "--command",
                                    "enter_static_bypass", "--authority", "g1", "--key", key};
    all.insert(all.end(), more.begin(), more.end());
    return run(all);
  }

  // Every file of the store with its bytes, without the lock file.
  std::map<std::string, std::string> files() const {
    std::map<std::string, std::string> found;
    for (const std::string& name : scratch.names("stores")) {
      if (name.size() < 5 || name.compare(name.size() - 5, 5, ".lock") != 0) {
        found[name] = read_bytes(Scratch::utf8(from_utf8(scratch.file("stores")) /
                                               from_utf8(name)));
      }
    }
    return found;
  }

  // The value of the first line name=value.
  static std::string value(const Finished& finished, const std::string& name) {
    const std::string text = "\n" + finished.out;
    const std::size_t start = text.find("\n" + name + "=");
    if (start == std::string::npos) {
      return "(no " + name + ")";
    }
    const std::size_t from = start + name.size() + 2;
    return text.substr(from, text.find('\n', from) - from);
  }

  Scratch scratch;
  std::string store;
};
#endif

inline std::string shown(const Finished& finished) {
  return "exit " + std::to_string(finished.code) + "\nout: " + finished.out +
         "\nerr: " + finished.err;
}

}  // namespace uc_test

#endif  // UPS_CONTROL_TESTS_CONTRACT_TOOL_HPP
