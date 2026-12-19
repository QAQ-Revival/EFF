#pragma once
// The manager control pipe (docs/control-pipe.md): one local client at a time,
// one message per request and reply. Its own thread reads, answers status and
// waits for the game's frame thread, which handles every other request.
// Adapted from the EFMR control pipe (MIT, QAQ-Revival).
#include "eiem_control_protocol.h"
#include <windows.h>
#include <sddl.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>
#pragma comment(lib, "advapi32.lib")

namespace EiemControl {
// One request handed to the frame thread. The pipe thread waits for its reply.
struct Exchange {
  enum class State : uint8_t { Queued, Running, Done, Abandoned };
  Request request;
  std::string reply;
  State state = State::Queued;
};

struct Timeouts {
  DWORD idle = 30000;     // a connected client sends nothing
  DWORD reply = 10000;    // the frame thread has not answered
  DWORD reload = 120000;  // a reload or mods request has not settled
  DWORD write = 5000;     // the client does not read its reply
};

class Server {
 public:
  Server() = default;
  Server(const Server&) = delete;
  Server& operator=(const Server&) = delete;
  ~Server() { Stop(); }

  // \\.\pipe\EFF.Control.<process id>
  static std::wstring DefaultName() { return L"\\\\.\\pipe\\EFF.Control." + std::to_wstring(GetCurrentProcessId()); }

  // Creates the pipe on the calling thread and starts serving. Returns zero or
  // the Win32 error, ERROR_ACCESS_DENIED or ERROR_PIPE_BUSY if the name is taken.
  DWORD Start(const std::wstring& name, std::string version, Timeouts timeouts = {}) {
    if (worker.joinable()) return ERROR_ALREADY_INITIALIZED;
    build = std::move(version);
    limits = timeouts;
    const auto sddl = Descriptor();
    PSECURITY_DESCRIPTOR sd = nullptr;
    if (sddl.empty() || !ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1, &sd, nullptr)) {
      const DWORD error = GetLastError();
      return error ? error : ERROR_INVALID_SECURITY_DESCR;
    }
    SECURITY_ATTRIBUTES attributes{sizeof attributes, sd, FALSE};
    // A name that another process created first is refused, so a squatter
    // cannot pose as the game.
    pipe = CreateNamedPipeW(name.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
                            PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, 1, 65536,
                            DWORD(MaxRequest + 1), 0, &attributes);
    DWORD error = pipe == INVALID_HANDLE_VALUE ? GetLastError() : ERROR_SUCCESS;
    LocalFree(sd);
    if (!error) {
      io = CreateEventW(nullptr, TRUE, FALSE, nullptr);
      quit = CreateEventW(nullptr, TRUE, FALSE, nullptr);
      if (!io || !quit) error = GetLastError();
    }
    if (!error) {
      { std::lock_guard<std::mutex> hold(lock); stopping = false; }
      try { worker = std::thread([this] { Run(); }); }
      catch (...) { error = ERROR_NOT_ENOUGH_MEMORY; }
    }
    if (error) Stop();
    return error;
  }
  void Stop() {
    if (worker.joinable()) {
      { std::lock_guard<std::mutex> hold(lock); stopping = true; }
      changed.notify_all();
      SetEvent(quit);
      worker.join();
    }
    if (pipe != INVALID_HANDLE_VALUE) CloseHandle(pipe);
    if (io) CloseHandle(io);
    if (quit) CloseHandle(quit);
    pipe = INVALID_HANDLE_VALUE;
    io = quit = nullptr;
  }
  const std::string& Version() const { return build; }

  // Frame thread. A single relaxed load while no request waits.
  bool Waiting() const { return queued.load(std::memory_order_relaxed); }
  std::vector<std::shared_ptr<Exchange>> Take() {
    std::lock_guard<std::mutex> hold(lock);
    queued.store(false, std::memory_order_relaxed);
    return std::exchange(queue, {});
  }
  // False if the pipe thread has given up on the request.
  bool Begin(Exchange& exchange) {
    std::lock_guard<std::mutex> hold(lock);
    if (exchange.state != Exchange::State::Queued) return false;
    exchange.state = Exchange::State::Running;
    return true;
  }
  // Any thread. A reply to an abandoned or answered request is dropped.
  void Complete(Exchange& exchange, std::string reply) {
    {
      std::lock_guard<std::mutex> hold(lock);
      if (exchange.state == Exchange::State::Abandoned || exchange.state == Exchange::State::Done) return;
      exchange.reply = std::move(reply);
      exchange.state = Exchange::State::Done;
    }
    changed.notify_all();
  }
  void Publish(const Status& status) {
    std::lock_guard<std::mutex> hold(lock);
    current = status;
  }
  Status Current() const {
    std::lock_guard<std::mutex> hold(lock);
    return current;
  }

 private:
  enum class Read { Message, TooLong, Closed };
  // Bytes of an oversized request discarded before the client is dropped.
  static constexpr size_t MaxDrain = size_t(1) << 20;

  // Full access for SYSTEM, the game's own user and, when the game runs
  // elevated, elevated administrators. A mandatory label at the game's own
  // integrity level keeps out lower-integrity processes of the same user.
  static std::wstring Descriptor() {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return {};
    alignas(TOKEN_USER) BYTE user[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE];
    alignas(TOKEN_MANDATORY_LABEL) BYTE label[sizeof(TOKEN_MANDATORY_LABEL) + SECURITY_MAX_SID_SIZE];
    DWORD size = 0;
    const bool known = GetTokenInformation(token, TokenUser, user, sizeof user, &size) &&
                       GetTokenInformation(token, TokenIntegrityLevel, label, sizeof label, &size);
    CloseHandle(token);
    if (!known) return {};
    wchar_t* sid = nullptr;
    if (!ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER*>(user)->User.Sid, &sid)) return {};
    std::wstring text = L"D:P(A;;GA;;;SY)(A;;GA;;;";
    text += sid;
    text += L")";
    LocalFree(sid);
    const auto integrity = reinterpret_cast<TOKEN_MANDATORY_LABEL*>(label)->Label.Sid;
    const DWORD rid = *GetSidSubAuthority(integrity, DWORD(*GetSidSubAuthorityCount(integrity)) - 1);
    if (rid >= SECURITY_MANDATORY_HIGH_RID) text += L"(A;;GA;;;BA)";
    text += L"S:(ML;;NWNR;;;";
    text += rid >= SECURITY_MANDATORY_SYSTEM_RID ? L"SI" : rid >= SECURITY_MANDATORY_HIGH_RID ? L"HI"
          : rid >= SECURITY_MANDATORY_MEDIUM_RID ? L"ME" : L"LW";
    text += L")";
    return text;
  }

  void Run() {
    while (WaitForSingleObject(quit, 0) == WAIT_TIMEOUT) {
      if (Connect()) Serve();
      else if (WaitForSingleObject(quit, 100) != WAIT_TIMEOUT) break;
      DisconnectNamedPipe(pipe);
    }
  }
  // Waits for one overlapped operation. On timeout or stop it is cancelled
  // and has finished before this returns.
  bool Wait(OVERLAPPED& overlapped, DWORD timeout) {
    const std::array<HANDLE, 2> events{overlapped.hEvent, quit};
    if (WaitForMultipleObjects(2, events.data(), FALSE, timeout) == WAIT_OBJECT_0) return true;
    CancelIoEx(pipe, &overlapped);
    DWORD unused = 0;
    GetOverlappedResult(pipe, &overlapped, &unused, TRUE);
    return false;
  }
  bool Connect() {
    OVERLAPPED overlapped{};
    overlapped.hEvent = io;
    if (ConnectNamedPipe(pipe, &overlapped)) return true;
    const DWORD error = GetLastError();
    if (error == ERROR_PIPE_CONNECTED) return true;
    if (error != ERROR_IO_PENDING || !Wait(overlapped, INFINITE)) return false;
    DWORD unused = 0;
    return GetOverlappedResult(pipe, &overlapped, &unused, FALSE) != 0;
  }
  Read ReadMessage(std::string& message) {
    message.clear();
    std::array<char, MaxRequest + 1> buffer;
    bool tooLong = false;
    size_t drained = 0;
    DWORD timeout = limits.idle;
    for (;;) {
      OVERLAPPED overlapped{};
      overlapped.hEvent = io;
      DWORD bytes = 0;
      BOOL done = ReadFile(pipe, buffer.data(), DWORD(buffer.size()), &bytes, &overlapped);
      DWORD error = done ? ERROR_SUCCESS : GetLastError();
      if (error == ERROR_IO_PENDING) {
        if (!Wait(overlapped, timeout)) return Read::Closed;
        done = GetOverlappedResult(pipe, &overlapped, &bytes, FALSE);
        error = done ? ERROR_SUCCESS : GetLastError();
      }
      if (error != ERROR_SUCCESS && error != ERROR_MORE_DATA) return Read::Closed;
      if (!tooLong && error == ERROR_SUCCESS) {
        if (bytes > MaxRequest) return Read::TooLong;
        message.assign(buffer.data(), bytes);
        return Read::Message;
      }
      // Discard the rest of an oversized message, which has already arrived.
      tooLong = true;
      drained += buffer.size();
      if (drained > MaxDrain) return Read::Closed;
      if (error == ERROR_SUCCESS) return Read::TooLong;
      timeout = limits.write;
    }
  }
  bool Write(const std::string& reply) {
    OVERLAPPED overlapped{};
    overlapped.hEvent = io;
    DWORD bytes = 0;
    BOOL done = WriteFile(pipe, reply.data(), DWORD(reply.size()), &bytes, &overlapped);
    if (!done && GetLastError() == ERROR_IO_PENDING) {
      if (!Wait(overlapped, limits.write)) return false;
      done = GetOverlappedResult(pipe, &overlapped, &bytes, FALSE);
    }
    return done && bytes == reply.size();
  }
  void Serve() {
    std::string message;
    for (;;) {
      const auto got = ReadMessage(message);
      if (got == Read::Closed) return;
      const auto reply = got == Read::TooLong ? ErrorReply({}, Error::TooLong) : Handle(message);
      if (!Write(reply)) return;
    }
  }
  std::string Handle(std::string_view message) {
    const auto parsed = Parse(message);
    const auto& request = parsed.request;
    if (parsed.error != Error::None) return ErrorReply(request.id, parsed.error);
    const auto now = Current();
    if (request.command == Command::Status) return StatusReply(request.id, build, now);
    if (!now.ready) return ErrorReply(request.id, Error::NotReady);
    auto exchange = std::make_shared<Exchange>();
    exchange->request = request;
    std::unique_lock<std::mutex> hold(lock);
    if (stopping) return ErrorReply(request.id, Error::Closing);
    queue.push_back(exchange);
    queued.store(true, std::memory_order_relaxed);
    const bool settles = request.command == Command::Reload || request.command == Command::Mods;
    const auto limit = std::chrono::milliseconds(settles ? limits.reload : limits.reply);
    changed.wait_for(hold, limit, [&] { return exchange->state == Exchange::State::Done || stopping; });
    if (exchange->state == Exchange::State::Done) return std::move(exchange->reply);
    // A request still queued never runs. One already running finishes,
    // but its reply is lost.
    exchange->state = Exchange::State::Abandoned;
    queue.erase(std::remove(queue.begin(), queue.end(), exchange), queue.end());
    queued.store(!queue.empty(), std::memory_order_relaxed);
    return ErrorReply(request.id, stopping ? Error::Closing : Error::Timeout);
  }

  HANDLE pipe = INVALID_HANDLE_VALUE, io = nullptr, quit = nullptr;
  std::thread worker;
  std::atomic<bool> queued{false};
  mutable std::mutex lock;
  std::condition_variable changed;
  std::vector<std::shared_ptr<Exchange>> queue;
  Status current;
  std::string build;
  Timeouts limits;
  bool stopping = false;
};
}  // namespace EiemControl
