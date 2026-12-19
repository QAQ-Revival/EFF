#pragma once
// Requests and replies of the manager control pipe (docs/control-pipe.md).
// Parsing and formatting only, without Windows or IL2CPP. The framing,
// shared fields and error names follow the EFMR control pipe (MIT, QAQ-Revival).
#include <array>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

namespace EiemControl {
inline constexpr unsigned Protocol = 1;
inline constexpr size_t MaxRequest = 1024;
inline constexpr size_t MaxReply = size_t(1) << 20;
inline constexpr size_t MaxId = 64;

enum class Command : uint8_t { Status, Reload, Mods, List, Key, Action, Value };
enum class Error : uint8_t {
  None, Malformed, Version, TooLong, UnknownCommand, NotReady, Stale, NotFound, Unsupported,
  Inactive, Unavailable, Range, ModsHidden, Failed, ReloadFailed, TooLarge, Timeout, Closing
};
inline std::string_view ErrorName(Error error) {
  static constexpr std::array<std::string_view, 18> names{
    "", "malformed", "version", "too_long", "unknown_command", "not_ready", "stale", "not_found",
    "unsupported", "inactive", "unavailable", "range", "mods_hidden", "failed", "reload_failed",
    "too_large", "timeout", "closing"};
  return names[size_t(error)];
}
inline std::string_view CommandName(Command command) {
  static constexpr std::array<std::string_view, 7> names{"status", "reload", "mods", "list", "key", "action", "value"};
  return names[size_t(command)];
}

struct Request {
  std::string id;
  Command command{};
  uint32_t generation = 0, mod = 0, target = 0;
  bool hide = false;  // mods hide
  double value = 0;
};
// On error, request.id holds the identifier if it was valid.
struct Parsed {
  Request request;
  Error error = Error::None;
};

namespace Detail {
inline bool ValidId(std::string_view id) {
  if (id.empty() || id.size() > MaxId) return false;
  for (char c : id)
    if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-'))
      return false;
  return true;
}
// Decimal without sign or leading zeros.
inline bool Whole(std::string_view text, uint32_t& out) {
  if (text.empty() || text.size() > 10 || (text.size() > 1 && text.front() == '0')) return false;
  uint64_t n = 0;
  for (char c : text) {
    if (c < '0' || c > '9') return false;
    n = n * 10 + uint64_t(c - '0');
  }
  if (n > UINT32_MAX) return false;
  out = uint32_t(n);
  return true;
}
inline bool Real(std::string_view text, double& out) {
  if (text.empty() || text.size() > 32) return false;
  const auto end = text.data() + text.size();
  const auto result = std::from_chars(text.data(), end, out, std::chars_format::general);
  return result.ec == std::errc{} && result.ptr == end && std::isfinite(out);
}

// One JSON value at a time. Invalid UTF-8 becomes U+FFFD.
class Writer {
  std::string out;
  bool comma = false;
  void Separate() {
    if (comma) out += ',';
    comma = true;
  }
  void Quote(std::string_view s) {
    static constexpr std::string_view hex = "0123456789abcdef";
    out += '"';
    for (size_t i = 0; i < s.size();) {
      const auto c = uint8_t(s[i]);
      if (c < 0x80) {
        if (c == '"' || c == '\\') { out += '\\'; out += char(c); }
        else if (c < 0x20) { out += "\\u00"; out += hex[c >> 4]; out += hex[c & 15]; }
        else out += char(c);
        ++i;
        continue;
      }
      const size_t n = c >= 0xf5 ? 0 : c >= 0xf0 ? 4 : c >= 0xe0 ? 3 : c >= 0xc2 ? 2 : 0;
      bool valid = n && i + n <= s.size();
      for (size_t k = 1; valid && k < n; ++k) valid = (uint8_t(s[i + k]) & 0xc0) == 0x80;
      if (valid && n > 2) {
        const auto d = uint8_t(s[i + 1]);
        valid = !(c == 0xe0 && d < 0xa0) && !(c == 0xed && d >= 0xa0) && !(c == 0xf0 && d < 0x90) && !(c == 0xf4 && d >= 0x90);
      }
      if (!valid) { out += "\\ufffd"; ++i; continue; }
      out.append(s.substr(i, n));
      i += n;
    }
    out += '"';
  }
 public:
  Writer& Open(char brace) { Separate(); out += brace; comma = false; return *this; }
  Writer& Close(char brace) { out += brace; comma = true; return *this; }
  Writer& Key(std::string_view name) { Separate(); Quote(name); out += ':'; comma = false; return *this; }
  Writer& Text(std::string_view value) { Separate(); Quote(value); return *this; }
  Writer& Null() { Separate(); out += "null"; return *this; }
  Writer& Boolean(bool value) { Separate(); out += value ? "true" : "false"; return *this; }
  Writer& Integer(int64_t value) {
    Separate();
    char buffer[24];
    out.append(buffer, std::to_chars(buffer, buffer + sizeof buffer, value).ptr);
    return *this;
  }
  // Shortest round-trip form; null when not finite or at the double limits
  // that EFF uses for an unbounded parameter.
  Writer& Number(double value) {
    if (!std::isfinite(value) || std::fabs(value) >= (std::numeric_limits<double>::max)()) return Null();
    Separate();
    char buffer[32];
    out.append(buffer, std::to_chars(buffer, buffer + sizeof buffer, value).ptr);
    return *this;
  }
  Writer& Fixed(double value, int precision) {
    if (!std::isfinite(value)) return Null();
    Separate();
    char buffer[48];
    out.append(buffer, std::to_chars(buffer, buffer + sizeof buffer, value, std::chars_format::fixed, precision).ptr);
    return *this;
  }
  template <class T> Writer& Field(std::string_view name, T value) {
    Key(name);
    if constexpr (std::is_same_v<T, bool>) return Boolean(value);
    else if constexpr (std::is_floating_point_v<T>) return Number(double(value));
    else if constexpr (std::is_convertible_v<T, std::string_view>) return Text(value);
    else return Integer(int64_t(value));
  }
  size_t Size() const { return out.size(); }
  std::string Take() { return std::move(out); }
};

inline Writer Head(std::string_view id, bool ok) {
  Writer w;
  w.Open('{').Field("protocol", Protocol).Field("id", id).Field("ok", ok);
  return w;
}
}  // namespace Detail

inline Parsed Parse(std::string_view message) {
  using namespace Detail;
  Parsed out;
  auto& r = out.request;
  auto fail = [&](Error error) { out.error = error; return out; };
  if (message.size() > MaxRequest) return fail(Error::TooLong);
  if (message.size() >= 2 && message.substr(message.size() - 2) == "\r\n") message.remove_suffix(2);
  else if (!message.empty() && message.back() == '\n') message.remove_suffix(1);
  // Printable ASCII words separated by single spaces.
  std::array<std::string_view, 8> words;
  size_t count = 0, start = 0;
  for (size_t i = 0; i <= message.size(); ++i) {
    if (i < message.size()) {
      const auto c = uint8_t(message[i]);
      if (c != ' ' && (c < 0x21 || c > 0x7e)) return fail(Error::Malformed);
      if (c != ' ') continue;
    }
    if (i == start || count == words.size()) return fail(Error::Malformed);
    words[count++] = message.substr(start, i - start);
    start = i + 1;
  }
  if (count >= 2 && ValidId(words[1])) r.id = words[1];
  if (words[0].substr(0, 4) != "eff/") return fail(Error::Malformed);
  uint32_t version = 0;
  if (!Whole(words[0].substr(4), version)) return fail(Error::Malformed);
  if (version != Protocol) return fail(Error::Version);
  if (r.id.empty() || count < 3) return fail(Error::Malformed);
  const auto name = words[2];
  const auto* args = words.data() + 3;
  const size_t argc = count - 3;
  bool valid = false;
  if (name == "status" || name == "reload" || name == "list") {
    r.command = name == "status" ? Command::Status : name == "reload" ? Command::Reload : Command::List;
    valid = argc == 0;
  } else if (name == "mods") {
    r.command = Command::Mods;
    valid = argc == 1 && (args[0] == "show" || args[0] == "hide");
    r.hide = valid && args[0] == "hide";
  } else if (name == "key" || name == "action") {
    r.command = name == "key" ? Command::Key : Command::Action;
    valid = argc == 3 && Whole(args[0], r.generation) && Whole(args[1], r.mod) && Whole(args[2], r.target);
  } else if (name == "value") {
    r.command = Command::Value;
    valid = argc == 4 && Whole(args[0], r.generation) && Whole(args[1], r.mod) && Whole(args[2], r.target) &&
            Real(args[3], r.value);
  } else return fail(Error::UnknownCommand);
  return valid ? out : fail(Error::Malformed);
}

// State the frame thread publishes for the pipe thread.
struct Status {
  bool ready = false, hidden = false, menuOnly = false, reloading = false;
  uint32_t generation = 0, mods = 0, failures = 0;
  bool operator==(const Status& o) const {
    return ready == o.ready && hidden == o.hidden && menuOnly == o.menuOnly && reloading == o.reloading &&
           generation == o.generation && mods == o.mods && failures == o.failures;
  }
  bool operator!=(const Status& o) const { return !(*this == o); }
};

// Frame-thread admission of key, action and value requests.
inline Error Admit(const Request& request, const Status& status) {
  if (!status.ready) return Error::NotReady;
  if (request.command != Command::Key && request.command != Command::Action && request.command != Command::Value)
    return Error::None;
  if (request.generation != status.generation) return Error::Stale;
  if (status.hidden) return Error::ModsHidden;
  return Error::None;
}

struct KeyItem {
  std::string id, type, chord, variable;
  double value = 0;
};
struct ValueItem {
  std::string variable;
  double value = 0, min = 0, max = 0;
  bool integer = false;
};
struct ModItem {
  std::string id, root;
  bool enabled = false, keys = false;
  std::vector<KeyItem> keyItems;
  std::vector<std::string> actions;
  std::vector<ValueItem> values;
};
struct Snapshot {
  std::vector<ModItem> mods;
};

// The outcome of one reload of the Mod set, from F10, F11, the panel or the pipe.
struct Reload {
  bool ok = false;
  std::string_view reason;  // unavailable, prepare or commit when not ok
  std::string message;      // the runtime's own description of the failure
  uint32_t generation = 0;
  bool hidden = false;
  uint32_t mods = 0, paths = 0, owners = 0, refreshed = 0, failed = 0;
  double ms = 0;
};

inline std::string ErrorReply(std::string_view id, Error error) {
  return Detail::Head(id, false).Field("error", ErrorName(error)).Close('}').Take();
}
inline std::string DoneReply(std::string_view id) { return Detail::Head(id, true).Close('}').Take(); }
inline std::string StatusReply(std::string_view id, std::string_view version, const Status& s) {
  return Detail::Head(id, true).Field("version", version).Field("ready", s.ready).Field("generation", s.generation)
      .Field("hidden", s.hidden).Field("menuOnly", s.menuOnly).Field("reloading", s.reloading)
      .Field("mods", s.mods).Field("failures", s.failures).Close('}').Take();
}
namespace Detail {
inline std::string Failed(std::string_view id, const Reload& r) {
  return Head(id, false).Field("error", ErrorName(Error::ReloadFailed)).Field("reason", r.reason)
      .Field("message", std::string_view(r.message)).Field("generation", r.generation).Close('}').Take();
}
}  // namespace Detail
inline std::string ReloadReply(std::string_view id, const Reload& r) {
  if (!r.ok) return Detail::Failed(id, r);
  auto w = Detail::Head(id, true);
  w.Field("generation", r.generation).Field("hidden", r.hidden).Field("mods", r.mods).Field("paths", r.paths)
   .Field("owners", r.owners).Field("refreshed", r.refreshed).Field("failed", r.failed).Key("ms").Fixed(r.ms, 1);
  return w.Close('}').Take();
}
// hiddenBefore is the state when the request arrived.
inline std::string ModsReply(std::string_view id, const Reload& r, bool hiddenBefore) {
  if (!r.ok) return Detail::Failed(id, r);
  return Detail::Head(id, true).Field("hidden", r.hidden).Field("changed", r.hidden != hiddenBefore)
      .Field("generation", r.generation).Close('}').Take();
}
// Falls back to a too_large error above MaxReply.
inline std::string ListReply(std::string_view id, uint32_t generation, const Snapshot& snapshot) {
  auto w = Detail::Head(id, true);
  w.Field("generation", generation).Key("mods").Open('[');
  for (size_t i = 0; i < snapshot.mods.size() && w.Size() <= MaxReply; ++i) {
    const auto& m = snapshot.mods[i];
    w.Open('{').Field("index", i).Field("id", std::string_view(m.id)).Field("root", std::string_view(m.root))
     .Field("enabled", m.enabled).Field("keysEnabled", m.keys).Key("keys").Open('[');
    for (size_t k = 0; k < m.keyItems.size(); ++k) {
      const auto& key = m.keyItems[k];
      w.Open('{').Field("index", k).Field("id", std::string_view(key.id)).Field("type", std::string_view(key.type))
       .Field("key", std::string_view(key.chord)).Field("variable", std::string_view(key.variable))
       .Field("value", key.value).Close('}');
    }
    w.Close(']').Key("actions").Open('[');
    for (size_t a = 0; a < m.actions.size(); ++a)
      w.Open('{').Field("index", a).Field("id", std::string_view(m.actions[a])).Close('}');
    w.Close(']').Key("values").Open('[');
    for (size_t v = 0; v < m.values.size(); ++v) {
      const auto& value = m.values[v];
      w.Open('{').Field("index", v).Field("variable", std::string_view(value.variable)).Field("value", value.value)
       .Field("min", value.min).Field("max", value.max).Field("integer", value.integer).Close('}');
    }
    w.Close(']').Close('}');
  }
  w.Close(']').Close('}');
  if (w.Size() > MaxReply) return ErrorReply(id, Error::TooLarge);
  return w.Take();
}
// The fixed log line, without the tag or a newline. requests joins identifiers with commas.
inline std::string SettledLine(std::string_view requests, const Reload& r) {
  std::string line = "Reload settled request=";
  line.append(requests);
  auto add = [&](std::string_view name, uint64_t value) {
    line += ' ';
    line.append(name);
    line += '=';
    line += std::to_string(value);
  };
  add("ok", r.ok);
  if (!r.ok) {
    line += " reason=";
    line.append(r.reason);
    add("generation", r.generation);
    return line;
  }
  add("generation", r.generation);
  add("hidden", r.hidden);
  add("mods", r.mods);
  add("paths", r.paths);
  add("owners", r.owners);
  add("refreshed", r.refreshed);
  add("failed", r.failed);
  char buffer[48];
  line += " ms=";
  line.append(buffer, std::to_chars(buffer, buffer + sizeof buffer, std::isfinite(r.ms) ? r.ms : 0.0,
                                    std::chars_format::fixed, 1).ptr);
  return line;
}
}  // namespace EiemControl
