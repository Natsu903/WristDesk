#pragma once

#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include "application/ports.hpp"

namespace wd::platform {

// Strictly send-only VRChat OSC Chatbox UDP client.
// - Never calls bind() on any fixed port (uses OS-assigned ephemeral local port).
// - Never advertises mDNS/DNS-SD records or opens an HTTP OSCQuery server.
// - Never accesses VRChat.exe process memory/handles (EAC safe).
// - Optionally runs passive read-only Windows DNS-SD browse on _osc._udp.local
//   to discover VRChat-Client-* UDP port, falling back immediately to 127.0.0.1:9000.
class VrcOscClient final : public app::IVrcOscSender {
 public:
  struct DiscoveryState;

  static constexpr double kChatboxMinIntervalMs = 1200.0;
  static constexpr double kChatboxClearMinIntervalMs = 400.0;
  static constexpr double kTypingRefreshIntervalMs = 3500.0;
  static constexpr double kTypingInactivityTimeoutMs = 10000.0;

  explicit VrcOscClient(app::ILogger* logger = nullptr);
  ~VrcOscClient() override;

  VrcOscClient(const VrcOscClient&) = delete;
  VrcOscClient& operator=(const VrcOscClient&) = delete;

  void configure(const std::string& host, std::uint16_t port, bool autoDiscover) override;
  void ensureStarted() override;
  void shutdown() override;
  bool canSendChatboxNow(domain::TimePoint now) const override;
  app::VrcOscSendStatus sendChatboxInput(
      std::string_view textUtf8,
      bool sendImmediately,
      bool playNotificationSfx,
      domain::TimePoint now) override;
  void setTypingIndicator(bool active, domain::TimePoint now) override;
  void tick(domain::TimePoint now) override;
  app::VrcOscEndpointInfo activeEndpoint() const override;

 private:
  bool shouldUseAutoDiscoveryLocked() const;
  app::VrcOscEndpointInfo resolveEndpointLocked() const;
  bool ensureSocketLocked();
  void startDiscoveryLocked();
  void stopDiscoveryLocked();
  bool sendPacketLocked(const std::vector<std::uint8_t>& packet, const app::VrcOscEndpointInfo& ep);

  app::ILogger* logger_{nullptr};
  mutable std::mutex mutex_;

  std::string host_{"127.0.0.1"};
  std::uint16_t port_{9000};
  bool autoDiscover_{true};

  bool wsaInitialized_{false};
  std::uintptr_t socketHandle_{~std::uintptr_t{0}};  // INVALID_SOCKET

  bool hasLastSend_{false};
  domain::TimePoint lastSendTime_{};

  bool typingDesired_{false};
  bool typingSentActive_{false};
  domain::TimePoint lastTypingActivityTime_{};
  domain::TimePoint lastTypingSendTime_{};

  std::shared_ptr<DiscoveryState> discoveryState_;
};

}  // namespace wd::platform
