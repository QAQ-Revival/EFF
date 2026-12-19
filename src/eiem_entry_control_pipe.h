#pragma once
// Manager control pipe (docs/control-pipe.md). The pipe thread only reads,
// replies and answers status. Every other request runs on the game's frame
// thread: keys, actions and values through the controls, while reload and mods
// start the same generation reload as F10 and F11 and reply once it settles.
#include "eiem_control_pipe.h"
#include "eiem_version.h"

namespace Entry {
namespace DemandGenerationReload { bool IsReloadInFlight() noexcept; }
namespace ControlPipe {
// Never destroyed: its thread lives as long as the game process.
EiemControl::Server& Pipe() {
  static auto* server = new EiemControl::Server;
  return *server;
}

// A reload or mods request waits for the reload that takes its ticket. Tickets
// grow with each request; a reload answers every waiter up to its own ticket,
// so a request that a later one replaces receives the result of the later one.
struct Waiter {
  std::shared_ptr<EiemControl::Exchange> exchange;
  uint64_t ticket = 0;
  bool mods = false, hiddenBefore = false;
};
std::mutex triggerMutex;  // keeps the reload flags and their ticket together
uint64_t issued = 0;
int visibility = 0;       // 1 show, 2 hide; the last request wins
std::mutex waitMutex;
std::vector<Waiter> waiters;
EiemControl::Status published;

struct Triggers {
  bool readConfig = false;
  int visibility = 0;
  uint64_t ticket = 0;
};
// Reload worker. Consumes F10's flag together with the pipe's requests.
Triggers TakeTriggers() {
  std::lock_guard<std::mutex> hold(triggerMutex);
  return {reload.exchange(false), std::exchange(visibility, 0), issued};
}

// A result without a committed generation: it reports the published one.
EiemControl::Reload Outcome(bool ok, std::string_view reason = {}, std::string message = {}) {
  const auto now = Pipe().Current();
  EiemControl::Reload result;
  result.ok = ok;
  result.reason = reason;
  result.message = std::move(message);
  result.generation = now.generation;
  result.hidden = now.hidden;
  return result;
}

// Any thread. Writes the settled line, also for F10, F11 and panel reloads.
void Settled(uint64_t ticket, const EiemControl::Reload& result) {
  std::vector<Waiter> done;
  {
    std::lock_guard<std::mutex> hold(waitMutex);
    auto split = std::stable_partition(waiters.begin(), waiters.end(), [&](const Waiter& w) { return w.ticket > ticket; });
    done.assign(std::make_move_iterator(split), std::make_move_iterator(waiters.end()));
    waiters.erase(split, waiters.end());
  }
  std::string ids;
  for (const auto& w : done) {
    if (!ids.empty()) ids += ',';
    ids += w.exchange->request.id;
  }
  Log("[CONTROL-RELOAD] %s", EiemControl::SettledLine(ids, result).c_str());
  for (const auto& w : done) {
    const auto& id = w.exchange->request.id;
    Pipe().Complete(*w.exchange, w.mods ? EiemControl::ModsReply(id, result, w.hiddenBefore) : EiemControl::ReloadReply(id, result));
  }
}

// The file version that QAQR reads, or the source version without a version resource.
// VS_VERSIONINFO holds its fixed part 40 bytes in: three words, then the key "VS_VERSION_INFO" padded to four
// bytes. The fixed part's signature is not written here: QAQR and the build find the version of a DLL by those
// four bytes, and would read this code instead of the resource.
std::string RuntimeVersion() {
  std::string version = EIEM_VERSION;
  const auto info = FindResourceW(runtimeModule, MAKEINTRESOURCEW(VS_VERSION_INFO), MAKEINTRESOURCEW(16));
  const auto loaded = info ? LoadResource(runtimeModule, info) : nullptr;
  const auto* bytes = loaded ? static_cast<const BYTE*>(LockResource(loaded)) : nullptr;
  const DWORD size = bytes ? SizeofResource(runtimeModule, info) : 0;
  const DWORD fixedAt = 40;
  if (size < fixedAt + sizeof(VS_FIXEDFILEINFO)) return version;
  WORD valueLength;
  memcpy(&valueLength, bytes + 2, sizeof valueLength);
  if (valueLength != sizeof(VS_FIXEDFILEINFO)) return version;
  VS_FIXEDFILEINFO fixed;
  memcpy(&fixed, bytes + fixedAt, sizeof fixed);
  return std::to_string(HIWORD(fixed.dwFileVersionMS)) + "." + std::to_string(LOWORD(fixed.dwFileVersionMS)) + "." +
         std::to_string(HIWORD(fixed.dwFileVersionLS)) + "." + std::to_string(LOWORD(fixed.dwFileVersionLS));
}

void Start() {
  if (const DWORD error = Pipe().Start(EiemControl::Server::DefaultName(), RuntimeVersion()))
    Log("[CONTROL-PIPE] Control pipe unavailable error=%lu", error);
  else
    Log("[CONTROL-PIPE] Control pipe EFF.Control.%lu version=%s", GetCurrentProcessId(), Pipe().Version().c_str());
}

// Frame thread, once per Unity frame. Without a waiting request it only
// compares the published status.
void Frame() {
  using EiemControl::Command;
  using EiemControl::Error;
  auto& server = Pipe();
  EiemControl::Status status;
  RuntimeControls::DescribeControlPipe(status);
  status.reloading = DemandGenerationReload::IsReloadInFlight();
  if (status != published) {
    published = status;
    server.Publish(status);
  }
  if (!server.Waiting()) return;
  for (const auto& exchange : server.Take()) {
    if (!server.Begin(*exchange)) continue;
    const auto& request = exchange->request;
    const auto name = std::string(EiemControl::CommandName(request.command));
    auto error = EiemControl::Admit(request, status);
    if (error == Error::None && (request.command == Command::Reload || request.command == Command::Mods)) {
      const bool mods = request.command == Command::Mods;
      Log("[CONTROL-PIPE] %s request=%s%s", name.c_str(), request.id.c_str(), !mods ? "" : request.hide ? " hide" : " show");
      // Registered before the trigger, so that even an immediate result finds it.
      std::lock_guard<std::mutex> hold(waitMutex);
      Waiter waiter{exchange, 0, mods, status.hidden};
      {
        std::lock_guard<std::mutex> trigger(triggerMutex);
        if (mods) visibility = request.hide ? 2 : 1;
        else reload.store(true);
        waiter.ticket = ++issued;
      }
      waiters.push_back(std::move(waiter));
      SetEvent(queueEvent);
      continue;
    }
    if (error == Error::None && request.command == Command::List) {
      try {
        EiemControl::Snapshot snapshot;
        RuntimeControls::ListControlPipe(snapshot);
        server.Complete(*exchange, EiemControl::ListReply(request.id, status.generation, snapshot));
        continue;
      } catch (const std::exception& e) {
        Log("[CONTROL-PIPE] list request=%s reason=%s", request.id.c_str(), e.what());
        error = Error::Failed;
      }
    } else if (error == Error::None) {
      try {
        error = RuntimeControls::ApplyControlPipe(request);
      } catch (const std::exception& e) {
        Log("[CONTROL-PIPE] %s request=%s reason=%s", name.c_str(), request.id.c_str(), e.what());
        error = Error::Failed;
      }
    }
    Log("[CONTROL-PIPE] %s request=%s result=%s", name.c_str(), request.id.c_str(),
        error == Error::None ? "ok" : std::string(EiemControl::ErrorName(error)).c_str());
    server.Complete(*exchange, error == Error::None ? EiemControl::DoneReply(request.id) : EiemControl::ErrorReply(request.id, error));
  }
}
}  // namespace ControlPipe
}  // namespace Entry
