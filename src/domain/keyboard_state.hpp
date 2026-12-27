#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "domain/types.hpp"

namespace wd::domain {

enum class KeyboardPhase : std::uint8_t {
  Hidden = 0,
  AwaitTarget,
  Ready,
  Composing,
  TargetChanged,
  Unavailable,
};

enum class KeyboardPage : std::uint8_t {
  Letters = 0,
  NumbersAndSymbols,
};

enum class ShiftMode : std::uint8_t {
  Off = 0,
  Once,
  Locked,
};

struct FocusTicket {
  FocusEpoch epoch{};
  std::uint64_t topHwnd{0};
  std::uint64_t focusChildHwnd{0};
  std::uint32_t processId{0};
  std::uint32_t threadId{0};
  std::string appShortName;  // Short process image name (no window title!).
  bool isPasswordField{false};
  bool valid() const { return epoch.valid() && topHwnd != 0 && processId != 0; }
};

struct ImeCandidate {
  std::string textUtf8;
  std::string commentUtf8;
};

struct ImeSnapshot {
  CompositionId compositionId{};
  std::uint64_t editSequence{0};
  std::string preeditUtf8;
  std::size_t caretUtf16{0};
  std::vector<ImeCandidate> candidates;
  std::uint32_t pageNo{0};
  bool isLastPage{true};
  std::int32_t highlightedIndex{0};
};

struct ImeResult {
  std::uint64_t imeSessionId{0};
  std::optional<std::string> commitUtf8;
  ImeSnapshot snapshot{};
  CommitId commitId{};
};

enum class KeyIntentKind : std::uint8_t {
  Char,        // printable ASCII or punctuation
  Backspace,
  Delete,
  Enter,
  Tab,
  Space,
  ArrowLeft,
  ArrowRight,
  Cancel,
  ShiftToggle,
  CtrlToggle,
  ToggleChinese,
  ToggleSymbolsPage,
  SelectCandidate,
  PagePrev,
  PageNext,
  CommitRawPreedit,
};

struct KeyIntent {
  KeyIntentKind kind{KeyIntentKind::Char};
  std::string textUtf8;
  std::uint32_t candidateIndex{0};
  std::uint32_t expectedPage{0};
  std::uint64_t expectedEditSeq{0};
};

enum class KeyboardOutputTarget : std::uint8_t {
  Desktop = 0,
  VrcOsc,
};

enum class TextDispatchKind : std::uint8_t {
  None = 0,
  UnicodeText,
  VirtualKey,
  VrcChatboxSend,
  VrcChatboxTyping,
};

struct TextDispatchCommand {
  TextDispatchKind kind{TextDispatchKind::None};
  FocusTicket ticket{};
  CommitId commitId{};
  std::string textUtf8;
  std::uint16_t vkCode{0};
  bool extendedKey{false};
  bool invalidateFocusAfter{false};
  bool ctrlModifier{false};
  bool playNotificationSfx{true};
  bool typingActive{false};
};

// Strict UTF-8 decoder to UTF-16 code units. Rejects invalid sequences, overlong encodings,
// and lone UTF-16 surrogates. Supports full non-BMP surrogate pairs (spec 14.2).
Result<std::u16string, Error> decodeUtf8ToUtf16(const std::string& utf8);
std::string encodeUtf16ToUtf8(const std::u16string& utf16);

// Maps UTF-8 byte offset within `utf8` to UTF-16 code unit offset without splitting characters.
std::size_t utf8ByteOffsetToUtf16(const std::string& utf8, std::size_t byteOffset);

struct PendingModeSwitchPrompt {
  bool active{false};
  bool targetChinese{false};
};

// Pure keyboard state machine enforcing spec Ch. 13.4 & 14.1 rules:
// - Never submits preedit directly; only confirmed commit text goes to TextDispatchCommand.
// - Never commits Enter while composing.
// - Tab while composing is blocked; Tab while idle invalidates FocusTicket.
// - Max 128 ASCII chars in pinyin preedit buffer.
// - Mode switch during composition asks user to confirm/clear/continue.
// - TargetChanged pauses submission and discards stale commit replay.
class KeyboardStateMachine {
 public:
  static constexpr std::size_t kMaxPreeditAscii = 128;
  static constexpr std::size_t kVrcDraftMaxCodePoints = 144;
  static constexpr double kBackspaceRepeatDelayMs = 400.0;
  static constexpr double kBackspaceRepeatIntervalMs = 80.0;

  void show(const std::optional<FocusTicket>& ticket, bool imeAvailable);
  void hide();

  void setOutputTarget(KeyboardOutputTarget target);
  KeyboardOutputTarget outputTarget() const { return outputTarget_; }
  const std::string& vrcDraftUtf8() const { return vrcDraftUtf8_; }
  std::size_t vrcCaretCodePoints() const { return vrcCaretCp_; }
  std::size_t vrcDraftCodePointCount() const;
  void setStatusHint(std::string code) { statusHint_ = std::move(code); }
  void onVrcSendCompleted(bool sentNonEmpty);

  // Note: If ticket differs from active composition ticket, NEVER migrate unfinished pinyin!
  // Instead transitions to TargetChanged and discards stale composition (fixes B05).
  void setFocusTicket(const FocusTicket& ticket);
  void onFocusChanged(const FocusTicket& newTicket);
  void clearFocus();

  void setImeAvailable(bool available);
  void setImeSessionId(std::uint64_t sessionId);
  void setChineseModeDirect(bool chinese);
  // Persisted preference entry point that works even when keyboard is Hidden (fixes Z05!).
  bool setPreferredChineseMode(bool chinese);
  bool preferredChineseMode() const { return preferredChineseMode_; }

  // Processes a confirmed key intent. Returns commands to send to IME worker or TextCommitter.
  struct Output {
    bool forwardToIme{false};
    bool clearImeComposition{false};
    KeyIntent imeIntent{};
    std::vector<TextDispatchCommand> textCommands;
    bool beepLimit{false};
    bool needModeSwitchConfirm{false};
  };

  Output handleKey(const KeyIntent& intent);
  Output injectVoiceText(std::string_view textUtf8);
  Output clearVrcDraft();
  Output requestVrcSend();

  // Handles result from IME worker. Filters stale snapshots and deduplicates commits.
  std::optional<TextDispatchCommand> onImeResult(
      const ImeResult& result,
      bool autoStageIfNoExplicitSelect = false);

  // Confirm / discard pending staged text or mode switch prompt.
  Output confirmModeSwitchKeepAndCommit();
  void confirmModeSwitchDiscard();
  void cancelModeSwitchPrompt();

  // Backspace repeat timer (400ms initial delay, 80ms repeat).
  void beginBackspaceHold(TimePoint now);
  bool tickBackspaceHold(TimePoint now);
  void endBackspaceHold();
  bool backspaceHeld() const { return backspaceHeld_; }
  bool backspaceRepeated() const { return backspaceFirstTickDone_; }
  bool backspaceStartedComposing() const { return backspaceStartedComposing_; }

  KeyboardPhase phase() const { return phase_; }
  KeyboardPage page() const { return page_; }
  ShiftMode shiftMode() const { return shiftMode_; }
  bool ctrlArmed() const { return ctrlArmed_; }
  void clearCtrl() { ctrlArmed_ = false; }
  bool chineseMode() const { return chineseMode_; }
  bool imeAvailable() const { return imeAvailable_; }
  const std::optional<FocusTicket>& focusTicket() const { return focusTicket_; }
  const ImeSnapshot& snapshot() const { return snapshot_; }
  const PendingModeSwitchPrompt& modeSwitchPrompt() const { return modeSwitchPrompt_; }
  const std::string& statusHint() const { return statusHint_; }
  const std::string& rawPreeditAscii() const { return rawPreeditAscii_; }
  bool hasPendingComposition() const { return !snapshot_.preeditUtf8.empty(); }

 private:
  void clearCompositionState();
  void clearTransientVrcHint();
  bool insertIntoVrcDraft(std::string_view textUtf8, bool& outTruncated);
  std::string applyShiftToAscii(const std::string& s, bool consumeOnce);

  KeyboardOutputTarget outputTarget_{KeyboardOutputTarget::Desktop};
  std::string vrcDraftUtf8_;
  std::size_t vrcCaretCp_{0};
  KeyboardPhase phase_{KeyboardPhase::Hidden};
  KeyboardPage page_{KeyboardPage::Letters};
  ShiftMode shiftMode_{ShiftMode::Off};
  bool ctrlArmed_{false};
  bool preferredChineseMode_{true};  // Persisted user preference (never erased by temporary fallback! fixes Z05)
  bool chineseMode_{true};
  bool imeAvailable_{false};
  std::uint64_t imeSessionId_{0};
  std::optional<FocusTicket> compositionOwnerTicket_{};
  std::uint64_t compositionImeSession_{0};
  CompositionId expectedCompositionId_{};
  bool expectActiveComposition_{false};
  std::string rawPreeditAscii_;
  bool backspaceHeld_{false};
  TimePoint backspaceNextTick_{};
  bool backspaceFirstTickDone_{false};
  bool backspaceStartedComposing_{false};
  std::optional<FocusTicket> focusTicket_{};
  ImeSnapshot snapshot_{};
  CommitId lastHandledCommitId_{};
  PendingModeSwitchPrompt modeSwitchPrompt_{};
  std::string statusHint_;
  bool pendingSwitchAfterCommit_{false};
  bool pendingSwitchTargetChinese_{false};
  std::string stagedCommitUtf8_;
};

}  // namespace wd::domain
