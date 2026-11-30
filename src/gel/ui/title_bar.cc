// Copyright (C) 2026 Opera Norway AS. All rights reserved.
//
// This file is an original work developed by Opera.

#include "gel/ui/title_bar.h"

#include <algorithm>
#include <cmath>

#include "gel/ui/style.h"
#include "third_party/imgui/imgui/imgui.h"
#include "third_party/imgui/imgui/imgui_internal.h"

namespace {

bool Contains(const ImVec2& min, const ImVec2& max, const ImVec2& p) {
  return p.x >= min.x && p.x < max.x && p.y >= min.y && p.y < max.y;
}

}  // namespace

TitleBar::TitleBar(Delegate& delegate) : delegate_(delegate) {}

float TitleBar::GetHeight() {
  // As tall as the toolbar's band, which is the first row of the main window:
  // the window's top padding, a frame, and the spacing below it.
  const ImGuiStyle& style = ImGui::GetStyle();
  return std::round(style.WindowPadding.y + ImGui::GetFrameHeight() +
                    style.ItemSpacing.y);
}

void TitleBar::Update() {
  const ImGuiIO& io = ImGui::GetIO();
  const ImGuiViewport* viewport = ImGui::GetMainViewport();
  const float height = GetHeight();
  const ImVec2 min = viewport->Pos;
  const ImVec2 max(min.x + viewport->Size.x, min.y + height);
  const bool focused = delegate_.IsWindowActive();

  // Behind every window: nothing else is drawn here, and modal dimming, which
  // a title bar does not get either, is drawn above. Filled with the style's
  // border color, which sets it apart from the toolbar below.
  ImDrawList* dl = ImGui::GetBackgroundDrawList();
  dl->AddRectFilled(min, max, ImGui::GetColorU32(ImGuiCol_Border));

  // Buttons, right to left.
  struct ButtonRect {
    Button id;
    ImVec2 min, max;
  };
  ButtonRect buttons[3];
  int button_count = 0;
  // As large as the toolbar's buttons.
  const float size = std::round(ImGui::GetFrameHeight());
  const float y = std::round(min.y + (height - size) / 2);
  // The buttons line up with the toolbar's right edge.
  const float side_margin = std::round(ImGui::GetStyle().WindowPadding.x);
  float x = max.x - side_margin - size;
  auto add_button = [&](Button id) {
    buttons[button_count++] = {id, ImVec2(x, y), ImVec2(x + size, y + size)};
    x -= size + std::round(ImGui::GetStyle().ItemSpacing.x);
  };
  add_button(Button::kClose);
  if (delegate_.ShowMaximizeButton())
    add_button(Button::kMaximize);
  if (delegate_.ShowMinimizeButton())
    add_button(Button::kMinimize);
  // Left edge of the buttons, which the title stays clear of on both sides.
  const float buttons_width = max.x - (x + size);

  const ImVec2 mouse = io.MousePos;
  // Not under a window dragged over the title bar (the git console, say).
  // Left by a modal popup's dimming, which every other window is under.
  const bool over_bar =
      Contains(min, max, mouse) && !ImGui::GetCurrentContext()->HoveredWindow;
  Button hovered = Button::kNone;
  for (int i = 0; i < button_count; ++i) {
    if (Contains(buttons[i].min, buttons[i].max, mouse))
      hovered = buttons[i].id;
  }

  bool clicked = ImGui::IsMouseClicked(ImGuiMouseButton_Left);
  if (clicked && over_bar) {
    // With no window under the mouse, ImGui takes the click for one on the
    // void and clears the keyboard focus at the end of the frame, leaving the
    // keys that go to the focused window (arrows in the commit list, say)
    // dead until a click on a window. Owning the button keeps the click from
    // it, and the focus where it was, as a native title bar does.
    ImGui::SetKeyOwner(ImGuiKey_MouseLeft, ImHashStr("TitleBar"));
    pressed_ = hovered;
    if (hovered == Button::kNone) {
      // As GNOME's title bars do by default, maximize button or not.
      if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
        delegate_.OnMaximizeToggleRequested();
      } else {
        delegate_.OnMoveRequested();
      }
    }
  }
  if (ImGui::IsMouseClicked(ImGuiMouseButton_Right) && over_bar &&
      hovered == Button::kNone) {
    delegate_.OnWindowMenuRequested(static_cast<int>(mouse.x - min.x),
                                    static_cast<int>(mouse.y - min.y));
  }
  if (ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
    if (pressed_ != Button::kNone && pressed_ == hovered) {
      switch (pressed_) {
        case Button::kMinimize:
          delegate_.OnMinimizeRequested();
          break;
        case Button::kMaximize:
          delegate_.OnMaximizeToggleRequested();
          break;
        case Button::kClose:
          delegate_.OnCloseRequested();
          break;
        case Button::kNone:
          break;
      }
    }
    pressed_ = Button::kNone;
  }

  // The title and icons dim while the window is not the active one.
  const ImU32 icon_color =
      ImGui::GetColorU32(focused ? ImGuiCol_Text : ImGuiCol_TextDisabled);
  for (int i = 0; i < button_count; ++i) {
    const ButtonRect& b = buttons[i];
    const bool is_hovered = b.id == hovered;
    const bool down = is_hovered && pressed_ == b.id &&
                      ImGui::IsMouseDown(ImGuiMouseButton_Left);

    // Buttons of the toolbar's kind, close turning red.
    const bool is_close = b.id == Button::kClose;
    ImU32 bg;
    if (down) {
      bg = is_close ? ResolveColor(ColorId::kBrightRed)
                    : ImGui::GetColorU32(ImGuiCol_ButtonActive);
    } else if (is_hovered) {
      bg = is_close ? ResolveColor(ColorId::kRed)
                    : ImGui::GetColorU32(ImGuiCol_ButtonHovered);
    } else {
      bg = ImGui::GetColorU32(ImGuiCol_Button);
    }
    dl->AddRectFilled(b.min, b.max, bg, ImGui::GetStyle().FrameRounding);

    const float cx = (b.min.x + b.max.x) * 0.5f;
    const float cy = (b.min.y + b.max.y) * 0.5f;
    const float thickness = std::max(1.5f, size * 0.09f);
    switch (b.id) {
      case Button::kClose: {
        const float h = size * 0.20f;
        dl->AddLine(ImVec2(cx - h, cy - h), ImVec2(cx + h, cy + h), icon_color,
                    thickness);
        dl->AddLine(ImVec2(cx + h, cy - h), ImVec2(cx - h, cy + h), icon_color,
                    thickness);
        break;
      }
      case Button::kMaximize:
        if (delegate_.IsWindowMaximized()) {
          // Two overlapping squares: the front one at the lower left, the
          // back one showing at the upper right.
          const float h = size * 0.16f;
          const float off = size * 0.08f;
          dl->AddRect(ImVec2(cx - h - off, cy - h + off),
                      ImVec2(cx + h - off, cy + h + off), icon_color, 0, 0,
                      thickness);
          const float bx0 = cx - h + off, by0 = cy - h - off;
          const float bx1 = cx + h + off, by1 = cy + h - off;
          dl->AddLine(ImVec2(bx0, by0), ImVec2(bx1, by0), icon_color,
                      thickness);
          dl->AddLine(ImVec2(bx1, by0), ImVec2(bx1, by1), icon_color,
                      thickness);
          dl->AddLine(ImVec2(bx0, by0), ImVec2(bx0, cy - h + off), icon_color,
                      thickness);
          dl->AddLine(ImVec2(cx + h - off, by1), ImVec2(bx1, by1), icon_color,
                      thickness);
        } else {
          const float h = size * 0.20f;
          dl->AddRect(ImVec2(cx - h, cy - h), ImVec2(cx + h, cy + h),
                      icon_color, 0, 0, thickness);
        }
        break;
      case Button::kMinimize: {
        const float h = size * 0.22f;
        dl->AddLine(ImVec2(cx - h, cy), ImVec2(cx + h, cy), icon_color,
                    thickness);
        break;
      }
      case Button::kNone:
        break;
    }
  }

  // Title, centered in the bar unless that would run into the buttons, and
  // cut short with an ellipsis when it does not fit at all.
  const std::string& title = delegate_.GetWindowTitle();
  if (!title.empty()) {
    const float margin = buttons_width + side_margin;
    const float left = min.x + margin;
    const float right = max.x - margin;
    const float text_height = ImGui::GetTextLineHeight();
    const float text_y = std::round(min.y + (height - text_height) / 2);
    if (right > left) {
      std::string text = title;
      float width = ImGui::CalcTextSize(text.c_str()).x;
      if (width > right - left) {
        // Drop whole UTF-8 characters until it fits with an ellipsis.
        const char* kEllipsis = "...";
        const float ellipsis = ImGui::CalcTextSize(kEllipsis).x;
        while (!text.empty() &&
               ImGui::CalcTextSize(text.c_str()).x + ellipsis > right - left) {
          // One whole character: its continuation bytes, then its first.
          auto is_continuation = [](char c) {
            return (static_cast<unsigned char>(c) & 0xC0u) == 0x80u;
          };
          while (text.size() > 1 && is_continuation(text.back()))
            text.pop_back();
          text.pop_back();
        }
        text += kEllipsis;
        width = ImGui::CalcTextSize(text.c_str()).x;
      }
      const float text_x = std::round(std::clamp(
          min.x + (viewport->Size.x - width) / 2, left, right - width));
      dl->PushClipRect(ImVec2(left, min.y), ImVec2(right, max.y), true);
      // Faux bold, the font having no bold face, as the GNOME title is.
      dl->AddText(ImVec2(text_x, text_y), icon_color, text.c_str());
      dl->AddText(ImVec2(text_x + 1, text_y), icon_color, text.c_str());
      dl->PopClipRect();
    }
  }
}
