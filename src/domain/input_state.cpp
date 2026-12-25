#include "domain/input_state.hpp"

#include <algorithm>

namespace wd::domain {

void InputLedger::recordTouchDown(std::uint32_t pointerId, std::int32_t x, std::int32_t y) {
  touchActive_ = true;
  hasTouchUpdate_ = false;
  touchPointerId_ = pointerId;
  lastTouchX_ = x;
  lastTouchY_ = y;
}

void InputLedger::recordTouchUpdate(std::int32_t x, std::int32_t y) {
  if (!touchActive_) return;
  hasTouchUpdate_ = true;
  lastTouchX_ = x;
  lastTouchY_ = y;
}

void InputLedger::clearTouch() {
  touchActive_ = false;
  hasTouchUpdate_ = false;
  touchPointerId_ = 0;
}

void InputLedger::recordMouseDown(MouseButton btn) {
  if (btn == MouseButton::Primary) mousePrimaryDown_ = true;
  if (btn == MouseButton::Secondary) mouseSecondaryDown_ = true;
}

void InputLedger::clearMouse(MouseButton btn) {
  if (btn == MouseButton::Primary) mousePrimaryDown_ = false;
  if (btn == MouseButton::Secondary) mouseSecondaryDown_ = false;
}

void InputLedger::recordVkDown(std::uint16_t vk) {
  if (std::find(activeVks_.begin(), activeVks_.end(), vk) == activeVks_.end()) {
    activeVks_.push_back(vk);
  }
}

void InputLedger::clearVk(std::uint16_t vk) {
  activeVks_.erase(std::remove(activeVks_.begin(), activeVks_.end(), vk), activeVks_.end());
}

void InputLedger::clearAll() {
  clearTouch();
  mousePrimaryDown_ = false;
  mouseSecondaryDown_ = false;
  activeVks_.clear();
}

bool PointerRouter::canHandActivate(
    Hand hand, const std::optional<Hit>& hit, const Context& ctx) const {
  if (!hit || !hit->valid()) return false;
  // Wearing hand cannot activate its own watch by default (spec 8.1).
  if (hit->panel == PanelKind::Watch && hand == ctx.watchHand) {
    return false;
  }
  return true;
}

bool PointerRouter::canHandGrab(
    Hand hand, const std::optional<Hit>& hit, const Context& ctx) const {
  // hit->occludes() covers both Actionable controls (buttons, keys, candidates, desktop content,
  // grab handles, blank area) AND Occluded disabled controls inside panel bounds, while rejecting
  // Miss hits outside rounded corners.
  if (!hit || !hit->occludes()) return false;
  if (hit->panel == PanelKind::Watch && hand == ctx.watchHand) {
    return false;
  }
  return true;
}

void PointerRouter::requireFreshRelease() {
  waitReleaseLeft_ = true;
  waitReleaseRight_ = true;
}

void PointerRouter::enterFault(const std::string& reason) {
  phase_ = PointerPhase::Fault;
  ownerHand_ = Hand::None;
  ownerPanel_ = PanelKind::None;
  ownerAction_ = ActionId::None;
  faultReason_ = reason;
  requireFreshRelease();
}

void PointerRouter::clearFault() {
  if (phase_ == PointerPhase::Fault) {
    phase_ = PointerPhase::Idle;
    faultReason_.clear();
    requireFreshRelease();
  }
}

std::vector<InputCommand> PointerRouter::releaseAll(const std::string& reason) {
  std::vector<InputCommand> cmds;
  if (phase_ == PointerPhase::TouchContact) {
    InputCommand c{};
    c.kind = InputCommandKind::TouchCancel;
    c.hand = ownerHand_;
    c.panel = ownerPanel_;
    c.panelUv = lastValidUv;
    c.sourceEpoch = ownerSourceEpoch;
    c.reason = reason;
    cmds.push_back(std::move(c));
  } else if (phase_ == PointerPhase::MouseDrag) {
    InputCommand c{};
    c.kind = InputCommandKind::MouseButtonUp;
    c.hand = ownerHand_;
    c.panel = ownerPanel_;
    c.panelUv = lastValidUv;
    c.mouseButton = ownerMouseButton_;
    c.sourceEpoch = ownerSourceEpoch;
    c.reason = reason;
    cmds.push_back(std::move(c));
  } else if (phase_ == PointerPhase::GrabPanel) {
    InputCommand c{};
    c.kind = InputCommandKind::GrabCancel;
    c.hand = ownerHand_;
    c.panel = ownerPanel_;
    c.reason = reason;
    cmds.push_back(std::move(c));
  } else if (phase_ == PointerPhase::PressUi) {
    InputCommand c{};
    c.kind = InputCommandKind::UiCancel;
    c.hand = ownerHand_;
    c.panel = ownerPanel_;
    c.actionId = ownerAction_;
    c.controlParam = ownerParam_;
    c.reason = reason;
    cmds.push_back(std::move(c));
  }

  InputCommand all{};
  all.kind = InputCommandKind::ReleaseAll;
  all.reason = reason;
  cmds.push_back(std::move(all));

  ownerHand_ = Hand::None;
  ownerPanel_ = PanelKind::None;
  ownerControlKind_ = ControlKind::None;
  ownerAction_ = ActionId::None;
  ownerParam_ = 0;
  ownerTextSelectCopy_ = false;
  if (phase_ != PointerPhase::Fault) {
    phase_ = PointerPhase::Idle;
  }
  requireFreshRelease();
  return cmds;
}

PointerRouter::StepResult PointerRouter::step(
    const Context& ctx,
    const HandActionState& left,
    const HandActionState& right,
    const std::optional<Hit>& leftHit,
    const std::optional<Hit>& rightHit) {
  StepResult res{};

  // Update fresh-release gates ONLY on valid neutral samples (fixes H10 / D07).
  // Differentiate unbound runtime state (selectBound=false, aimBound=true) from synthetic test input.
  if (left.connected && left.poseValid && !left.selectDown && !left.secondaryDown && !left.grabDown &&
      (left.neutralSampleValid || left.selectBound || !left.aimBound)) {
    waitReleaseLeft_ = false;
  }
  if (right.connected && right.poseValid && !right.selectDown && !right.secondaryDown && !right.grabDown &&
      (right.neutralSampleValid || right.selectBound || !right.aimBound)) {
    waitReleaseRight_ = false;
  }

  if (phase_ == PointerPhase::Fault) {
    res.phase = PointerPhase::Fault;
    return res;
  }

  if (ctx.suspended || ctx.dashboardActive || !ctx.interactiveAllowed) {
    if (phase_ != PointerPhase::Idle && phase_ != PointerPhase::Hover) {
      res.commands = releaseAll(ctx.suspended ? "suspended" : "dashboard_or_inactive");
    } else {
      requireFreshRelease();
      phase_ = PointerPhase::Idle;
    }
    res.phase = phase_;
    return res;
  }

  const auto getState = [&](Hand h) -> const HandActionState& {
    return (h == Hand::Left) ? left : right;
  };
  const auto getHit = [&](Hand h) -> const std::optional<Hit>& {
    return (h == Hand::Left) ? leftHit : rightHit;
  };

  // Active ownership handling: locked until release/cancel/loss.
  if (phase_ == PointerPhase::PressUi || phase_ == PointerPhase::GrabPanel ||
      phase_ == PointerPhase::TouchContact || phase_ == PointerPhase::MouseDrag) {
    const HandActionState& st = getState(ownerHand_);
    const std::optional<Hit>& curHit = getHit(ownerHand_);

    if (!st.connected || !st.poseValid) {
      res.commands = releaseAll("owner_hand_lost");
      res.phase = phase_;
      return res;
    }

    if ((phase_ == PointerPhase::TouchContact || phase_ == PointerPhase::MouseDrag) &&
        (ownerSourceEpoch != ctx.currentSourceEpoch || !ctx.desktopFrameReady || ctx.viewOnly)) {
      res.commands = releaseAll("source_invalidated");
      res.phase = phase_;
      return res;
    }

    if (st.cancelJustPressed) {
      if (phase_ == PointerPhase::GrabPanel) {
        InputCommand c{};
        c.kind = InputCommandKind::GrabCancel;
        c.hand = ownerHand_;
        c.panel = ownerPanel_;
        c.reason = "user_cancel";
        res.commands.push_back(std::move(c));
        ownerHand_ = Hand::None;
        ownerPanel_ = PanelKind::None;
        phase_ = PointerPhase::Idle;
        requireFreshRelease();
      } else {
        res.commands = releaseAll("user_cancel");
      }
      res.phase = phase_;
      return res;
    }

    if (phase_ == PointerPhase::PressUi) {
      const bool sameRevision =
          curHit.has_value() && curHit->layoutRevision == ownerLayoutRev;
      const bool insideSame =
          sameRevision && curHit->valid() &&
          curHit->panel == ownerPanel_ &&
          curHit->controlKind == ownerControlKind_ &&
          curHit->actionId == ownerAction_ &&
          curHit->controlParam == ownerParam_;
      if (!st.selectDown || st.selectJustReleased) {
        InputCommand c{};
        c.kind = sameRevision ? InputCommandKind::UiRelease : InputCommandKind::UiCancel;
        c.hand = ownerHand_;
        c.panel = ownerPanel_;
        c.actionId = ownerAction_;
        c.controlParam = ownerParam_;
        c.insideControl = insideSame;
        c.emitHaptic = insideSame;
        c.layoutRevision = ownerLayoutRev;
        if (!sameRevision) c.reason = "layout_revision_changed";
        res.commands.push_back(std::move(c));
        ownerHand_ = Hand::None;
        ownerPanel_ = PanelKind::None;
        ownerControlKind_ = ControlKind::None;
        ownerAction_ = ActionId::None;
        ownerParam_ = 0;
        phase_ = PointerPhase::Idle;
      } else {
        if (curHit && curHit->valid()) {
          res.activeHit = curHit;
        }
      }
      res.phase = phase_;
      res.ownerHand = ownerHand_;
      return res;
    }

    if (phase_ == PointerPhase::GrabPanel) {
      if (!st.grabDown || st.grabJustReleased) {
        InputCommand c{};
        c.kind = InputCommandKind::GrabEnd;
        c.hand = ownerHand_;
        c.panel = ownerPanel_;
        c.emitHaptic = true;
        res.commands.push_back(std::move(c));
        ownerHand_ = Hand::None;
        ownerPanel_ = PanelKind::None;
        phase_ = PointerPhase::Idle;
      } else {
        InputCommand c{};
        c.kind = InputCommandKind::GrabUpdate;
        c.hand = ownerHand_;
        c.panel = ownerPanel_;
        const bool ownerStickActive =
            std::fabs(st.axis.x) >= 0.22f || std::fabs(st.axis.y) >= 0.22f;
        const bool rightStickFallback =
            !ownerStickActive && right.connected &&
            (std::fabs(right.axis.x) >= 0.22f || std::fabs(right.axis.y) >= 0.22f);
        c.axis = rightStickFallback ? right.axis : st.axis;
        res.commands.push_back(std::move(c));
      }
      res.phase = phase_;
      res.ownerHand = ownerHand_;
      return res;
    }

    if (phase_ == PointerPhase::TouchContact) {
      if (curHit && curHit->valid() && curHit->panel == PanelKind::Desktop) {
        lastValidUv = curHit->panelUv;
      }
      if (!st.selectDown || st.selectJustReleased) {
        InputCommand c{};
        c.kind = InputCommandKind::TouchUp;
        c.hand = ownerHand_;
        c.panel = ownerPanel_;
        c.panelUv = lastValidUv;
        c.sourceEpoch = ownerSourceEpoch;
        res.commands.push_back(std::move(c));
        ownerHand_ = Hand::None;
        ownerPanel_ = PanelKind::None;
        phase_ = PointerPhase::Idle;
      } else {
        InputCommand c{};
        c.kind = InputCommandKind::TouchMove;
        c.hand = ownerHand_;
        c.panel = ownerPanel_;
        c.panelUv = lastValidUv;
        c.sourceEpoch = ownerSourceEpoch;
        res.commands.push_back(std::move(c));
        if (curHit && curHit->occludes()) {
          res.activeHit = curHit;
        }
      }
      res.phase = phase_;
      res.ownerHand = ownerHand_;
      return res;
    }

    if (phase_ == PointerPhase::MouseDrag) {
      const bool buttonReleased =
          (ownerMouseButton_ == MouseButton::Primary)
              ? (!st.selectDown || st.selectJustReleased)
              : (!st.secondaryDown || st.secondaryJustReleased);
      if (curHit && curHit->valid() && curHit->panel == PanelKind::Desktop) {
        lastValidUv = curHit->panelUv;
      }
      InputCommand move{};
      move.kind = InputCommandKind::MouseMove;
      move.hand = ownerHand_;
      move.panel = ownerPanel_;
      move.panelUv = lastValidUv;
      move.textSelectCopy = ownerTextSelectCopy_;
      move.sourceEpoch = ownerSourceEpoch;
      res.commands.push_back(std::move(move));

      if (buttonReleased) {
        InputCommand up{};
        up.kind = InputCommandKind::MouseButtonUp;
        up.hand = ownerHand_;
        up.panel = ownerPanel_;
        up.panelUv = lastValidUv;
        up.mouseButton = ownerMouseButton_;
        up.textSelectCopy = ownerTextSelectCopy_;
        up.sourceEpoch = ownerSourceEpoch;
        res.commands.push_back(std::move(up));
        ownerHand_ = Hand::None;
        ownerPanel_ = PanelKind::None;
        ownerTextSelectCopy_ = false;
        phase_ = PointerPhase::Idle;
      } else {
        if (curHit && curHit->occludes()) {
          res.activeHit = curHit;
        }
      }
      res.phase = phase_;
      res.ownerHand = ownerHand_;
      return res;
    }
  }

  // No active ownership: arbitrate new press.
  // Paste (tap Right B) ONLY works on the floating desktop window (not wrist preview)
  // while controller focus is on DesktopContent.
  const bool rightFocusOnFloatingDesk =
      !ctx.desktopIsPreview &&
      rightHit.has_value() && rightHit->valid() &&
      rightHit->panel == PanelKind::Desktop &&
      rightHit->controlKind == ControlKind::DesktopContent;
  const bool leftFocusOnFloatingDesk =
      !ctx.desktopIsPreview &&
      leftHit.has_value() && leftHit->valid() &&
      leftHit->panel == PanelKind::Desktop &&
      leftHit->controlKind == ControlKind::DesktopContent;
  const bool rightOccludesOtherPanel =
      rightHit.has_value() && rightHit->occludes() && rightHit->panel != PanelKind::Desktop;
  const bool activeFocusOnFloatingDesk =
      rightFocusOnFloatingDesk || (leftFocusOnFloatingDesk && !rightOccludesOtherPanel);
  if (!ctx.viewOnly && ctx.desktopFrameReady &&
      activeFocusOnFloatingDesk &&
      right.connected && right.poseValid && !waitReleaseRight_ &&
      right.secondaryJustPressed) {
    if (rightFocusOnFloatingDesk) lastActiveHand_ = Hand::Right;
    const auto& targetHit = rightFocusOnFloatingDesk ? rightHit : leftHit;
    InputCommand paste{};
    paste.kind = InputCommandKind::PasteShortcut;
    paste.hand = Hand::Right;
    paste.panel = PanelKind::Desktop;
    paste.panelUv = targetHit->panelUv;
    paste.sourceEpoch = ctx.currentSourceEpoch;
    res.commands.push_back(std::move(paste));
    res.phase = PointerPhase::Hover;
    res.hoverHand = rightFocusOnFloatingDesk ? Hand::Right : Hand::Left;
    res.hoverHit = targetHit;
    return res;
  }

  // If both hands press in the same frame, prefer the non-watch hand (spec 8.1).
  const bool leftCanGrab =
      left.connected && left.poseValid && !waitReleaseLeft_ &&
      left.grabJustPressed &&
      canHandGrab(Hand::Left, leftHit, ctx);
  const bool leftCanClick =
      left.connected && left.poseValid && !waitReleaseLeft_ &&
      (left.selectJustPressed || left.secondaryJustPressed) &&
      canHandActivate(Hand::Left, leftHit, ctx);
  const bool leftCanPress = leftCanGrab || leftCanClick;

  const bool rightCanGrab =
      right.connected && right.poseValid && !waitReleaseRight_ &&
      right.grabJustPressed &&
      canHandGrab(Hand::Right, rightHit, ctx);
  const bool rightCanClick =
      right.connected && right.poseValid && !waitReleaseRight_ &&
      (right.selectJustPressed || right.secondaryJustPressed) &&
      canHandActivate(Hand::Right, rightHit, ctx);
  const bool rightCanPress = rightCanGrab || rightCanClick;

  Hand winner = Hand::None;
  if (leftCanPress && rightCanPress) {
    winner = (ctx.watchHand == Hand::Left) ? Hand::Right : Hand::Left;
    // Losing hand must release before pressing again.
    if (winner == Hand::Right) waitReleaseLeft_ = true;
    else waitReleaseRight_ = true;
  } else if (leftCanPress) {
    winner = Hand::Left;
  } else if (rightCanPress) {
    winner = Hand::Right;
  }

  if (winner != Hand::None) {
    const HandActionState& st = getState(winner);
    const Hit& hit = *getHit(winner);

    // Priority 1: Grip (waist button) grabs the window from anywhere inside its bounds.
    if (st.grabJustPressed && canHandGrab(winner, getHit(winner), ctx)) {
      lastActiveHand_ = winner;
      ownerHand_ = winner;
      ownerPanel_ = hit.panel;
      ownerLayoutRev = hit.layoutRevision;
      phase_ = PointerPhase::GrabPanel;

      InputCommand c{};
      c.kind = InputCommandKind::GrabBegin;
      c.hand = winner;
      c.panel = hit.panel;
      c.panelUv = hit.panelUv;
      c.emitHaptic = true;
      res.commands.push_back(std::move(c));
      res.activeHit = hit;
      res.phase = phase_;
      res.ownerHand = ownerHand_;
      return res;
    }

    // Priority 2: Trigger / Secondary interacts strictly with UI controls or DesktopContent.
    if (canHandActivate(winner, getHit(winner), ctx)) {
      const bool desktopContentAllowed =
          hit.controlKind == ControlKind::DesktopContent &&
          !ctx.viewOnly &&
          ctx.desktopFrameReady &&
          (!ctx.desktopIsPreview || ctx.allowPreviewInput);

      if (st.selectJustPressed &&
          (hit.controlKind == ControlKind::Button ||
           hit.controlKind == ControlKind::KeyButton ||
           hit.controlKind == ControlKind::CandidateItem)) {
        lastActiveHand_ = winner;
        ownerHand_ = winner;
        ownerPanel_ = hit.panel;
        ownerControlKind_ = hit.controlKind;
        ownerAction_ = hit.actionId;
        ownerParam_ = hit.controlParam;
        ownerLayoutRev = hit.layoutRevision;
        phase_ = PointerPhase::PressUi;

        InputCommand c{};
        c.kind = InputCommandKind::UiPress;
        c.hand = winner;
        c.panel = hit.panel;
        c.actionId = hit.actionId;
        c.controlParam = hit.controlParam;
        c.panelUv = hit.panelUv;
        c.layoutRevision = hit.layoutRevision;
        res.commands.push_back(std::move(c));
        res.activeHit = hit;
        res.phase = phase_;
        res.ownerHand = ownerHand_;
        return res;
      }

      if (desktopContentAllowed) {
        lastValidUv = hit.panelUv;
        ownerHand_ = winner;
        ownerPanel_ = hit.panel;
        ownerSourceEpoch = ctx.currentSourceEpoch;
        ownerLayoutRev = hit.layoutRevision;

        // Holding Right A while pulling trigger on the floating window's DesktopContent
        // temporarily drags with primary mouse button (Touch & Mouse) and auto-copies on release.
        const bool startTextSelect =
            !ctx.desktopIsPreview &&
            hit.panel == PanelKind::Desktop &&
            right.textSelectDown &&
            st.selectJustPressed;
        if (ctx.inputMode == InputMode::Touch && st.selectJustPressed && !startTextSelect) {
          lastActiveHand_ = winner;
          phase_ = PointerPhase::TouchContact;
          InputCommand c{};
          c.kind = InputCommandKind::TouchDown;
          c.hand = winner;
          c.panel = hit.panel;
          c.panelUv = hit.panelUv;
          c.sourceEpoch = ctx.currentSourceEpoch;
          res.commands.push_back(std::move(c));
          res.activeHit = hit;
          res.phase = phase_;
          res.ownerHand = ownerHand_;
          return res;
        }

        if (startTextSelect ||
            (ctx.inputMode == InputMode::Mouse &&
             (st.selectJustPressed || st.secondaryJustPressed))) {
          lastActiveHand_ = winner;
          const std::uint64_t txId = nextTransactionId_++;
          ownerMouseButton_ = startTextSelect ? MouseButton::Primary
                              : (st.selectJustPressed ? MouseButton::Primary : MouseButton::Secondary);
          ownerTextSelectCopy_ = startTextSelect;
          phase_ = PointerPhase::MouseDrag;

          InputCommand move{};
          move.kind = InputCommandKind::MouseMove;
          move.transactionId = txId;
          move.hand = winner;
          move.panel = hit.panel;
          move.panelUv = hit.panelUv;
          move.textSelectCopy = startTextSelect;
          move.sourceEpoch = ctx.currentSourceEpoch;
          res.commands.push_back(std::move(move));

          InputCommand down{};
          down.kind = InputCommandKind::MouseButtonDown;
          down.transactionId = txId;
          down.hand = winner;
          down.panel = hit.panel;
          down.panelUv = hit.panelUv;
          down.mouseButton = ownerMouseButton_;
          down.textSelectCopy = startTextSelect;
          down.sourceEpoch = ctx.currentSourceEpoch;
          res.commands.push_back(std::move(down));
          res.activeHit = hit;
          res.phase = phase_;
          res.ownerHand = ownerHand_;
          return res;
        }
      }
    }
  }

  // Hover & scroll wheel handling when idle.
  // Use canHandGrab so hoverHit stays populated across disabled controls inside the panel
  // (preventing perimeter glow flicker).
  const bool leftHover = canHandGrab(Hand::Left, leftHit, ctx);
  const bool rightHover = canHandGrab(Hand::Right, rightHit, ctx);
  if (leftHover || rightHover) {
    const bool leftPanelPress =
        leftHover && left.connected && left.poseValid && !waitReleaseLeft_ &&
        (left.selectJustPressed || left.grabJustPressed || left.secondaryJustPressed);
    const bool rightPanelPress =
        rightHover && right.connected && right.poseValid && !waitReleaseRight_ &&
        (right.selectJustPressed || right.grabJustPressed || right.secondaryJustPressed);
    if (leftPanelPress && !rightPanelPress) {
      lastActiveHand_ = Hand::Left;
    } else if (rightPanelPress && !leftPanelPress) {
      lastActiveHand_ = Hand::Right;
    } else if (leftPanelPress && rightPanelPress) {
      lastActiveHand_ = (ctx.watchHand == Hand::Left) ? Hand::Right : Hand::Left;
    }

    phase_ = PointerPhase::Hover;
    Hand hoverHand = Hand::None;
    if (leftHover && rightHover) {
      if (lastActiveHand_ == Hand::Left) {
        hoverHand = Hand::Left;
      } else if (lastActiveHand_ == Hand::Right) {
        hoverHand = Hand::Right;
      } else if (ctx.watchHand == Hand::Left) {
        hoverHand = Hand::Right;
      } else if (ctx.watchHand == Hand::Right) {
        hoverHand = Hand::Left;
      } else {
        hoverHand = (rightHit->distance <= leftHit->distance) ? Hand::Right : Hand::Left;
      }
    } else {
      hoverHand = leftHover ? Hand::Left : Hand::Right;
    }
    const Hit& h = *getHit(hoverHand);
    res.hoverHand = hoverHand;
    res.hoverHit = h;

    // Emit scroll wheel on DesktopContent when no grab is active:
    // - Touch mode: right joystick always scrolls regardless of which hand hovers DesktopContent.
    // - Mouse mode: hovering hand joystick scrolls, falling back to right joystick if idle.
    if (!ctx.viewOnly && ctx.desktopFrameReady &&
        h.valid() && h.controlKind == ControlKind::DesktopContent &&
        (!ctx.desktopIsPreview || ctx.allowPreviewInput)) {
      if (ctx.inputMode == InputMode::Touch) {
        if (right.connected && std::fabs(right.axis.y) >= 0.22f) {
          InputCommand wheel{};
          wheel.kind = InputCommandKind::MouseWheel;
          wheel.hand = Hand::Right;
          wheel.panel = h.panel;
          wheel.panelUv = h.panelUv;
          wheel.axis = right.axis;
          wheel.sourceEpoch = ctx.currentSourceEpoch;
          res.commands.push_back(std::move(wheel));
        }
      } else if (ctx.inputMode == InputMode::Mouse) {
        const HandActionState& st = getState(hoverHand);
        const bool hoverHasAxis = std::fabs(st.axis.y) >= 0.22f;
        const bool rightFallback = !hoverHasAxis && right.connected && std::fabs(right.axis.y) >= 0.22f;
        if (hoverHasAxis || rightFallback) {
          InputCommand wheel{};
          wheel.kind = InputCommandKind::MouseWheel;
          wheel.hand = hoverHasAxis ? hoverHand : Hand::Right;
          wheel.panel = h.panel;
          wheel.panelUv = h.panelUv;
          wheel.axis = hoverHasAxis ? st.axis : right.axis;
          wheel.sourceEpoch = ctx.currentSourceEpoch;
          res.commands.push_back(std::move(wheel));
        }
      }
    }
  } else {
    phase_ = PointerPhase::Idle;
  }

  res.phase = phase_;
  res.ownerHand = ownerHand_;
  return res;
}

SceneInputBlockDecision SceneInputBlockGate::update(const Input& in) {
  if (!in.runtimeActive) {
    reset();
    return {};
  }

  auto updateChannel = [&](bool direct, bool buttonsHeld,
                           bool& blocked, TimePoint& lastDirect, bool& hasDirect) {
    if (direct) {
      blocked = true;
      lastDirect = in.now;
      hasDirect = true;
    } else if (blocked) {
      const double elapsedMs = hasDirect ? toMilliseconds(in.now - lastDirect) : 9999.0;
      const bool stayBlocked =
          (buttonsHeld && elapsedMs < kMaxPostCloseHoldMs) ||
          (in.panelVisible && elapsedMs < kReleaseTailMs);
      if (!stayBlocked) {
        blocked = false;
      }
    }
  };

  const bool directLeft = in.panelVisible && (in.leftHovering || in.ownerHand == Hand::Left);
  const bool directRight = in.panelVisible && (in.rightHovering || in.ownerHand == Hand::Right);
  const bool directScrollRight =
      in.panelVisible && (directRight || in.hoveringDesktopContent || in.grabActive);

  updateChannel(directLeft, in.leftButtonsHeld,
                blockedLeft_, lastDirectLeft_, hasDirectLeft_);
  updateChannel(directRight, in.rightButtonsHeld,
                blockedRight_, lastDirectRight_, hasDirectRight_);
  updateChannel(directScrollRight, in.rightButtonsHeld,
                blockedScrollRight_, lastDirectScrollRight_, hasDirectScrollRight_);

  return SceneInputBlockDecision{blockedLeft_, blockedRight_, blockedScrollRight_};
}

void SceneInputBlockGate::reset() {
  blockedLeft_ = false;
  blockedRight_ = false;
  blockedScrollRight_ = false;
  lastDirectLeft_ = {};
  lastDirectRight_ = {};
  lastDirectScrollRight_ = {};
  hasDirectLeft_ = false;
  hasDirectRight_ = false;
  hasDirectScrollRight_ = false;
}

}  // namespace wd::domain
