// Copyright (C) 2026 Opera Norway AS. All rights reserved.
//
// This file is an original work developed by Opera.

#include "gel/ui/utils.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <string>
#include <string_view>

#include "gel/git_version.h"
#include "gel/ui/colored_line.h"
#include "gel/ui/style.h"
#include "third_party/imgui/imgui/imgui.h"
#include "third_party/imgui/imgui/imgui_internal.h"
#include "third_party/kaliber/platform/platform.h"

namespace {

#if defined(OS_WIN)
// CreateProcess() takes at most 32767 characters. The rest is left for git's
// path and the options gel puts before the command (see commands/git.cc).
constexpr size_t kMaxCommandLine = 30000;
#else
// Well under exec()'s limit, which the environment shares: ARG_MAX is 2 MiB
// on most Linux systems, and 256 KiB on older macOS.
constexpr size_t kMaxCommandLine = size_t{128} * 1024;
#endif

// The space |arg| takes on a command line.
size_t CommandLineCost(std::string_view arg) {
#if defined(OS_WIN)
  // Quoted and preceded by a space. Escaping at worst doubles backslashes
  // and quotes (see exec_win.cc).
  return arg.size() +
         static_cast<size_t>(
             std::count_if(arg.begin(), arg.end(),
                           [](char c) { return c == '\\' || c == '"'; })) +
         3;
#else
  // NUL-terminated, and a pointer in argv.
  return arg.size() + 1 + sizeof(char*);
#endif
}

}  // namespace

std::vector<GitPathCommand> BuildGitPathCommands(
    const char* cmd,
    const std::vector<std::string>& paths,
    const std::vector<std::string>& flags,
    bool from_file) {
  if (paths.empty())
    return {};
  std::vector<std::string> base = {cmd};
  base.insert(base.end(), flags.begin(), flags.end());
  // The paths are file names, not patterns: without "literal", a file named
  // "draft-*" would also be staged or reverted along with "draft-1".
  constexpr std::string_view kLiteral = ":(literal)";
  std::vector<GitPathCommand> cmds;
  // --pathspec-from-file is in git 2.25 for add, checkout and restore, and
  // in 2.26 for rm. Until the version is known, the paths go in arguments,
  // which works with any git.
  if (from_file && GitVersionAtLeast(2, 26)) {
    GitPathCommand& c = cmds.emplace_back();
    c.args = std::move(base);
    c.args.emplace_back("--pathspec-from-file=-");
    c.args.emplace_back("--pathspec-file-nul");
    for (const auto& p : paths) {
      c.stdin_data += kLiteral;
      c.stdin_data += p;
      c.stdin_data.push_back('\0');
    }
    return cmds;
  }
  base.emplace_back("--");
  size_t base_cost = 0;
  for (const auto& arg : base)
    base_cost += CommandLineCost(arg);
  size_t cost = 0;
  for (const auto& p : paths) {
    std::string arg = std::string(kLiteral) + p;
    size_t arg_cost = CommandLineCost(arg);
    // At least one path per command, even one too long to fit, so that the
    // failure is reported rather than the path skipped.
    if (cmds.empty() || (cmds.back().args.size() > base.size() &&
                         cost + arg_cost > kMaxCommandLine)) {
      cmds.push_back({base, {}});
      cost = base_cost;
    }
    cmds.back().args.push_back(std::move(arg));
    cost += arg_cost;
  }
  return cmds;
}

std::string FetchSavedCommitMessage(const std::filesystem::path& git_dir) {
  for (const auto& name : {"MERGE_MSG", "SQUASH_MSG"}) {
    std::filesystem::path path = git_dir / name;
    if (std::filesystem::exists(path)) {
      std::ifstream stream(path);
      return std::string(std::istreambuf_iterator<char>(stream),
                         std::istreambuf_iterator<char>());
    }
  }
  return {};
}

void RenderColoredLine(const ColoredLine& line) {
  if (line.segments.empty())
    return;

  ImFont* font = ImGui::GetFont();
  float font_size = ImGui::GetFontSize();
  ImVec2 pos = ImGui::GetCursorScreenPos();
  ImDrawList* draw_list = ImGui::GetWindowDrawList();

  // Render each segment using ImDrawList::AddText with positions accumulated
  // via CalcTextSizeA. This avoids per-segment width rounding that
  // ImGui::TextUnformatted introduces (via CalcTextSize's ceil), which would
  // cause text positions to drift from the selection highlight measurements.
  float x_offset = 0;
  for (const auto& seg : line.segments) {
    uint32_t color = ResolveColor(seg.color);
    const char* text_begin = seg.text.c_str();
    const char* text_end = text_begin + seg.text.size();
    draw_list->AddText(font, font_size, ImVec2(pos.x + x_offset, pos.y), color,
                       text_begin, text_end);
    x_offset +=
        font->CalcTextSizeA(font_size, FLT_MAX, -1.0f, text_begin, text_end).x;
  }

  ImGui::Dummy(ImVec2(x_offset, ImGui::GetTextLineHeight()));
}

void ItemTooltip(const char* text, bool& any_hovered, bool tooltip_suppressed) {
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
    any_hovered = true;
    if (!tooltip_suppressed) {
      bool showing = ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal |
                                          ImGuiHoveredFlags_Stationary |
                                          ImGuiHoveredFlags_AllowWhenDisabled);
      if (showing)
        ImGui::SetTooltip("%s", text);
    }
  }
}

namespace {

// Mixes |c| toward |tint| by |t| and closes |ta| of the gap to opaque, so a
// translucent fill gains contrast on hover/press instead of only shifting hue.
ImVec4 Emphasize(const ImVec4& c, const ImVec4& tint, float t, float ta) {
  return ImVec4(c.x + (tint.x - c.x) * t, c.y + (tint.y - c.y) * t,
                c.z + (tint.z - c.z) * t, c.w + (1.0f - c.w) * ta);
}

}  // namespace

bool ToggleButton(const char* id, bool on, const ImVec2& size) {
  const ImVec4* colors = ImGui::GetStyle().Colors;
  // Step the feedback away from the window background: brighter on dark
  // themes, darker on light ones. Going the other way would sink the hovered
  // and pressed fills into the background instead of lifting them out of it.
  const ImVec4& bg = colors[ImGuiCol_WindowBg];
  bool dark = 0.2126f * bg.x + 0.7152f * bg.y + 0.0722f * bg.z < 0.5f;
  ImVec4 tint = dark ? ImVec4(1, 1, 1, 1) : ImVec4(0, 0, 0, 1);

  // Off starts from the plain button fill, on from the theme accent, and each
  // takes two steps of its own for hover and press. Themes that pick similar
  // colors for Button and ButtonActive would otherwise collapse those six
  // combinations into two or three distinguishable looks.
  ImVec4 fill = on ? colors[ImGuiCol_ButtonActive] : colors[ImGuiCol_Button];
  ImGui::PushStyleColor(ImGuiCol_Button, fill);
  ImGui::PushStyleColor(ImGuiCol_ButtonHovered,
                        Emphasize(fill, tint, 0.22f, 0.35f));
  ImGui::PushStyleColor(ImGuiCol_ButtonActive,
                        Emphasize(fill, tint, 0.42f, 0.65f));
  bool clicked = ImGui::Button(id, size);
  ImGui::PopStyleColor(3);

  // Outline the on state so it still reads as on while hovered or pressed,
  // and in layouts that draw no frame border at all.
  if (on) {
    const ImGuiStyle& style = ImGui::GetStyle();
    ImGui::GetWindowDrawList()->AddRect(
        ImGui::GetItemRectMin(), ImGui::GetItemRectMax(),
        ImGui::GetColorU32(Emphasize(fill, tint, 0.60f, 1.0f)),
        style.FrameRounding, ImDrawFlags_None,
        std::max(1.0f, style.FrameBorderSize));
  }
  return clicked;
}

namespace {

// A rotating three-quarter arc.
void DrawSpinnerArc(ImDrawList* dl,
                    ImVec2 center,
                    float radius,
                    float thickness,
                    ImU32 color) {
  float t = static_cast<float>(ImGui::GetTime()) * 6.0f;
  dl->PathArcTo(center, radius, t, t + IM_PI * 1.5f, 12);
  dl->PathStroke(color, 0, thickness);
}

}  // namespace

void DrawMouseSpinner() {
  float scale = ImGui::GetStyle()._MainScale;
  ImVec2 mouse = ImGui::GetMousePos();
  ImVec2 center(mouse.x + 22.0f * scale, mouse.y + 22.0f * scale);
  DrawSpinnerArc(ImGui::GetForegroundDrawList(), center, 7.0f * scale,
                 2.5f * scale, IM_COL32(200, 200, 200, 200));
}

void DrawBusySpinner(ImVec2 min, ImVec2 max) {
  float size = std::min(max.x - min.x, max.y - min.y);
  ImVec2 center((min.x + max.x) * 0.5f, (min.y + max.y) * 0.5f);
  DrawSpinnerArc(ImGui::GetWindowDrawList(), center, size * 0.3f,
                 std::max(1.5f, size * 0.1f),
                 ImGui::GetColorU32(ImGuiCol_Text));
}

void DrawRoundedFill(ImDrawList* dl,
                     ImVec2 min,
                     ImVec2 max,
                     float rounding,
                     float fill_w,
                     unsigned int color) {
  if (fill_w <= 0.0f)
    return;
  float w = max.x - min.x;
  float h = max.y - min.y;
  float r = std::min(rounding, std::min(w, h) * 0.5f);
  if (fill_w >= w) {
    dl->AddRectFilled(min, max, color, r);
    return;
  }
  if (r <= 0.0f) {
    dl->AddRectFilled(min, ImVec2(min.x + fill_w, max.y), color);
    return;
  }

  // The rounded outline, clockwise from the top-left arc.
  ImVector<ImVec2> outline;
  constexpr int kSegments = 8;
  auto arc = [&](ImVec2 center, float from, float to) {
    for (int i = 0; i <= kSegments; ++i) {
      float a = from + (to - from) * i / kSegments;
      outline.push_back(
          ImVec2(center.x + r * std::cos(a), center.y + r * std::sin(a)));
    }
  };
  constexpr float kPi = 3.14159265358979f;
  arc(ImVec2(min.x + r, min.y + r), kPi, kPi * 1.5f);         // Top left.
  arc(ImVec2(max.x - r, min.y + r), kPi * 1.5f, kPi * 2.0f);  // Top right.
  arc(ImVec2(max.x - r, max.y - r), 0.0f, kPi * 0.5f);        // Bottom right.
  arc(ImVec2(min.x + r, max.y - r), kPi * 0.5f, kPi);         // Bottom left.

  // Clip it to x <= clip_x (Sutherland-Hodgman against one edge). The
  // outline is convex, so the result is too.
  float clip_x = min.x + fill_w;
  ImVector<ImVec2> clipped;
  for (int i = 0; i < outline.Size; ++i) {
    ImVec2 a = outline[i];
    ImVec2 b = outline[(i + 1) % outline.Size];
    bool a_in = a.x <= clip_x;
    bool b_in = b.x <= clip_x;
    if (a_in)
      clipped.push_back(a);
    if (a_in != b_in) {
      float t = (clip_x - a.x) / (b.x - a.x);
      clipped.push_back(ImVec2(clip_x, a.y + (b.y - a.y) * t));
    }
  }
  if (clipped.Size >= 3)
    dl->AddConvexPolyFilled(clipped.Data, clipped.Size, color);
}

namespace {

// The text of an InputText, edited by the helpers below.
class InputBuffer {
 public:
  virtual ~InputBuffer() = default;
  virtual const char* data() const = 0;
  virtual size_t size() const = 0;
  // Replaces |len| bytes at |pos| with |text|. Fails, changing nothing, if the
  // result doesn't fit.
  virtual bool Replace(size_t pos, size_t len, std::string_view text) = 0;
};

// A zero-terminated buffer of |capacity| bytes.
class FixedInputBuffer final : public InputBuffer {
 public:
  FixedInputBuffer(char* buf, size_t capacity)
      : buf_(buf), capacity_(capacity) {}

  const char* data() const final { return buf_; }
  size_t size() const final { return strlen(buf_); }
  bool Replace(size_t pos, size_t len, std::string_view text) final {
    size_t old_size = size();
    if (old_size - len + text.size() >= capacity_)
      return false;
    memmove(buf_ + pos + text.size(), buf_ + pos + len,
            old_size - pos - len + 1);
    memcpy(buf_ + pos, text.data(), text.size());
    return true;
  }

 private:
  char* buf_;
  size_t capacity_;
};

class StringInputBuffer final : public InputBuffer {
 public:
  explicit StringInputBuffer(std::string& str) : str_(str) {}

  const char* data() const final { return str_.c_str(); }
  size_t size() const final { return str_.size(); }
  bool Replace(size_t pos, size_t len, std::string_view text) final {
    str_.replace(pos, len, text);
    return true;
  }

 private:
  std::string& str_;
};

int StringResizeCallback(ImGuiInputTextCallbackData* data) {
  if (data->EventFlag == ImGuiInputTextFlags_CallbackResize) {
    auto* str = static_cast<std::string*>(data->UserData);
    str->resize(data->BufTextLen);
    data->Buf = str->data();
  }
  return 0;
}

void InputTextPrimaryPaste(InputBuffer& buf) {
  if (!ImGui::IsItemHovered() ||
      !ImGui::IsMouseClicked(ImGuiMouseButton_Middle))
    return;
  auto* platform =
      static_cast<eng::Platform*>(ImGui::GetIO().BackendPlatformUserData);
  if (!platform)
    return;
  const char* ps_text = platform->GetPrimarySelection();
  if (!ps_text || !ps_text[0])
    return;
  size_t buf_len = buf.size();
  auto* state = ImGui::GetInputTextState(ImGui::GetItemID());
  if (state) {
    size_t cursor = std::min(
        static_cast<size_t>(std::max(state->GetCursorPos(), 0)), buf_len);
    if (buf.Replace(cursor, 0, ps_text))
      state->ReloadUserBufAndMoveToEnd();
  } else {
    // Not active: overwrite buffer.
    buf.Replace(0, buf_len, ps_text);
  }
}

void InputTextContextMenu(InputBuffer& buf, bool secret) {
  ImGuiID id = ImGui::GetItemID();
  // No item: the input was not submitted this frame, e.g. because it is
  // clipped out while its window is dragged off screen. There is nothing to
  // attach a menu to, and the id collides with the "no pending action"
  // sentinel below: matched as one, it would queue a focus request every
  // other frame, which swallows the clicks of those frames (a window cannot
  // be dragged by its title bar) and steals the focus from whichever window
  // the user is working in.
  if (id == 0)
    return;

  // Capture cursor and selection state on right-click before the popup steals
  // focus.
  static ImGuiID saved_id = 0;
  static int saved_cursor = -1;
  static int saved_sel_start = -1;
  static int saved_sel_end = -1;

  if (ImGui::IsItemHovered() && ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
    saved_id = id;
    saved_cursor = -1;
    saved_sel_start = -1;
    saved_sel_end = -1;
    if (auto* state = ImGui::GetInputTextState(id)) {
      saved_cursor = state->GetCursorPos();
      if (state->HasSelection()) {
        saved_sel_start =
            std::min(state->GetSelectionStart(), state->GetSelectionEnd());
        saved_sel_end =
            std::max(state->GetSelectionStart(), state->GetSelectionEnd());
      }
    }
  }

  // Deferred focus: re-focus the input on the first frame after the popup
  // closes, then perform the pending action on the second frame once active.
  enum class DeferredAction { kNone, kSelectAll, kCursorAt };
  static ImGuiID deferred_target = 0;
  static DeferredAction deferred_action = DeferredAction::kNone;
  static int deferred_cursor_pos = 0;
  static int deferred_step = 0;

  if (deferred_target == id) {
    if (deferred_step == 0) {
      ImGui::SetKeyboardFocusHere(-1);
      deferred_step = 1;
    } else {
      if (auto* state = ImGui::GetInputTextState(id)) {
        if (deferred_action == DeferredAction::kSelectAll) {
          state->SelectAll();
        } else if (deferred_action == DeferredAction::kCursorAt) {
          state->WantReloadUserBuf = true;
          state->ReloadSelectionStart = deferred_cursor_pos;
          state->ReloadSelectionEnd = deferred_cursor_pos;
        }
        state->CursorAnimReset();
      }
      deferred_target = 0;
      deferred_action = DeferredAction::kNone;
      deferred_step = 0;
    }
  }

  InputTextPrimaryPaste(buf);

  if (ImGui::BeginPopupContextItem()) {
    if (ImGui::IsKeyPressed(ImGuiKey_Escape)) {
      ImGui::SetKeyOwner(ImGuiKey_Escape, ImGui::GetID("##ctx_menu_esc"),
                         ImGuiInputFlags_LockThisFrame);
      ImGui::CloseCurrentPopup();
    }

    size_t buf_len = buf.size();
    bool has_text = buf_len > 0;
    bool has_sel = saved_id == id && saved_sel_start >= 0;
    // The selection, clamped to the text.
    size_t sel_start = 0;
    size_t sel_end = 0;
    if (has_sel) {
      sel_end = std::min(static_cast<size_t>(saved_sel_end), buf_len);
      sel_start = std::min(static_cast<size_t>(saved_sel_start), sel_end);
    }

    if (ImGui::MenuItem("Select all", nullptr, false, has_text)) {
      deferred_target = id;
      deferred_action = DeferredAction::kSelectAll;
      deferred_step = 0;
    }
    if (ImGui::MenuItem("Copy", nullptr, false, has_text && !secret)) {
      if (has_sel) {
        std::string s(buf.data() + sel_start, buf.data() + sel_end);
        ImGui::SetClipboardText(s.c_str());
      } else {
        ImGui::SetClipboardText(buf.data());
      }
    }
    if (ImGui::MenuItem("Cut", nullptr, false, has_text && !secret)) {
      int cut_cursor = 0;
      if (has_sel) {
        std::string s(buf.data() + sel_start, buf.data() + sel_end);
        ImGui::SetClipboardText(s.c_str());
        buf.Replace(sel_start, sel_end - sel_start, {});
        cut_cursor = static_cast<int>(sel_start);
      } else {
        ImGui::SetClipboardText(buf.data());
        buf.Replace(0, buf_len, {});
      }
      deferred_target = id;
      deferred_action = DeferredAction::kCursorAt;
      deferred_cursor_pos = cut_cursor;
      deferred_step = 0;
    }
    const char* clip = ImGui::GetClipboardText();
    bool has_clip = clip && clip[0];
    if (ImGui::MenuItem("Paste", nullptr, false, has_clip) && clip) {
      std::string_view text = clip;
      int paste_end = 0;
      if (has_sel) {
        if (buf.Replace(sel_start, sel_end - sel_start, text))
          paste_end = static_cast<int>(sel_start + text.size());
      } else {
        size_t cursor =
            saved_id == id && saved_cursor >= 0
                ? std::min(static_cast<size_t>(saved_cursor), buf_len)
                : buf_len;
        if (buf.Replace(cursor, 0, text))
          paste_end = static_cast<int>(cursor + text.size());
      }
      deferred_target = id;
      deferred_action = DeferredAction::kCursorAt;
      deferred_cursor_pos = paste_end;
      deferred_step = 0;
    }
    ImGui::EndPopup();
  }
}

}  // namespace

bool InputTextMultiline(const char* label,
                        std::string& str,
                        const ImVec2& size) {
  return ImGui::InputTextMultiline(label, str.data(), str.capacity() + 1, size,
                                   ImGuiInputTextFlags_CallbackResize,
                                   StringResizeCallback, &str);
}

void InputTextPrimaryPaste(char* buf, size_t buf_size) {
  FixedInputBuffer buffer(buf, buf_size);
  InputTextPrimaryPaste(buffer);
}

void InputTextContextMenu(char* buf, size_t buf_size, bool secret) {
  FixedInputBuffer buffer(buf, buf_size);
  InputTextContextMenu(buffer, secret);
}

void InputTextContextMenu(std::string& str) {
  StringInputBuffer buffer(str);
  InputTextContextMenu(buffer, false);
}

void GetRowExtent(float& min_x, float& max_x) {
  const ImGuiStyle& style = ImGui::GetStyle();
  ImGuiWindow* win = ImGui::GetCurrentWindowRead();
  float inset = std::max(
      0.0f, win->WindowPadding.x - IM_TRUNC(style.ItemSpacing.x * 0.5f));
  min_x = win->InnerRect.Min.x + inset;
  max_x = std::max(min_x, win->InnerRect.Max.x - (win->ScrollbarY ? 0 : inset));
}
