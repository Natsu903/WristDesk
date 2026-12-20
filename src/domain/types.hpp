#pragma once

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <variant>

namespace wd::domain {

template <typename Tag, typename Value = std::uint64_t>
struct StrongId {
  Value value{0};

  constexpr StrongId() = default;
  constexpr explicit StrongId(Value v) : value(v) {}

  constexpr StrongId next() const { return StrongId{value + 1}; }
  constexpr bool valid() const { return value != 0; }

  constexpr bool operator==(const StrongId&) const = default;
  constexpr auto operator<=>(const StrongId&) const = default;
};

struct FrameIdTag {};
struct RuntimeEpochTag {};
struct DeviceEpochTag {};
struct SourceEpochTag {};
struct LayoutRevisionTag {};
struct FocusEpochTag {};
struct CompositionIdTag {};
struct CommitIdTag {};

using FrameId = StrongId<FrameIdTag>;
using RuntimeEpoch = StrongId<RuntimeEpochTag>;
using DeviceEpoch = StrongId<DeviceEpochTag>;
using SourceEpoch = StrongId<SourceEpochTag>;
using LayoutRevision = StrongId<LayoutRevisionTag>;
using FocusEpoch = StrongId<FocusEpochTag>;
using CompositionId = StrongId<CompositionIdTag>;
using CommitId = StrongId<CommitIdTag>;

enum class ErrorDomain : std::uint8_t {
  None = 0,
  Runtime,
  Overlay,
  Actions,
  Graphics,
  Capture,
  Monitor,
  Input,
  Focus,
  Ime,
  Settings,
  Io,
  InvalidArgument,
  Cancelled,
};

enum class RecoveryKind : std::uint8_t {
  None = 0,
  RetryTransient,
  RebuildResource,
  ReconnectRuntime,
  FallbackMode,
  UserActionRequired,
  Fatal,
};

struct Error {
  ErrorDomain domain{ErrorDomain::None};
  std::int32_t nativeCode{0};
  RecoveryKind recovery{RecoveryKind::None};
  std::string messageId;
  std::string detail;  // Never put user input text, titles, or usernames here.

  static Error make(ErrorDomain d, std::string msgId,
                    std::int32_t code = 0,
                    RecoveryKind rec = RecoveryKind::UserActionRequired,
                    std::string det = {}) {
    return Error{d, code, rec, std::move(msgId), std::move(det)};
  }
};

struct Monostate {};

template <typename T, typename E = Error>
class Result {
 public:
  Result(T value) : storage_(std::move(value)) {}
  Result(E error) : storage_(std::move(error)) {}

  bool ok() const { return std::holds_alternative<T>(storage_); }
  explicit operator bool() const { return ok(); }

  T& value() & { return std::get<T>(storage_); }
  const T& value() const& { return std::get<T>(storage_); }
  T&& value() && { return std::get<T>(std::move(storage_)); }

  E& error() & { return std::get<E>(storage_); }
  const E& error() const& { return std::get<E>(storage_); }

  static Result<T, E> err(E e) { return Result<T, E>(std::move(e)); }

 private:
  std::variant<T, E> storage_;
};

using VoidResult = Result<Monostate, Error>;

inline VoidResult okVoid() { return VoidResult(Monostate{}); }

using SteadyClock = std::chrono::steady_clock;
using TimePoint = std::chrono::nanoseconds;

struct IClock {
  virtual ~IClock() = default;
  virtual TimePoint now() const = 0;
  virtual std::uint64_t wallUnixSeconds() const = 0;
};

class SystemClock final : public IClock {
 public:
  TimePoint now() const override {
    return std::chrono::duration_cast<TimePoint>(SteadyClock::now().time_since_epoch());
  }
  std::uint64_t wallUnixSeconds() const override {
    using namespace std::chrono;
    return static_cast<std::uint64_t>(
        duration_cast<seconds>(system_clock::now().time_since_epoch()).count());
  }
};

inline double toSeconds(TimePoint dt) {
  return static_cast<double>(dt.count()) * 1e-9;
}

inline double toMilliseconds(TimePoint dt) {
  return static_cast<double>(dt.count()) * 1e-6;
}

inline TimePoint fromMilliseconds(double ms) {
  return TimePoint{static_cast<std::int64_t>(ms * 1e6)};
}

}  // namespace wd::domain
