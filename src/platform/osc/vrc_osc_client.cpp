#include "platform/osc/vrc_osc_client.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <windns.h>

#include <atomic>
#include <chrono>
#include <cwchar>
#include <thread>

#include "domain/osc_codec.hpp"

namespace wd::platform {

namespace {

constexpr wchar_t kOscServiceType[] = L"_osc._udp.local";
constexpr wchar_t kVrcClientPrefix[] = L"VRChat-Client-";
constexpr std::size_t kVrcClientPrefixLen = 14;

bool startsWithCaseInsensitive(const wchar_t* text, const wchar_t* prefix, std::size_t prefixLen) {
  if (!text) return false;
  return _wcsnicmp(text, prefix, prefixLen) == 0;
}

bool isValidOscPort(std::uint16_t port) {
  return port >= 1024u;
}

void logInfo(app::ILogger* logger, const std::string& message) {
  if (logger) {
    logger->log(app::LogLevel::Info, "vrc_osc", message);
  }
}

void logWarn(app::ILogger* logger, const std::string& message) {
  if (logger) {
    logger->log(app::LogLevel::Warn, "vrc_osc", message);
  }
}

}  // namespace

struct VrcOscClient::DiscoveryState {
  std::atomic<bool> cancelled{false};
  std::atomic<bool> hasPort{false};
  std::atomic<std::uint16_t> port{0};
  std::atomic<std::int32_t> inFlightCallbacks{0};
  DNS_SERVICE_CANCEL cancelToken{};
  bool browseActive{false};
};

namespace {

struct ResolveCallbackContext {
  std::shared_ptr<VrcOscClient::DiscoveryState> state;
  DNS_SERVICE_CANCEL cancelToken{};
};

// Reconstruct callback signature for passive DNS-SD browse (VERSION1).
void WINAPI onDnsServiceResolveComplete(
    DWORD status,
    PVOID pQueryContext,
    PDNS_SERVICE_INSTANCE pInstance) {
  std::unique_ptr<ResolveCallbackContext> ctx(static_cast<ResolveCallbackContext*>(pQueryContext));
  if (pInstance) {
    if (status == ERROR_SUCCESS && ctx && ctx->state &&
        !ctx->state->cancelled.load(std::memory_order_acquire)) {
      if (startsWithCaseInsensitive(pInstance->pszInstanceName, kVrcClientPrefix, kVrcClientPrefixLen) &&
          isValidOscPort(pInstance->wPort)) {
        ctx->state->port.store(pInstance->wPort, std::memory_order_release);
        ctx->state->hasPort.store(true, std::memory_order_release);
      }
    }
    DnsServiceFreeInstance(pInstance);
  }
}

void startPassiveResolve(
    const std::shared_ptr<VrcOscClient::DiscoveryState>& state,
    const wchar_t* instanceName) {
  if (!state || state->cancelled.load(std::memory_order_acquire) || !instanceName) {
    return;
  }
  auto* resolveCtx = new ResolveCallbackContext{state, {}};
  DNS_SERVICE_RESOLVE_REQUEST req{};
  req.Version = DNS_QUERY_REQUEST_VERSION1;
  req.InterfaceIndex = 0;
  req.QueryName = const_cast<PWSTR>(instanceName);
  req.pResolveCompletionCallback = &onDnsServiceResolveComplete;
  req.pQueryContext = resolveCtx;

  const DNS_STATUS rc = DnsServiceResolve(&req, &resolveCtx->cancelToken);
  if (rc != DNS_REQUEST_PENDING) {
    delete resolveCtx;
  }
}

struct BrowseCallbackContext {
  std::shared_ptr<VrcOscClient::DiscoveryState> state;
};

// Keep active BrowseCallbackContext instances alive until Windows invokes
// the terminal ERROR_CANCELLED callback, preventing any late-callback UAF.
std::mutex g_browseCtxMutex;
std::vector<std::unique_ptr<BrowseCallbackContext>> g_browseContexts;

void releaseBrowseContextPtr(BrowseCallbackContext* rawCtx) {
  std::lock_guard<std::mutex> lock(g_browseCtxMutex);
  for (auto it = g_browseContexts.begin(); it != g_browseContexts.end(); ++it) {
    if (it->get() == rawCtx) {
      g_browseContexts.erase(it);
      return;
    }
  }
}

void WINAPI onDnsServiceBrowseComplete(
    DWORD status,
    PVOID pQueryContext,
    PDNS_RECORD pDnsRecord) {
  auto* ctx = static_cast<BrowseCallbackContext*>(pQueryContext);
  if (!ctx || !ctx->state) {
    if (pDnsRecord) {
      DnsRecordListFree(pDnsRecord, DnsFreeRecordList);
    }
    return;
  }

  auto state = ctx->state;
  state->inFlightCallbacks.fetch_add(1, std::memory_order_acq_rel);

  if (status == ERROR_SUCCESS && !state->cancelled.load(std::memory_order_acquire)) {
    std::wstring candidatePtr;
    bool foundSrv = false;
    for (PDNS_RECORD rec = pDnsRecord; rec != nullptr; rec = rec->pNext) {
      if (rec->wType == DNS_TYPE_SRV &&
          startsWithCaseInsensitive(rec->pName, kVrcClientPrefix, kVrcClientPrefixLen) &&
          isValidOscPort(rec->Data.SRV.wPort)) {
        state->port.store(rec->Data.SRV.wPort, std::memory_order_release);
        state->hasPort.store(true, std::memory_order_release);
        foundSrv = true;
      } else if (rec->wType == DNS_TYPE_PTR &&
                 startsWithCaseInsensitive(rec->Data.PTR.pNameHost, kVrcClientPrefix, kVrcClientPrefixLen)) {
        candidatePtr = rec->Data.PTR.pNameHost;
      }
    }
    if (!foundSrv && !candidatePtr.empty()) {
      startPassiveResolve(state, candidatePtr.c_str());
    }
  }

  if (pDnsRecord) {
    DnsRecordListFree(pDnsRecord, DnsFreeRecordList);
  }
  state->inFlightCallbacks.fetch_sub(1, std::memory_order_acq_rel);

  if (status == ERROR_CANCELLED) {
    releaseBrowseContextPtr(ctx);
  }
}

}  // namespace

VrcOscClient::VrcOscClient(app::ILogger* logger) : logger_(logger) {}

VrcOscClient::~VrcOscClient() {
  shutdown();
}

void VrcOscClient::configure(const std::string& host, std::uint16_t port, bool autoDiscover) {
  std::lock_guard<std::mutex> lock(mutex_);
  std::string nextHost = host;
  if (nextHost.empty() || nextHost.size() > 64) {
    nextHost = "127.0.0.1";
  }
  const std::uint16_t nextPort = isValidOscPort(port) ? port : std::uint16_t{9000};
  const bool changed = (nextHost != host_ || nextPort != port_ || autoDiscover != autoDiscover_);
  host_ = std::move(nextHost);
  port_ = nextPort;
  autoDiscover_ = autoDiscover;

  if (changed && !shouldUseAutoDiscoveryLocked()) {
    stopDiscoveryLocked();
  }
}

bool VrcOscClient::shouldUseAutoDiscoveryLocked() const {
  return autoDiscover_ && host_ == "127.0.0.1" && port_ == 9000u;
}

app::VrcOscEndpointInfo VrcOscClient::resolveEndpointLocked() const {
  if (!shouldUseAutoDiscoveryLocked()) {
    return app::VrcOscEndpointInfo{host_, port_, false};
  }
  if (discoveryState_ && discoveryState_->hasPort.load(std::memory_order_acquire)) {
    const std::uint16_t discoveredPort = discoveryState_->port.load(std::memory_order_acquire);
    if (isValidOscPort(discoveredPort)) {
      return app::VrcOscEndpointInfo{"127.0.0.1", discoveredPort, true};
    }
  }
  return app::VrcOscEndpointInfo{"127.0.0.1", 9000u, false};
}

bool VrcOscClient::ensureSocketLocked() {
  if (socketHandle_ != static_cast<std::uintptr_t>(INVALID_SOCKET)) {
    return true;
  }
  if (!wsaInitialized_) {
    WSADATA wsaData{};
    const int wsaRc = WSAStartup(MAKEWORD(2, 2), &wsaData);
    if (wsaRc != 0) {
      logWarn(logger_, "WSAStartup failed err=" + std::to_string(wsaRc));
      return false;
    }
    wsaInitialized_ = true;
  }

  // Strictly unbound ephemeral UDP socket: NEVER call bind() on any fixed port.
  SOCKET sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  if (sock == INVALID_SOCKET) {
    const int err = WSAGetLastError();
    logWarn(logger_, "UDP socket creation failed err=" + std::to_string(err));
    return false;
  }

  u_long nonBlocking = 1;
  const int ioctlRc = ioctlsocket(sock, FIONBIO, &nonBlocking);
  if (ioctlRc != 0) {
    logWarn(logger_, "UDP FIONBIO failed err=" + std::to_string(WSAGetLastError()));
  }

  socketHandle_ = static_cast<std::uintptr_t>(sock);
  return true;
}

void VrcOscClient::startDiscoveryLocked() {
  if (!shouldUseAutoDiscoveryLocked()) {
    return;
  }
  if (discoveryState_ && discoveryState_->browseActive) {
    return;
  }

  auto state = std::make_shared<DiscoveryState>();
  auto ctx = std::make_unique<BrowseCallbackContext>();
  ctx->state = state;
  BrowseCallbackContext* rawCtx = ctx.get();

  {
    std::lock_guard<std::mutex> lock(g_browseCtxMutex);
    g_browseContexts.push_back(std::move(ctx));
  }

  DNS_SERVICE_BROWSE_REQUEST req{};
  req.Version = DNS_QUERY_REQUEST_VERSION1;
  req.InterfaceIndex = 0;
  req.QueryName = const_cast<PWSTR>(kOscServiceType);
  req.pBrowseCallback = &onDnsServiceBrowseComplete;
  req.pQueryContext = rawCtx;

  const DNS_STATUS rc = DnsServiceBrowse(&req, &state->cancelToken);
  if (rc == DNS_REQUEST_PENDING) {
    state->browseActive = true;
    discoveryState_ = std::move(state);
    logInfo(logger_, "Passive DNS-SD browse started for _osc._udp.local");
  } else {
    state->cancelled.store(true, std::memory_order_release);
    releaseBrowseContextPtr(rawCtx);
    // Keep silent fallback to 127.0.0.1:9000 without blocking or failing.
  }
}

void VrcOscClient::stopDiscoveryLocked() {
  if (!discoveryState_) {
    return;
  }
  auto state = std::move(discoveryState_);
  state->cancelled.store(true, std::memory_order_release);
  if (state->browseActive) {
    state->browseActive = false;
    DnsServiceBrowseCancel(&state->cancelToken);
  }
  // BrowseCallbackContext is freed in onDnsServiceBrowseComplete upon ERROR_CANCELLED.
}

void VrcOscClient::ensureStarted() {
  std::lock_guard<std::mutex> lock(mutex_);
  ensureSocketLocked();
  startDiscoveryLocked();
}

void VrcOscClient::shutdown() {
  std::lock_guard<std::mutex> lock(mutex_);
  stopDiscoveryLocked();
  typingDesired_ = false;
  typingSentActive_ = false;
  if (socketHandle_ != static_cast<std::uintptr_t>(INVALID_SOCKET)) {
    closesocket(static_cast<SOCKET>(socketHandle_));
    socketHandle_ = static_cast<std::uintptr_t>(INVALID_SOCKET);
  }
  if (wsaInitialized_) {
    WSACleanup();
    wsaInitialized_ = false;
  }
}

bool VrcOscClient::canSendChatboxNow(domain::TimePoint now) const {
  std::lock_guard<std::mutex> lock(mutex_);
  if (!hasLastSend_) {
    return true;
  }
  return domain::toMilliseconds(now - lastSendTime_) >= kChatboxMinIntervalMs;
}

bool VrcOscClient::sendPacketLocked(
    const std::vector<std::uint8_t>& packet,
    const app::VrcOscEndpointInfo& ep) {
  if (!ensureSocketLocked()) {
    return false;
  }

  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_port = htons(ep.port);
  if (inet_pton(AF_INET, ep.host.c_str(), &addr.sin_addr) != 1) {
    logWarn(logger_, "Invalid OSC IPv4 target host");
    return false;
  }

  const int sent = sendto(
      static_cast<SOCKET>(socketHandle_),
      reinterpret_cast<const char*>(packet.data()),
      static_cast<int>(packet.size()),
      0,
      reinterpret_cast<const sockaddr*>(&addr),
      sizeof(addr));
  if (sent == SOCKET_ERROR) {
    logWarn(logger_, "UDP sendto failed err=" + std::to_string(WSAGetLastError()) +
                         " port=" + std::to_string(ep.port));
    return false;
  }
  return true;
}

app::VrcOscSendStatus VrcOscClient::sendChatboxInput(
    std::string_view textUtf8,
    bool sendImmediately,
    bool playNotificationSfx,
    domain::TimePoint now) {
  std::lock_guard<std::mutex> lock(mutex_);
  const bool isClear = textUtf8.empty();
  if (hasLastSend_) {
    const double elapsedMs = domain::toMilliseconds(now - lastSendTime_);
    const double minMs = isClear ? kChatboxClearMinIntervalMs : kChatboxMinIntervalMs;
    if (elapsedMs < minMs) {
      return app::VrcOscSendStatus::RateLimited;
    }
  }

  ensureSocketLocked();
  startDiscoveryLocked();

  const auto packet = domain::encodeOscChatboxInput(textUtf8, sendImmediately, playNotificationSfx);
  const auto ep = resolveEndpointLocked();
  if (!sendPacketLocked(packet, ep)) {
    return app::VrcOscSendStatus::SocketError;
  }

  hasLastSend_ = true;
  lastSendTime_ = now;
  typingDesired_ = false;
  if (typingSentActive_) {
    const auto typingOff = domain::encodeOscChatboxTyping(false);
    sendPacketLocked(typingOff, ep);
    typingSentActive_ = false;
    lastTypingSendTime_ = now;
  }

  logInfo(
      logger_,
      "Sent /chatbox/input bytes=" + std::to_string(packet.size()) +
          " port=" + std::to_string(ep.port) +
          " discovered=" + (ep.discoveredViaDnsSd ? "1" : "0"));
  return app::VrcOscSendStatus::Sent;
}

void VrcOscClient::setTypingIndicator(bool active, domain::TimePoint now) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (active) {
    const bool wasInactive = !typingDesired_;
    typingDesired_ = true;
    lastTypingActivityTime_ = now;
    if (wasInactive || !typingSentActive_ ||
        domain::toMilliseconds(now - lastTypingSendTime_) >= kTypingRefreshIntervalMs) {
      ensureSocketLocked();
      startDiscoveryLocked();
      const auto ep = resolveEndpointLocked();
      const auto packet = domain::encodeOscChatboxTyping(true);
      if (sendPacketLocked(packet, ep)) {
        typingSentActive_ = true;
        lastTypingSendTime_ = now;
      }
    }
    return;
  }

  if (typingDesired_ || typingSentActive_) {
    typingDesired_ = false;
    if (typingSentActive_) {
      ensureSocketLocked();
      startDiscoveryLocked();
      const auto ep = resolveEndpointLocked();
      const auto packet = domain::encodeOscChatboxTyping(false);
      sendPacketLocked(packet, ep);
      typingSentActive_ = false;
      lastTypingSendTime_ = now;
    }
  }
}

void VrcOscClient::tick(domain::TimePoint now) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (!typingDesired_) {
    return;
  }

  const auto ep = resolveEndpointLocked();
  if (domain::toMilliseconds(now - lastTypingActivityTime_) >= kTypingInactivityTimeoutMs) {
    typingDesired_ = false;
    if (typingSentActive_) {
      const auto packet = domain::encodeOscChatboxTyping(false);
      sendPacketLocked(packet, ep);
      typingSentActive_ = false;
      lastTypingSendTime_ = now;
    }
    return;
  }

  if (!typingSentActive_ ||
      domain::toMilliseconds(now - lastTypingSendTime_) >= kTypingRefreshIntervalMs) {
    const auto packet = domain::encodeOscChatboxTyping(true);
    if (sendPacketLocked(packet, ep)) {
      typingSentActive_ = true;
      lastTypingSendTime_ = now;
    }
  }
}

app::VrcOscEndpointInfo VrcOscClient::activeEndpoint() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return resolveEndpointLocked();
}

}  // namespace wd::platform
