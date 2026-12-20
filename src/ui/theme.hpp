#pragma once

#include <cstdint>

namespace wd::ui {

struct Color {
  std::uint8_t r{0};
  std::uint8_t g{0};
  std::uint8_t b{0};
  std::uint8_t a{255};

  static constexpr Color rgba(std::uint8_t r, std::uint8_t g, std::uint8_t b, std::uint8_t a = 255) {
    return {r, g, b, a};
  }
};

// WristDesk system palette (v2 visual plan, dark glass + single accent blue)
namespace theme {

// Glass materials
constexpr Color kGlassBase{0x1C, 0x1C, 0x1E, 0xDB};            // #1C1C1E a=0.86
constexpr Color kGlassSheenTop{0xFF, 0xFF, 0xFF, 0x0F};        // #FFFFFF a=0.06
constexpr Color kGlassEdgeTop{0xFF, 0xFF, 0xFF, 0x38};         // #FFFFFF a=0.22
constexpr Color kGlassEdgeBottom{0xFF, 0xFF, 0xFF, 0x0F};      // #FFFFFF a=0.06
constexpr Color kGlassEdgeShadow{0x00, 0x00, 0x00, 0x59};      // #000000 a=0.35
constexpr Color kGlassOverlay{0x1C, 0x1C, 0x1E, 0xF0};         // #1C1C1E a=0.94
constexpr Color kGlassDim{0x00, 0x00, 0x00, 0x4D};             // #000000 a=0.30
constexpr Color kContentPlaceholderBg{0x0E, 0x0E, 0x10, 0xEB}; // #0E0E10 a=0.92

// Control & key fills
constexpr Color kFillControl{0xFF, 0xFF, 0xFF, 0x1A};          // #FFFFFF a=0.10
constexpr Color kFillControlHover{0xFF, 0xFF, 0xFF, 0x29};     // #FFFFFF a=0.16
constexpr Color kFillControlPressed{0xFF, 0xFF, 0xFF, 0x3D};   // #FFFFFF a=0.24
constexpr Color kFillKey{0xFF, 0xFF, 0xFF, 0x1F};              // #FFFFFF a=0.12
constexpr Color kFillKeyHover{0xFF, 0xFF, 0xFF, 0x2E};         // #FFFFFF a=0.18
constexpr Color kFillKeyPressed{0xFF, 0xFF, 0xFF, 0x42};       // #FFFFFF a=0.26
constexpr Color kFillKeyFunction{0xFF, 0xFF, 0xFF, 0x12};      // #FFFFFF a=0.07
constexpr Color kFillTrack{0xFF, 0xFF, 0xFF, 0x14};            // #FFFFFF a=0.08
constexpr Color kFillSegmentActive{0xFF, 0xFF, 0xFF, 0x3D};    // #FFFFFF a=0.24
constexpr Color kFillCandidatePrimary{0xFF, 0xFF, 0xFF, 0x1F}; // #FFFFFF a=0.12

// Labels & separator
constexpr Color kLabelPrimary{0xFF, 0xFF, 0xFF, 0xFF};         // #FFFFFF
constexpr Color kLabelSecondary{0xEB, 0xEB, 0xF5, 0x99};       // #EBEBF5 a=0.60
constexpr Color kLabelSecondaryBright{0xEB, 0xEB, 0xF5, 0xE0}; // #EBEBF5 a=0.88
constexpr Color kLabelTertiary{0xEB, 0xEB, 0xF5, 0x4D};        // #EBEBF5 a=0.30
constexpr Color kLabelDisabled{0xEB, 0xEB, 0xF5, 0x40};        // #EBEBF5 a=0.25
constexpr Color kSeparator{0xFF, 0xFF, 0xFF, 0x1A};            // #FFFFFF a=0.10

// Accent & semantic colors
constexpr Color kAccent{0x0A, 0x84, 0xFF, 0xFF};               // #0A84FF
constexpr Color kGreen{0x30, 0xD1, 0x58, 0xFF};                // #30D158
constexpr Color kOrange{0xFF, 0x9F, 0x0A, 0xFF};               // #FF9F0A
constexpr Color kRed{0xFF, 0x45, 0x3A, 0xFF};                  // #FF453A

// Grabber
constexpr Color kGrabberIdle{0xFF, 0xFF, 0xFF, 0x4D};          // #FFFFFF a=0.30
constexpr Color kGrabberHover{0xFF, 0xFF, 0xFF, 0xA6};         // #FFFFFF a=0.65
constexpr Color kGrabberActive{0xFF, 0xFF, 0xFF, 0xE6};        // #FFFFFF a=0.90

constexpr Color kTransparent{0x00, 0x00, 0x00, 0x00};

}  // namespace theme

}  // namespace wd::ui
