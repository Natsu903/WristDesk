#include "domain/keyboard_state.hpp"
#include "domain/osc_codec.hpp"

#include <algorithm>
#include <cctype>

namespace wd::domain {

// Win32 VK constants kept local so domain stays header-free from windows.h.
namespace vk {
constexpr std::uint16_t Back = 0x08;
constexpr std::uint16_t Tab = 0x09;
constexpr std::uint16_t Return = 0x0D;
constexpr std::uint16_t Space = 0x20;
constexpr std::uint16_t Left = 0x25;
constexpr std::uint16_t Right = 0x27;
constexpr std::uint16_t Delete = 0x2E;
}  // namespace vk

Result<std::u16string, Error> decodeUtf8ToUtf16(const std::string& utf8) {
  std::u16string out;
  out.reserve(utf8.size());

  std::size_t i = 0;
  while (i < utf8.size()) {
    const auto b0 = static_cast<unsigned char>(utf8[i]);
    std::uint32_t cp = 0;
    std::size_t len = 0;

    if ((b0 & 0x80u) == 0) {
      cp = b0;
      len = 1;
    } else if ((b0 & 0xE0u) == 0xC0u) {
      cp = b0 & 0x1Fu;
      len = 2;
    } else if ((b0 & 0xF0u) == 0xE0u) {
      cp = b0 & 0x0Fu;
      len = 3;
    } else if ((b0 & 0xF8u) == 0xF0u) {
      cp = b0 & 0x07u;
      len = 4;
    } else {
      return Error::make(ErrorDomain::Ime, "utf8.invalid_lead_byte");
    }

    if (i + len > utf8.size()) {
      return Error::make(ErrorDomain::Ime, "utf8.truncated");
    }

    for (std::size_t k = 1; k < len; ++k) {
      const auto bk = static_cast<unsigned char>(utf8[i + k]);
      if ((bk & 0xC0u) != 0x80u) {
        return Error::make(ErrorDomain::Ime, "utf8.invalid_continuation");
      }
      cp = (cp << 6) | (bk & 0x3Fu);
    }

    // Reject overlong encodings.
    if ((len == 2 && cp < 0x80u) ||
        (len == 3 && cp < 0x800u) ||
        (len == 4 && cp < 0x10000u)) {
      return Error::make(ErrorDomain::Ime, "utf8.overlong");
    }
    // Reject UTF-16 surrogates and values above Unicode scalar max.
    if (cp > 0x10FFFFu || (cp >= 0xD800u && cp <= 0xDFFFu)) {
      return Error::make(ErrorDomain::Ime, "utf8.invalid_scalar");
    }

    if (cp <= 0xFFFFu) {
      out.push_back(static_cast<char16_t>(cp));
    } else {
      const std::uint32_t v = cp - 0x10000u;
      out.push_back(static_cast<char16_t>(0xD800u + (v >> 10)));
      out.push_back(static_cast<char16_t>(0xDC00u + (v & 0x3FFu)));
    }
    i += len;
  }
  return out;
}

std::string encodeUtf16ToUtf8(const std::u16string& utf16) {
  std::string out;
  out.reserve(utf16.size() * 2);

  for (std::size_t i = 0; i < utf16.size(); ++i) {
    std::uint32_t cp = utf16[i];
    if (cp >= 0xD800u && cp <= 0xDBFFu && i + 1 < utf16.size()) {
      const std::uint32_t low = utf16[i + 1];
      if (low >= 0xDC00u && low <= 0xDFFFu) {
        cp = 0x10000u + (((cp - 0xD800u) << 10) | (low - 0xDC00u));
        ++i;
      }
    }
    if (cp <= 0x7Fu) {
      out.push_back(static_cast<char>(cp));
    } else if (cp <= 0x7FFu) {
      out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
      out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp <= 0xFFFFu) {
      out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
      out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
      out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else {
      out.push_back(static_cast<char>(0xF0u | (cp >> 18)));
      out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
      out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
      out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    }
  }
  return out;
}

std::size_t utf8ByteOffsetToUtf16(const std::string& utf8, std::size_t byteOffset) {
  const std::size_t clamped = byteOffset < utf8.size() ? byteOffset : utf8.size();
  std::size_t units = 0;
  std::size_t i = 0;
  while (i < clamped) {
    const auto b0 = static_cast<unsigned char>(utf8[i]);
    std::size_t len = 1;
    if ((b0 & 0x80u) == 0) len = 1;
    else if ((b0 & 0xE0u) == 0xC0u) len = 2;
    else if ((b0 & 0xF0u) == 0xE0u) len = 3;
    else if ((b0 & 0xF8u) == 0xF0u) len = 4;
    if (i + len > clamped) break;
    units += (len == 4) ? 2 : 1;
    i += len;
  }
  return units;
}

void KeyboardStateMachine::clearCompositionState() {
  snapshot_ = {};
  stagedCommitUtf8_.clear();
  modeSwitchPrompt_ = {};
  rawPreeditAscii_.clear();
  compositionOwnerTicket_.reset();
  compositionImeSession_ = 0;
  expectedCompositionId_ = {};
  expectActiveComposition_ = false;
  pendingSwitchAfterCommit_ = false;
}

void KeyboardStateMachine::clearTransientVrcHint() {
  if (statusHint_ == "vrc_chatbox_sent" ||
      statusHint_ == "vrc_chatbox_cleared" ||
      statusHint_ == "vrc_osc_rate_limited" ||
      statusHint_ == "vrc_draft_limit_reached") {
    statusHint_.clear();
  }
}

std::size_t KeyboardStateMachine::vrcDraftCodePointCount() const {
  return countUtf8CodePoints(vrcDraftUtf8_);
}

void KeyboardStateMachine::setOutputTarget(KeyboardOutputTarget target) {
  if (target == outputTarget_) {
    return;
  }
  clearCompositionState();
  endBackspaceHold();
  ctrlArmed_ = false;
  outputTarget_ = target;
  if (phase_ != KeyboardPhase::Hidden && phase_ != KeyboardPhase::Unavailable) {
    if (outputTarget_ == KeyboardOutputTarget::VrcOsc) {
      phase_ = KeyboardPhase::Ready;
      statusHint_.clear();
    } else {
      if (focusTicket_ && focusTicket_->valid() && !focusTicket_->isPasswordField) {
        phase_ = KeyboardPhase::Ready;
        statusHint_.clear();
      } else {
        phase_ = KeyboardPhase::AwaitTarget;
        statusHint_ = "click_target_input";
      }
    }
  }
}

void KeyboardStateMachine::onVrcSendCompleted(bool sentNonEmpty) {
  vrcDraftUtf8_.clear();
  vrcCaretCp_ = 0;
  statusHint_ = sentNonEmpty ? "vrc_chatbox_sent" : "vrc_chatbox_cleared";
}

bool KeyboardStateMachine::insertIntoVrcDraft(std::string_view textUtf8, bool& outTruncated) {
  outTruncated = false;
  const std::size_t currentCp = countUtf8CodePoints(vrcDraftUtf8_);
  vrcCaretCp_ = std::min(vrcCaretCp_, currentCp);
  if (currentCp >= kVrcDraftMaxCodePoints) {
    outTruncated = true;
    statusHint_ = "vrc_draft_limit_reached";
    return false;
  }

  const std::size_t remaining = kVrcDraftMaxCodePoints - currentCp;
  const std::string fullSanitized = clampVrcChatboxUtf8(textUtf8, textUtf8.size() + 1u, kVrcChatboxMaxLines);
  const std::size_t fullCp = countUtf8CodePoints(fullSanitized);
  const std::string clamped = clampVrcChatboxUtf8(fullSanitized, remaining, kVrcChatboxMaxLines);
  const std::size_t insertCp = countUtf8CodePoints(clamped);

  if (insertCp < fullCp) {
    outTruncated = true;
    statusHint_ = "vrc_draft_limit_reached";
  }
  if (clamped.empty()) {
    return false;
  }

  const std::size_t bytePos = utf8CodePointToByteOffset(vrcDraftUtf8_, vrcCaretCp_);
  vrcDraftUtf8_.insert(bytePos, clamped);
  vrcCaretCp_ += insertCp;
  return true;
}

KeyboardStateMachine::Output KeyboardStateMachine::clearVrcDraft() {
  Output out{};
  vrcDraftUtf8_.clear();
  vrcCaretCp_ = 0;
  statusHint_.clear();
  TextDispatchCommand cmd{};
  cmd.kind = TextDispatchKind::VrcChatboxTyping;
  cmd.typingActive = false;
  out.textCommands.push_back(std::move(cmd));
  return out;
}

KeyboardStateMachine::Output KeyboardStateMachine::requestVrcSend() {
  Output out{};
  if (phase_ == KeyboardPhase::Hidden || phase_ == KeyboardPhase::Unavailable ||
      outputTarget_ != KeyboardOutputTarget::VrcOsc) {
    return out;
  }
  if (hasPendingComposition()) {
    statusHint_ = "select_candidate_first";
    out.beepLimit = true;
    return out;
  }
  TextDispatchCommand cmd{};
  cmd.kind = TextDispatchKind::VrcChatboxSend;
  cmd.textUtf8 = vrcDraftUtf8_;
  cmd.playNotificationSfx = !vrcDraftUtf8_.empty();
  out.textCommands.push_back(std::move(cmd));
  return out;
}

void KeyboardStateMachine::show(const std::optional<FocusTicket>& ticket, bool imeAvailable) {
  imeAvailable_ = imeAvailable;
  // Restore user preference whenever engine is available (fixes Z05!).
  chineseMode_ = imeAvailable_ ? preferredChineseMode_ : false;
  page_ = KeyboardPage::Letters;
  ctrlArmed_ = false;
  vrcDraftUtf8_.clear();
  vrcCaretCp_ = 0;
  clearCompositionState();
  if (ticket && ticket->valid() && !ticket->isPasswordField) {
    focusTicket_ = ticket;
  } else {
    focusTicket_.reset();
  }
  if (outputTarget_ == KeyboardOutputTarget::VrcOsc) {
    phase_ = KeyboardPhase::Ready;
    statusHint_.clear();
    return;
  }
  if (focusTicket_) {
    phase_ = KeyboardPhase::Ready;
    statusHint_.clear();
  } else if (ticket && ticket->isPasswordField) {
    phase_ = KeyboardPhase::AwaitTarget;
    statusHint_ = "password_field_paused";
  } else {
    phase_ = KeyboardPhase::AwaitTarget;
    statusHint_ = "click_target_input";
  }
}

void KeyboardStateMachine::hide() {
  phase_ = KeyboardPhase::Hidden;
  focusTicket_.reset();  // Clear stale ticket on hide/shutdown (fixes D03!).
  vrcDraftUtf8_.clear();
  vrcCaretCp_ = 0;
  clearCompositionState();
  endBackspaceHold();
  ctrlArmed_ = false;
  statusHint_.clear();
}

void KeyboardStateMachine::setFocusTicket(const FocusTicket& ticket) {
  if (outputTarget_ == KeyboardOutputTarget::VrcOsc) {
    if (ticket.valid() && !ticket.isPasswordField) {
      focusTicket_ = ticket;
    } else {
      focusTicket_.reset();
    }
    return;
  }
  if (!ticket.valid() || ticket.isPasswordField) {
    clearFocus();
    statusHint_ = ticket.isPasswordField ? "password_field_paused" : "click_target_input";
    return;
  }
  // If we already have a different target while composing, trigger TargetChanged and clear! (fixes B05)
  if (focusTicket_ && hasPendingComposition() &&
      (ticket.topHwnd != focusTicket_->topHwnd ||
       ticket.focusChildHwnd != focusTicket_->focusChildHwnd ||
       ticket.processId != focusTicket_->processId)) {
    onFocusChanged(ticket);
    return;
  }
  focusTicket_ = ticket;
  if (phase_ != KeyboardPhase::Hidden) {
    phase_ = hasPendingComposition() ? KeyboardPhase::Composing : KeyboardPhase::Ready;
    statusHint_.clear();
  }
}

void KeyboardStateMachine::onFocusChanged(const FocusTicket& newTicket) {
  if (phase_ == KeyboardPhase::Hidden) return;
  if (outputTarget_ == KeyboardOutputTarget::VrcOsc) {
    if (newTicket.valid() && !newTicket.isPasswordField) {
      focusTicket_ = newTicket;
    } else {
      focusTicket_.reset();
    }
    return;
  }
  if (!focusTicket_) {
    setFocusTicket(newTicket);
    return;
  }
  if (newTicket.topHwnd != focusTicket_->topHwnd ||
      newTicket.focusChildHwnd != focusTicket_->focusChildHwnd ||
      newTicket.processId != focusTicket_->processId ||
      newTicket.epoch != focusTicket_->epoch) {
    // Discard stale unsubmitted tickets & composition ownership on target change (spec 13.5 & 14.1, fixes D05!).
    focusTicket_.reset();
    clearCompositionState();
    endBackspaceHold();
    ctrlArmed_ = false;
    phase_ = KeyboardPhase::TargetChanged;
    statusHint_ = "target_changed_reclick";
  }
}

void KeyboardStateMachine::clearFocus() {
  focusTicket_.reset();
  ctrlArmed_ = false;
  if (outputTarget_ == KeyboardOutputTarget::VrcOsc) {
    return;
  }
  clearCompositionState();
  endBackspaceHold();
  if (phase_ != KeyboardPhase::Hidden) {
    phase_ = KeyboardPhase::AwaitTarget;
  }
}

void KeyboardStateMachine::setImeAvailable(bool available) {
  imeAvailable_ = available;
  if (!available) {
    // Temporary English fallback without wiping persisted preferredChineseMode_ (fixes Z05!).
    chineseMode_ = false;
    clearCompositionState();
    if (phase_ == KeyboardPhase::Composing) {
      phase_ = focusTicket_ ? KeyboardPhase::Ready : KeyboardPhase::AwaitTarget;
    }
  } else {
    chineseMode_ = preferredChineseMode_;
  }
}

void KeyboardStateMachine::setImeSessionId(std::uint64_t sessionId) {
  if (sessionId != imeSessionId_) {
    imeSessionId_ = sessionId;
    clearCompositionState();
    if (phase_ == KeyboardPhase::Composing) {
      phase_ = focusTicket_ ? KeyboardPhase::Ready : KeyboardPhase::AwaitTarget;
    }
  }
}

void KeyboardStateMachine::setChineseModeDirect(bool chinese) {
  preferredChineseMode_ = chinese;
  chineseMode_ = chinese && imeAvailable_;
}

bool KeyboardStateMachine::setPreferredChineseMode(bool chinese) {
  if (hasPendingComposition() && chinese != chineseMode_) {
    if (phase_ != KeyboardPhase::Hidden && phase_ != KeyboardPhase::Unavailable) {
      modeSwitchPrompt_.active = true;
      modeSwitchPrompt_.targetChinese = chinese;
      return false;  // Needs user confirm prompt first.
    }
    clearCompositionState();
  }
  preferredChineseMode_ = chinese;
  if (!imeAvailable_ && chinese) {
    chineseMode_ = false;
    statusHint_ = "ime_unavailable_english_only";
  } else {
    chineseMode_ = chinese && imeAvailable_;
  }
  return true;
}

std::string KeyboardStateMachine::applyShiftToAscii(const std::string& s, bool consumeOnce) {
  if (shiftMode_ == ShiftMode::Off) return s;
  std::string out = s;
  for (char& ch : out) {
    if (ch >= 'a' && ch <= 'z') {
      ch = static_cast<char>(ch - 'a' + 'A');
    }
  }
  if (consumeOnce && shiftMode_ == ShiftMode::Once) {
    shiftMode_ = ShiftMode::Off;
  }
  return out;
}

KeyboardStateMachine::Output KeyboardStateMachine::handleKey(const KeyIntent& intent) {
  Output out{};
  if (phase_ == KeyboardPhase::Hidden || phase_ == KeyboardPhase::Unavailable) {
    return out;
  }

  // Local UI keys allowed even without target ticket.
  if (intent.kind == KeyIntentKind::ToggleSymbolsPage) {
    ctrlArmed_ = false;
    page_ = (page_ == KeyboardPage::Letters) ? KeyboardPage::NumbersAndSymbols
                                             : KeyboardPage::Letters;
    return out;
  }

  if (intent.kind == KeyIntentKind::ShiftToggle) {
    ctrlArmed_ = false;
    if (shiftMode_ == ShiftMode::Off) shiftMode_ = ShiftMode::Once;
    else if (shiftMode_ == ShiftMode::Once) shiftMode_ = ShiftMode::Locked;
    else shiftMode_ = ShiftMode::Off;
    return out;
  }

  if (intent.kind == KeyIntentKind::CtrlToggle) {
    ctrlArmed_ = !ctrlArmed_;
    return out;
  }

  if (intent.kind == KeyIntentKind::Cancel) {
    const bool wasCtrlArmed = ctrlArmed_;
    ctrlArmed_ = false;
    if (modeSwitchPrompt_.active) {
      modeSwitchPrompt_ = {};
      return out;
    }
    if (hasPendingComposition()) {
      out.forwardToIme = true;
      out.imeIntent = intent;
      clearCompositionState();
      if (focusTicket_ || outputTarget_ == KeyboardOutputTarget::VrcOsc) phase_ = KeyboardPhase::Ready;
      return out;
    }
    if (wasCtrlArmed) {
      return out;
    }
    if (outputTarget_ == KeyboardOutputTarget::VrcOsc && !vrcDraftUtf8_.empty()) {
      return clearVrcDraft();
    }
    if (page_ == KeyboardPage::NumbersAndSymbols) {
      page_ = KeyboardPage::Letters;
    }
    return out;
  }

  if (intent.kind == KeyIntentKind::ToggleChinese) {
    ctrlArmed_ = false;
    if (!imeAvailable_ && !chineseMode_) {
      statusHint_ = "ime_unavailable_english_only";
      return out;
    }
    if (hasPendingComposition()) {
      modeSwitchPrompt_.active = true;
      modeSwitchPrompt_.targetChinese = !chineseMode_;
      out.needModeSwitchConfirm = true;
      return out;
    }
    chineseMode_ = !chineseMode_;
    preferredChineseMode_ = chineseMode_;
    return out;
  }

  const bool vrcMode = (outputTarget_ == KeyboardOutputTarget::VrcOsc);

  // Desktop submission/editing keys require a valid FocusTicket (spec 14.1).
  // VRC OSC mode edits an internal draft and never requires a desktop focus ticket.
  if (!vrcMode && (!focusTicket_ || !focusTicket_->valid())) {
    ctrlArmed_ = false;
    statusHint_ = (phase_ == KeyboardPhase::TargetChanged) ? "target_changed_reclick"
                                                           : "click_target_input";
    return out;
  }

  if (vrcMode) {
    clearTransientVrcHint();
  }

  const bool composing = hasPendingComposition();

  // Two-state one-shot Ctrl modifier: consume on next combo key regardless of IME mode.
  const bool isCtrlComboKey =
      intent.kind == KeyIntentKind::Char ||
      intent.kind == KeyIntentKind::Enter ||
      intent.kind == KeyIntentKind::Backspace ||
      intent.kind == KeyIntentKind::Delete ||
      intent.kind == KeyIntentKind::Tab ||
      intent.kind == KeyIntentKind::ArrowLeft ||
      intent.kind == KeyIntentKind::ArrowRight ||
      intent.kind == KeyIntentKind::Space;

  if (ctrlArmed_ && isCtrlComboKey) {
    ctrlArmed_ = false;
    if (composing) {
      clearCompositionState();
      out.clearImeComposition = true;
      phase_ = KeyboardPhase::Ready;
    }
    if (vrcMode) {
      if (intent.kind == KeyIntentKind::Backspace) {
        return clearVrcDraft();
      }
      return out;
    }

    std::uint16_t vkCode = 0;
    bool extended = false;
    bool invalidateFocus = false;

    switch (intent.kind) {
      case KeyIntentKind::Char:
        if (intent.textUtf8.size() == 1) {
          const auto ch = static_cast<unsigned char>(intent.textUtf8[0]);
          if (ch >= 'a' && ch <= 'z') {
            vkCode = static_cast<std::uint16_t>(ch - 'a' + 'A');
          } else if (ch >= 'A' && ch <= 'Z') {
            vkCode = static_cast<std::uint16_t>(ch);
          } else if (ch >= '0' && ch <= '9') {
            vkCode = static_cast<std::uint16_t>(ch);
          } else {
            switch (static_cast<char>(ch)) {
              case '-': vkCode = 0xBD; break;   // VK_OEM_MINUS
              case '/': vkCode = 0xBF; break;   // VK_OEM_2
              case ',': vkCode = 0xBC; break;   // VK_OEM_COMMA
              case '.': vkCode = 0xBE; break;   // VK_OEM_PERIOD
              case ';': vkCode = 0xBA; break;   // VK_OEM_1
              case '\'': vkCode = 0xDE; break;  // VK_OEM_7
              default: break;
            }
          }
        }
        break;
      case KeyIntentKind::Backspace:
        vkCode = vk::Back;
        break;
      case KeyIntentKind::Delete:
        vkCode = vk::Delete;
        extended = true;
        break;
      case KeyIntentKind::Enter:
        vkCode = vk::Return;
        break;
      case KeyIntentKind::Tab:
        vkCode = vk::Tab;
        invalidateFocus = true;
        break;
      case KeyIntentKind::ArrowLeft:
        vkCode = vk::Left;
        extended = true;
        break;
      case KeyIntentKind::ArrowRight:
        vkCode = vk::Right;
        extended = true;
        break;
      case KeyIntentKind::Space:
        vkCode = vk::Space;
        break;
      default:
        break;
    }

    if (vkCode != 0) {
      TextDispatchCommand cmd{};
      cmd.kind = TextDispatchKind::VirtualKey;
      cmd.ticket = *focusTicket_;
      cmd.vkCode = vkCode;
      cmd.extendedKey = extended;
      cmd.invalidateFocusAfter = invalidateFocus;
      cmd.ctrlModifier = true;
      out.textCommands.push_back(std::move(cmd));
      if (invalidateFocus) {
        focusTicket_.reset();
        phase_ = KeyboardPhase::AwaitTarget;
        statusHint_ = "click_target_input";
      }
    }
    return out;
  }

  // Validate candidate selection freshness.
  if (intent.kind == KeyIntentKind::SelectCandidate) {
    if (!composing || intent.expectedPage != snapshot_.pageNo ||
        intent.expectedEditSeq != snapshot_.editSequence ||
        intent.candidateIndex >= snapshot_.candidates.size()) {
      return out;
    }
    out.forwardToIme = true;
    out.imeIntent = intent;
    return out;
  }

  if (intent.kind == KeyIntentKind::PagePrev) {
    if (!composing || snapshot_.pageNo == 0) return out;
    out.forwardToIme = true;
    out.imeIntent = intent;
    return out;
  }

  if (intent.kind == KeyIntentKind::PageNext) {
    if (!composing || snapshot_.isLastPage) return out;
    out.forwardToIme = true;
    out.imeIntent = intent;
    return out;
  }

  if (intent.kind == KeyIntentKind::CommitRawPreedit) {
    if (!composing) return out;
    const std::string rawText = !rawPreeditAscii_.empty() ? rawPreeditAscii_ : snapshot_.preeditUtf8;
    clearCompositionState();
    out.clearImeComposition = true;
    phase_ = KeyboardPhase::Ready;
    if (vrcMode) {
      bool truncated = false;
      const bool inserted = insertIntoVrcDraft(rawText, truncated);
      if (truncated) out.beepLimit = true;
      if (inserted) {
        TextDispatchCommand cmd{};
        cmd.kind = TextDispatchKind::VrcChatboxTyping;
        cmd.typingActive = !vrcDraftUtf8_.empty();
        out.textCommands.push_back(std::move(cmd));
      }
      return out;
    }
    TextDispatchCommand cmd{};
    cmd.kind = TextDispatchKind::UnicodeText;
    cmd.ticket = *focusTicket_;
    cmd.textUtf8 = rawText;
    out.textCommands.push_back(std::move(cmd));
    return out;
  }

  if (intent.kind == KeyIntentKind::Char) {
    const bool isAsciiLetter = intent.textUtf8.size() == 1 &&
                               std::isalpha(static_cast<unsigned char>(intent.textUtf8[0]));

    // Shift while in Chinese mode with empty preedit allows temporary single ASCII char.
    const bool tempEnglish = (chineseMode_ && !composing && shiftMode_ != ShiftMode::Off && isAsciiLetter);

    if (chineseMode_ && imeAvailable_ && isAsciiLetter && !tempEnglish) {
      if (snapshot_.preeditUtf8.size() >= kMaxPreeditAscii || rawPreeditAscii_.size() >= kMaxPreeditAscii) {
        statusHint_ = "preedit_limit_reached";
        out.beepLimit = true;
        return out;
      }
      KeyIntent lower = intent;
      lower.textUtf8[0] = static_cast<char>(std::tolower(static_cast<unsigned char>(lower.textUtf8[0])));
      if (!expectActiveComposition_) {
        compositionOwnerTicket_ = focusTicket_;
        compositionImeSession_ = imeSessionId_;
        expectedCompositionId_ = {};
        expectActiveComposition_ = true;
      }
      rawPreeditAscii_.push_back(lower.textUtf8[0]);
      out.forwardToIme = true;
      out.imeIntent = std::move(lower);
      phase_ = KeyboardPhase::Composing;
      return out;
    }

    // Punctuation or apostrophe while composing:
    if (composing && intent.textUtf8 == "'") {
      if (snapshot_.preeditUtf8.size() >= kMaxPreeditAscii || rawPreeditAscii_.size() >= kMaxPreeditAscii) {
        out.beepLimit = true;
        return out;
      }
      rawPreeditAscii_.push_back('\'');
      out.forwardToIme = true;
      out.imeIntent = intent;
      return out;
    }

    if (composing) {
      // Do not silently dump raw pinyin; ask user to select candidate first.
      statusHint_ = "select_candidate_first";
      out.beepLimit = true;
      return out;
    }

    const std::string appliedText = isAsciiLetter ? applyShiftToAscii(intent.textUtf8, true) : intent.textUtf8;
    if (vrcMode) {
      bool truncated = false;
      const bool inserted = insertIntoVrcDraft(appliedText, truncated);
      if (truncated) out.beepLimit = true;
      if (inserted) {
        TextDispatchCommand cmd{};
        cmd.kind = TextDispatchKind::VrcChatboxTyping;
        cmd.typingActive = !vrcDraftUtf8_.empty();
        out.textCommands.push_back(std::move(cmd));
      }
      return out;
    }

    TextDispatchCommand cmd{};
    cmd.kind = TextDispatchKind::UnicodeText;
    cmd.ticket = *focusTicket_;
    cmd.textUtf8 = appliedText;
    out.textCommands.push_back(std::move(cmd));
    return out;
  }

  if (intent.kind == KeyIntentKind::Space) {
    if (composing) {
      if (!snapshot_.candidates.empty()) {
        KeyIntent sel{};
        sel.kind = KeyIntentKind::SelectCandidate;
        sel.candidateIndex = 0;
        sel.expectedPage = snapshot_.pageNo;
        sel.expectedEditSeq = snapshot_.editSequence;
        out.forwardToIme = true;
        out.imeIntent = sel;
      } else {
        statusHint_ = "no_candidate_fix_pinyin";
        out.beepLimit = true;
      }
      return out;
    }
    if (vrcMode) {
      bool truncated = false;
      const bool inserted = insertIntoVrcDraft(" ", truncated);
      if (truncated) out.beepLimit = true;
      if (inserted) {
        TextDispatchCommand cmd{};
        cmd.kind = TextDispatchKind::VrcChatboxTyping;
        cmd.typingActive = !vrcDraftUtf8_.empty();
        out.textCommands.push_back(std::move(cmd));
      }
      return out;
    }
    TextDispatchCommand cmd{};
    cmd.kind = TextDispatchKind::UnicodeText;
    cmd.ticket = *focusTicket_;
    cmd.textUtf8 = " ";
    out.textCommands.push_back(std::move(cmd));
    return out;
  }

  if (intent.kind == KeyIntentKind::Enter) {
    if (composing) {
      // Commit raw preedit ASCII letters directly without sending a newline.
      const std::string rawText = !rawPreeditAscii_.empty() ? rawPreeditAscii_ : snapshot_.preeditUtf8;
      clearCompositionState();
      out.clearImeComposition = true;
      phase_ = KeyboardPhase::Ready;
      if (vrcMode) {
        bool truncated = false;
        const bool inserted = insertIntoVrcDraft(rawText, truncated);
        if (truncated) out.beepLimit = true;
        if (inserted) {
          TextDispatchCommand cmd{};
          cmd.kind = TextDispatchKind::VrcChatboxTyping;
          cmd.typingActive = !vrcDraftUtf8_.empty();
          out.textCommands.push_back(std::move(cmd));
        }
        return out;
      }
      TextDispatchCommand cmd{};
      cmd.kind = TextDispatchKind::UnicodeText;
      cmd.ticket = *focusTicket_;
      cmd.textUtf8 = rawText;
      out.textCommands.push_back(std::move(cmd));
      return out;
    }
    if (vrcMode) {
      return requestVrcSend();
    }
    TextDispatchCommand cmd{};
    cmd.kind = TextDispatchKind::VirtualKey;
    cmd.ticket = *focusTicket_;
    cmd.vkCode = vk::Return;
    out.textCommands.push_back(std::move(cmd));
    return out;
  }

  if (intent.kind == KeyIntentKind::Backspace) {
    if (composing) {
      if (!rawPreeditAscii_.empty()) rawPreeditAscii_.pop_back();
      out.forwardToIme = true;
      out.imeIntent = intent;
      return out;
    }
    if (vrcMode) {
      if (vrcCaretCp_ > 0) {
        const std::size_t startByte = utf8CodePointToByteOffset(vrcDraftUtf8_, vrcCaretCp_ - 1u);
        const std::size_t endByte = utf8CodePointToByteOffset(vrcDraftUtf8_, vrcCaretCp_);
        if (endByte > startByte) {
          vrcDraftUtf8_.erase(startByte, endByte - startByte);
        }
        --vrcCaretCp_;
        TextDispatchCommand cmd{};
        cmd.kind = TextDispatchKind::VrcChatboxTyping;
        cmd.typingActive = !vrcDraftUtf8_.empty();
        out.textCommands.push_back(std::move(cmd));
      }
      return out;
    }
    TextDispatchCommand cmd{};
    cmd.kind = TextDispatchKind::VirtualKey;
    cmd.ticket = *focusTicket_;
    cmd.vkCode = vk::Back;
    out.textCommands.push_back(std::move(cmd));
    return out;
  }

  if (intent.kind == KeyIntentKind::Delete) {
    if (composing) {
      out.forwardToIme = true;
      out.imeIntent = intent;
      return out;
    }
    if (vrcMode) {
      const std::size_t totalCp = countUtf8CodePoints(vrcDraftUtf8_);
      if (vrcCaretCp_ < totalCp) {
        const std::size_t startByte = utf8CodePointToByteOffset(vrcDraftUtf8_, vrcCaretCp_);
        const std::size_t endByte = utf8CodePointToByteOffset(vrcDraftUtf8_, vrcCaretCp_ + 1u);
        if (endByte > startByte) {
          vrcDraftUtf8_.erase(startByte, endByte - startByte);
        }
        TextDispatchCommand cmd{};
        cmd.kind = TextDispatchKind::VrcChatboxTyping;
        cmd.typingActive = !vrcDraftUtf8_.empty();
        out.textCommands.push_back(std::move(cmd));
      }
      return out;
    }
    TextDispatchCommand cmd{};
    cmd.kind = TextDispatchKind::VirtualKey;
    cmd.ticket = *focusTicket_;
    cmd.vkCode = vk::Delete;
    cmd.extendedKey = true;
    out.textCommands.push_back(std::move(cmd));
    return out;
  }

  if (intent.kind == KeyIntentKind::ArrowLeft || intent.kind == KeyIntentKind::ArrowRight) {
    if (composing) {
      out.forwardToIme = true;
      out.imeIntent = intent;
      return out;
    }
    if (vrcMode) {
      const std::size_t totalCp = countUtf8CodePoints(vrcDraftUtf8_);
      vrcCaretCp_ = std::min(vrcCaretCp_, totalCp);
      if (intent.kind == KeyIntentKind::ArrowLeft) {
        if (vrcCaretCp_ > 0) --vrcCaretCp_;
      } else {
        if (vrcCaretCp_ < totalCp) ++vrcCaretCp_;
      }
      return out;
    }
    TextDispatchCommand cmd{};
    cmd.kind = TextDispatchKind::VirtualKey;
    cmd.ticket = *focusTicket_;
    cmd.vkCode = (intent.kind == KeyIntentKind::ArrowLeft) ? vk::Left : vk::Right;
    cmd.extendedKey = true;
    out.textCommands.push_back(std::move(cmd));
    return out;
  }

  if (intent.kind == KeyIntentKind::Tab) {
    // Spec 13.4: disabled while composing; invalidates FocusTicket when sent.
    if (composing) {
      statusHint_ = "finish_composition_before_tab";
      return out;
    }
    if (vrcMode) {
      bool truncated = false;
      if (insertIntoVrcDraft(" ", truncated)) {
        TextDispatchCommand cmd{};
        cmd.kind = TextDispatchKind::VrcChatboxTyping;
        cmd.typingActive = !vrcDraftUtf8_.empty();
        out.textCommands.push_back(std::move(cmd));
      } else if (truncated) {
        out.beepLimit = true;
      }
      return out;
    }
    TextDispatchCommand cmd{};
    cmd.kind = TextDispatchKind::VirtualKey;
    cmd.ticket = *focusTicket_;
    cmd.vkCode = vk::Tab;
    cmd.invalidateFocusAfter = true;
    out.textCommands.push_back(std::move(cmd));
    focusTicket_.reset();
    phase_ = KeyboardPhase::AwaitTarget;
    statusHint_ = "click_target_input";
    return out;
  }

  return out;
}

KeyboardStateMachine::Output KeyboardStateMachine::injectVoiceText(std::string_view textUtf8) {
  Output out{};
  if (textUtf8.empty() || phase_ == KeyboardPhase::Hidden || phase_ == KeyboardPhase::Unavailable) {
    return out;
  }

  if (hasPendingComposition()) {
    clearCompositionState();
    out.clearImeComposition = true;
    phase_ = (outputTarget_ == KeyboardOutputTarget::VrcOsc ||
              (focusTicket_ && focusTicket_->valid()))
                 ? KeyboardPhase::Ready
                 : phase_;
  }
  ctrlArmed_ = false;

  if (outputTarget_ == KeyboardOutputTarget::VrcOsc) {
    clearTransientVrcHint();
    bool truncated = false;
    const bool inserted = insertIntoVrcDraft(textUtf8, truncated);
    if (truncated) out.beepLimit = true;
    if (inserted) {
      TextDispatchCommand cmd{};
      cmd.kind = TextDispatchKind::VrcChatboxTyping;
      cmd.typingActive = !vrcDraftUtf8_.empty();
      out.textCommands.push_back(std::move(cmd));
    }
    return out;
  }

  if (!focusTicket_ || !focusTicket_->valid()) {
    statusHint_ = (phase_ == KeyboardPhase::TargetChanged) ? "target_changed_reclick"
                                                           : "click_target_input";
    return out;
  }

  TextDispatchCommand cmd{};
  cmd.kind = TextDispatchKind::UnicodeText;
  cmd.ticket = *focusTicket_;
  cmd.textUtf8 = std::string(textUtf8);
  out.textCommands.push_back(std::move(cmd));
  return out;
}

std::optional<TextDispatchCommand> KeyboardStateMachine::onImeResult(
    const ImeResult& result,
    bool /*autoStageIfNoExplicitSelect*/) {
  const bool vrcMode = (outputTarget_ == KeyboardOutputTarget::VrcOsc);
  if (phase_ == KeyboardPhase::Hidden) {
    return std::nullopt;
  }
  if (!vrcMode &&
      (phase_ == KeyboardPhase::TargetChanged ||
       phase_ == KeyboardPhase::AwaitTarget || !focusTicket_)) {
    // Discard stale IME results when hidden or focus changed.
    return std::nullopt;
  }

  // Strictly bind delayed IME results to active composition session & owner ticket (fixes D05/V16!).
  if (result.imeSessionId != 0 && imeSessionId_ != 0 && result.imeSessionId != imeSessionId_) {
    return std::nullopt;
  }
  if (!expectActiveComposition_) {
    // No composition initiated for this focus ticket — reject unsolicited/stale delayed commit!
    if (result.commitUtf8 && !result.commitUtf8->empty()) {
      return std::nullopt;
    }
  } else {
    if (!vrcMode && compositionOwnerTicket_ && focusTicket_ &&
        (compositionOwnerTicket_->epoch != focusTicket_->epoch ||
         compositionOwnerTicket_->topHwnd != focusTicket_->topHwnd ||
         compositionOwnerTicket_->focusChildHwnd != focusTicket_->focusChildHwnd ||
         compositionOwnerTicket_->processId != focusTicket_->processId)) {
      return std::nullopt;
    }
    if (compositionImeSession_ != 0 && result.imeSessionId != 0 &&
        result.imeSessionId != compositionImeSession_) {
      return std::nullopt;
    }
    if (expectedCompositionId_.valid() && result.snapshot.compositionId.valid() &&
        result.snapshot.compositionId != expectedCompositionId_) {
      return std::nullopt;
    }
  }

  // Filter stale preview snapshots.
  if (result.snapshot.compositionId == snapshot_.compositionId &&
      result.snapshot.editSequence < snapshot_.editSequence) {
    return std::nullopt;
  }

  snapshot_ = result.snapshot;
  if (expectActiveComposition_ && !expectedCompositionId_.valid() &&
      result.snapshot.compositionId.valid()) {
    expectedCompositionId_ = result.snapshot.compositionId;
  }
  const bool nowComposing = !snapshot_.preeditUtf8.empty();
  phase_ = nowComposing ? KeyboardPhase::Composing : KeyboardPhase::Ready;

  if (!nowComposing) {
    rawPreeditAscii_.clear();
    compositionOwnerTicket_.reset();
    compositionImeSession_ = 0;
    expectedCompositionId_ = {};
    expectActiveComposition_ = false;
  }

  if (pendingSwitchAfterCommit_ && !nowComposing) {
    pendingSwitchAfterCommit_ = false;
    preferredChineseMode_ = pendingSwitchTargetChinese_;
    chineseMode_ = pendingSwitchTargetChinese_ && imeAvailable_;
  }

  if (result.commitUtf8 && !result.commitUtf8->empty()) {
    // Deduplicate commit by monotonic CommitId (spec 13.4).
    if (result.commitId.valid() && result.commitId <= lastHandledCommitId_) {
      return std::nullopt;
    }
    if (result.commitId.valid()) {
      lastHandledCommitId_ = result.commitId;
    }
    if (vrcMode) {
      bool truncated = false;
      insertIntoVrcDraft(*result.commitUtf8, truncated);
      TextDispatchCommand cmd{};
      cmd.kind = TextDispatchKind::VrcChatboxTyping;
      cmd.commitId = result.commitId;
      cmd.typingActive = !vrcDraftUtf8_.empty();
      return cmd;
    }
    TextDispatchCommand cmd{};
    cmd.kind = TextDispatchKind::UnicodeText;
    cmd.ticket = *focusTicket_;
    cmd.commitId = result.commitId;
    cmd.textUtf8 = *result.commitUtf8;
    return cmd;
  }
  return std::nullopt;
}

KeyboardStateMachine::Output KeyboardStateMachine::confirmModeSwitchKeepAndCommit() {
  Output out{};
  if (!modeSwitchPrompt_.active) return out;
  const bool nextChinese = modeSwitchPrompt_.targetChinese;
  modeSwitchPrompt_ = {};
  const bool canCommit = focusTicket_.has_value() || outputTarget_ == KeyboardOutputTarget::VrcOsc;
  if (canCommit && hasPendingComposition() && !snapshot_.candidates.empty()) {
    // Forward selection through the real IME engine instead of copying display text (fixes H09!).
    KeyIntent sel{};
    sel.kind = KeyIntentKind::SelectCandidate;
    sel.candidateIndex = 0;
    sel.expectedPage = snapshot_.pageNo;
    sel.expectedEditSeq = snapshot_.editSequence;
    out.forwardToIme = true;
    out.imeIntent = sel;
    pendingSwitchAfterCommit_ = true;
    pendingSwitchTargetChinese_ = nextChinese;
  } else {
    preferredChineseMode_ = nextChinese;
    chineseMode_ = nextChinese && imeAvailable_;
    clearCompositionState();
    phase_ = canCommit ? KeyboardPhase::Ready : KeyboardPhase::AwaitTarget;
  }
  return out;
}

void KeyboardStateMachine::confirmModeSwitchDiscard() {
  if (!modeSwitchPrompt_.active) return;
  const bool nextChinese = modeSwitchPrompt_.targetChinese;
  modeSwitchPrompt_ = {};
  clearCompositionState();
  preferredChineseMode_ = nextChinese;
  chineseMode_ = nextChinese && imeAvailable_;
  const bool ready = focusTicket_.has_value() || outputTarget_ == KeyboardOutputTarget::VrcOsc;
  phase_ = ready ? KeyboardPhase::Ready : KeyboardPhase::AwaitTarget;
}

void KeyboardStateMachine::cancelModeSwitchPrompt() {
  modeSwitchPrompt_ = {};
}

void KeyboardStateMachine::beginBackspaceHold(TimePoint now) {
  backspaceHeld_ = true;
  backspaceFirstTickDone_ = false;
  backspaceStartedComposing_ = hasPendingComposition();
  backspaceNextTick_ = now + fromMilliseconds(kBackspaceRepeatDelayMs);
}

bool KeyboardStateMachine::tickBackspaceHold(TimePoint now) {
  if (!backspaceHeld_ || now < backspaceNextTick_) return false;
  // Do NOT cross over from deleting pinyin into deleting committed host text in one hold (fixes D01!).
  if (backspaceStartedComposing_ && !hasPendingComposition()) {
    endBackspaceHold();
    return false;
  }
  backspaceFirstTickDone_ = true;
  backspaceNextTick_ = now + fromMilliseconds(kBackspaceRepeatIntervalMs);
  return true;
}

void KeyboardStateMachine::endBackspaceHold() {
  backspaceHeld_ = false;
  backspaceFirstTickDone_ = false;
  backspaceStartedComposing_ = false;
}

}  // namespace wd::domain
