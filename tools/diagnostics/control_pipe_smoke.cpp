// Manager control pipe: protocol, pipe security/framing and the menu_only setting.
// The frame-thread side (list, key, action, value) is covered by control_panel_smoke.
#define NOMINMAX
#include "../../src/eiem_control_pipe.h"
#include "../../src/eiem_global_settings.h"
#include <cmath>
#include <iostream>
#include <sstream>
#include <thread>

using namespace EiemControl;
#define CHECK(x) do {if (!(x)) {std::cerr<<"line "<<__LINE__<<": "<<#x<<"\n";return 1;}} while (0)

namespace {
bool StartsWith(const std::string& text, std::string_view prefix) { return text.compare(0, prefix.size(), prefix) == 0; }
bool Contains(const std::string& text, std::string_view part) { return text.find(part) != std::string::npos; }

int ProtocolChecks() {
  auto error = [](std::string_view text) { return Parse(text).error; };
  {
    const auto p = Parse("eff/1 a-1.B_2 status");
    CHECK(p.error == Error::None && p.request.id == "a-1.B_2" && p.request.command == Command::Status);
  }
  CHECK(Parse("eff/1 r reload\n").request.command == Command::Reload && error("eff/1 r reload\r\n") == Error::None);
  CHECK(Parse("eff/1 l list").request.command == Command::List);
  {
    const auto hide = Parse("eff/1 m mods hide"), show = Parse("eff/1 m mods show");
    CHECK(hide.error == Error::None && hide.request.hide && show.error == Error::None && !show.request.hide);
  }
  {
    const auto k = Parse("eff/1 k key 7 3 2"), a = Parse("eff/1 a action 4294967295 0 1");
    CHECK(k.error == Error::None && k.request.command == Command::Key && k.request.generation == 7 && k.request.mod == 3 &&
          k.request.target == 2);
    CHECK(a.error == Error::None && a.request.command == Command::Action && a.request.generation == 4294967295u);
    const auto v = Parse("eff/1 v value 2 1 5 -0.25e1");
    CHECK(v.error == Error::None && v.request.command == Command::Value && v.request.value == -2.5 && v.request.target == 5);
  }
  // Framing, characters and words.
  for (const char* bad : {"", "eff/1", "eff/1 a", "eff/1  a status", "eff/1 a status ", "eff/1 a\tstatus", "eff/1 a sta\x80tus",
                          "eff/1 a status\n\n", "EFF/1 a status", "eff/x a status", "eff/01 a status", "eff/ a status",
                          "efmr/1 a status", "eff/1 a mods", "eff/1 a mods toggle", "eff/1 a list 1", "eff/1 a key 1 2",
                          "eff/1 a key 1 2 3 4", "eff/1 a key 01 2 3", "eff/1 a key -1 2 3", "eff/1 a key 4294967296 2 3",
                          "eff/1 a action 1 2", "eff/1 a value 1 2 3", "eff/1 a value 1 2 3 nan", "eff/1 a value 1 2 3 inf",
                          "eff/1 a value 1 2 3 1e400", "eff/1 a value 1 2 3 0x10", "eff/1 a value 1 2 3 1 2",
                          "eff/1 a b c d e f g h i"})
    CHECK(error(bad) == Error::Malformed);
  CHECK(error(std::string_view("eff/1 a status\0", 15)) == Error::Malformed);
  // The identifier is kept whenever it is valid.
  CHECK(Parse("eff/2 keep status").error == Error::Version && Parse("eff/2 keep status").request.id == "keep");
  CHECK(Parse("eff/1 keep jump").error == Error::UnknownCommand && Parse("eff/1 keep jump").request.id == "keep");
  CHECK(Parse("eff/1 keep key x 1 2").request.id == "keep");
  const std::string longId(MaxId + 1, 'i');
  CHECK(error("eff/1 " + longId + " status") == Error::Malformed && Parse("eff/1 " + longId + " status").request.id.empty());
  CHECK(error("eff/1 " + std::string(MaxId, 'i') + " status") == Error::None);
  CHECK(error("eff/1 a* status") == Error::Malformed && Parse("eff/1 a* status").request.id.empty());
  CHECK(error("eff/1 a list" + std::string(MaxRequest, ' ')) == Error::TooLong);
  CHECK(error("eff/1 a value 1 2 3 1" + std::string(32, '0')) == Error::Malformed);

  // Admission on the frame thread.
  Status status;
  status.ready = true;
  status.generation = 4;
  Request request;
  request.command = Command::Value;
  request.generation = 4;
  CHECK(Admit(request, status) == Error::None);
  request.generation = 3;
  CHECK(Admit(request, status) == Error::Stale);
  request.generation = 4;
  status.hidden = true;
  CHECK(Admit(request, status) == Error::ModsHidden);
  request.command = Command::Mods;
  CHECK(Admit(request, status) == Error::None);
  status.ready = false;
  CHECK(Admit(request, status) == Error::NotReady);

  // Replies.
  CHECK(ErrorReply("a", Error::Stale) == R"({"protocol":1,"id":"a","ok":false,"error":"stale"})");
  CHECK(ErrorReply({}, Error::TooLong) == R"({"protocol":1,"id":"","ok":false,"error":"too_long"})");
  CHECK(DoneReply("x") == R"({"protocol":1,"id":"x","ok":true})");
  status = {};
  status.ready = true;status.menuOnly = true;status.generation = 9;status.mods = 12;status.failures = 2;
  CHECK(StatusReply("s", "2.0.35.4", status) ==
        R"({"protocol":1,"id":"s","ok":true,"version":"2.0.35.4","ready":true,"generation":9,"hidden":false,)"
        R"("menuOnly":true,"reloading":false,"mods":12,"failures":2})");
  Reload done;
  done.ok = true;done.generation = 3;done.mods = 10;done.paths = 2;done.owners = 4;done.refreshed = 3;done.failed = 1;done.ms = 12.34;
  CHECK(ReloadReply("r", done) == R"({"protocol":1,"id":"r","ok":true,"generation":3,"hidden":false,"mods":10,"paths":2,)"
        R"("owners":4,"refreshed":3,"failed":1,"ms":12.3})");
  CHECK(SettledLine("r1,r2", done) ==
        "Reload settled request=r1,r2 ok=1 generation=3 hidden=0 mods=10 paths=2 owners=4 refreshed=3 failed=1 ms=12.3");
  done.hidden = true;
  CHECK(ModsReply("m", done, false) == R"({"protocol":1,"id":"m","ok":true,"hidden":true,"changed":true,"generation":3})");
  CHECK(ModsReply("m", done, true) == R"({"protocol":1,"id":"m","ok":true,"hidden":true,"changed":false,"generation":3})");
  Reload failed;
  failed.reason = "prepare";failed.message = "eff.ini: 3: Unknown setting: x";failed.generation = 5;
  const std::string failedReply =
      R"({"protocol":1,"id":"r","ok":false,"error":"reload_failed","reason":"prepare","message":"eff.ini: 3: Unknown setting: x","generation":5})";
  CHECK(ReloadReply("r", failed) == failedReply);
  CHECK(StartsWith(ModsReply("m", failed, false), R"({"protocol":1,"id":"m","ok":false,"error":"reload_failed","reason":"prepare")"));
  CHECK(SettledLine("", failed) == "Reload settled request= ok=0 reason=prepare generation=5");

  Snapshot snapshot;
  auto& mod = snapshot.mods.emplace_back();
  mod.id = "a\"b\\c\x01\xff\xe4\xb8\xad";
  mod.root = "D:\\Mods\\A";
  mod.enabled = mod.keys = true;
  mod.keyItems.push_back({"cycle", "cycle", "Ctrl+F8", "$x", 1.5});
  mod.keyItems.push_back({"hold", "hold", "UP", "$y", NAN});
  mod.actions = {"ActionNext"};
  ValueItem unbounded;
  unbounded.variable = "$t";unbounded.value = 0.5;unbounded.min = -(std::numeric_limits<double>::max)();
  unbounded.max = (std::numeric_limits<double>::max)();unbounded.integer = true;
  mod.values = {unbounded};
  const auto list = ListReply("l", 6, snapshot);
  // Kept out of CHECK, whose stringified argument would re-read the escapes.
  const std::string id = R"("id":"a\"b\\c\u0001\ufffd)" "\xe4\xb8\xad" R"(")";
  CHECK(Contains(list, id) && Contains(list, R"("root":"D:\\Mods\\A","enabled":true,"keysEnabled":true)"));
  CHECK(Contains(list, R"("keys":[{"index":0,"id":"cycle","type":"cycle","key":"Ctrl+F8","variable":"$x","value":1.5},)"
                       R"({"index":1,"id":"hold","type":"hold","key":"UP","variable":"$y","value":null}])"));
  CHECK(Contains(list, R"("actions":[{"index":0,"id":"ActionNext"}],"values":[{"index":0,"variable":"$t","value":0.5,"min":null,"max":null,"integer":true}]})"));
  CHECK(StartsWith(list, R"({"protocol":1,"id":"l","ok":true,"generation":6,"mods":[{"index":0,)"));
  snapshot.mods[0].actions.assign(70000, std::string(20, 'a'));
  CHECK(ListReply("l", 6, snapshot) == ErrorReply("l", Error::TooLarge));
  return 0;
}

int SettingsChecks() {
  auto parse = [](const std::string& text, EiemGlobalConfig& out) {
    std::istringstream input(text);
    std::string error;
    return EiemParseGlobalConfig(input, &out, error);
  };
  EiemGlobalConfig config;
  CHECK(parse(kEiemDefaultGlobalConfig, config) && !config.menuOnly);
  CHECK(parse("[Hotkeys]\nmenu_only=TRUE\n", config) && config.menuOnly);
  CHECK(parse("[Hotkeys]\nreload=F10\nmenu_only=false\n", config) && !config.menuOnly);
  for (const char* bad : {"[Hotkeys]\nmenu_only=on\n", "[Hotkeys]\nmenu_only=true\nmenu_only=false\n", "[Graphics]\nmenu_only=true\n"})
    CHECK(!parse(bad, config));
  return 0;
}

HANDLE OpenClient(const std::wstring& name) {
  for (int attempt = 0; attempt < 100; ++attempt) {
    const HANDLE pipe = CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    if (pipe != INVALID_HANDLE_VALUE) {
      DWORD mode = PIPE_READMODE_MESSAGE;
      SetNamedPipeHandleState(pipe, &mode, nullptr, nullptr);
      return pipe;
    }
    if (GetLastError() != ERROR_PIPE_BUSY && GetLastError() != ERROR_FILE_NOT_FOUND) break;
    WaitNamedPipeW(name.c_str(), 50);
    Sleep(10);
  }
  return INVALID_HANDLE_VALUE;
}

std::string Transact(HANDLE pipe, std::string_view request) {
  DWORD bytes = 0;
  if (!WriteFile(pipe, request.data(), DWORD(request.size()), &bytes, nullptr)) return "<write>";
  std::string reply(1 << 16, '\0');
  if (!ReadFile(pipe, reply.data(), DWORD(reply.size()), &bytes, nullptr)) return "<read>";
  reply.resize(bytes);
  return reply;
}

int PipeChecks() {
  const auto name = L"\\\\.\\pipe\\EFF.Control.test." + std::to_wstring(GetCurrentProcessId());
  CHECK(Server::DefaultName() == L"\\\\.\\pipe\\EFF.Control." + std::to_wstring(GetCurrentProcessId()));
  Server server;
  CHECK(server.Start(name, "2.0.35.0", {1500, 300, 1500, 1000}) == 0);
  {
    // The first instance owns the name. A single-instance pipe reports busy.
    Server squatter;
    const DWORD refused = squatter.Start(name, "other");
    CHECK(refused == ERROR_PIPE_BUSY || refused == ERROR_ACCESS_DENIED);
  }
  // The pipe thread answers status and refuses other commands before frames run.
  auto client = OpenClient(name);
  CHECK(client != INVALID_HANDLE_VALUE);
  {
    ULONG serverProcess = 0;
    CHECK(GetNamedPipeServerProcessId(client, &serverProcess) && serverProcess == GetCurrentProcessId());
  }
  CHECK(Transact(client, "eff/1 s status") == StatusReply("s", "2.0.35.0", Status{}));
  CHECK(Transact(client, "eff/1 l list") == ErrorReply("l", Error::NotReady));
  CHECK(Transact(client, "hello") == ErrorReply({}, Error::Malformed));
  // A control character makes the whole message unreadable, identifier included.
  CHECK(Transact(client, "eff/1 a st\x01tus") == ErrorReply({}, Error::Malformed));
  CHECK(Transact(client, "eff/9 v status") == ErrorReply("v", Error::Version));
  CHECK(Transact(client, std::string(5000, 'x')) == ErrorReply({}, Error::TooLong));
  CHECK(Contains(Transact(client, "eff/1 a status\n"), R"("ok":true)"));
  {
    // A second client waits while the first is connected.
    const HANDLE other = CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    CHECK(other == INVALID_HANDLE_VALUE && GetLastError() == ERROR_PIPE_BUSY);
  }
  Status ready;
  ready.ready = true;
  ready.generation = 3;
  server.Publish(ready);
  CHECK(Contains(Transact(client, "eff/1 s status"), R"("ready":true,"generation":3)"));
  // The frame thread answers queued requests.
  auto frame = [&](auto respond) {
    for (int i = 0; i < 400 && !server.Waiting(); ++i) Sleep(5);
    size_t served = 0;
    for (const auto& exchange : server.Take())
      if (server.Begin(*exchange)) {
        server.Complete(*exchange, respond(exchange->request));
        ++served;
      }
    return served;
  };
  {
    std::string reply;
    std::thread asking([&] { reply = Transact(client, "eff/1 k1 key 3 2 1"); });
    const auto served = frame([](const Request& r) {
      return r.command == Command::Key && r.generation == 3 && r.mod == 2 && r.target == 1 ? DoneReply(r.id) : ErrorReply(r.id, Error::Failed);
    });
    asking.join();
    CHECK(served == 1 && reply == DoneReply("k1"));
  }
  // A reload outlasts the reply timeout and settles from another thread.
  {
    std::string reply;
    std::thread asking([&] { reply = Transact(client, "eff/1 r1 reload"); });
    for (int i = 0; i < 400 && !server.Waiting(); ++i) Sleep(5);
    auto taken = server.Take();
    CHECK(taken.size() == 1 && server.Begin(*taken[0]));
    std::thread settling([&] { Sleep(600); server.Complete(*taken[0], DoneReply("r1")); });
    settling.join();
    asking.join();
    CHECK(reply == DoneReply("r1"));
  }
  // Nobody answers: the request times out and never reaches a frame.
  CHECK(Transact(client, "eff/1 late key 3 0 0") == ErrorReply("late", Error::Timeout));
  CHECK(!server.Waiting() && server.Take().empty());
  // A request taken but answered too late is dropped.
  {
    std::string reply;
    std::thread asking([&] { reply = Transact(client, "eff/1 slow list"); });
    for (int i = 0; i < 400 && !server.Waiting(); ++i) Sleep(5);
    auto taken = server.Take();
    CHECK(taken.size() == 1 && server.Begin(*taken[0]));
    asking.join();
    CHECK(reply == ErrorReply("slow", Error::Timeout));
    server.Complete(*taken[0], "ignored");
    CHECK(taken[0]->state == Exchange::State::Abandoned && taken[0]->reply.empty());
  }
  CloseHandle(client);
  // A client that connects and sends nothing is dropped after the idle time.
  client = OpenClient(name);
  CHECK(client != INVALID_HANDLE_VALUE);
  Sleep(2500);
  CHECK(StartsWith(Transact(client, "eff/1 s status"), "<"));
  CloseHandle(client);
  // The pipe serves the next client after dropping one.
  client = OpenClient(name);
  CHECK(client != INVALID_HANDLE_VALUE);
  CHECK(Contains(Transact(client, "eff/1 s status"), R"("ok":true)"));
  // Stopping releases a waiting client.
  {
    std::string reply;
    std::thread asking([&] { reply = Transact(client, "eff/1 r reload"); });
    for (int i = 0; i < 400 && !server.Waiting(); ++i) Sleep(5);
    server.Stop();
    asking.join();
    CHECK(reply == ErrorReply("r", Error::Closing) || StartsWith(reply, "<"));
  }
  CloseHandle(client);
  return 0;
}
}  // namespace

int main() {
  if (const int failed = ProtocolChecks()) return failed;
  if (const int failed = SettingsChecks()) return failed;
  if (const int failed = PipeChecks()) return failed;
  std::cout << "PASS control pipe: protocol, replies, settled line, menu_only setting, pipe ownership/framing/timeouts\n";
  return 0;
}
