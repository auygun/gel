// Copyright (C) 2026 Opera Norway AS. All rights reserved.
//
// This file is an original work developed by Opera.

#include "gel/gel.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <utility>

#include "base/command_line.h"
#include "gel/askpass.h"
#include "gel/commands/busy_tracker.h"
#include "gel/dejavu_sans_mono.h"
#include "icon_data.h"
#include "third_party/glfw/glfw/include/GLFW/glfw3.h"
#include "third_party/imgui/imgui/imgui.h"
#include "third_party/imgui/imgui/imgui_internal.h"
#include "third_party/kaliber/base/log.h"
#include "third_party/kaliber/base/task_runner.h"
#include "third_party/kaliber/base/thread_pool.h"
#include "third_party/kaliber/base/timer.h"
#include "third_party/stb/stb_image.h"

using namespace base;
using namespace eng;

namespace eng {

extern void KaliberMain(Platform* platform) {
  // Started by git or ssh to ask the user for a password: hand the question to
  // the gel that ran the command, without opening a window.
  if (auto exit_code = AskpassServer::RunHelperIfRequested(
          platform->GetMainArgC(), platform->GetMainArgV())) {
    std::fflush(nullptr);
    std::_Exit(*exit_code);
  }

  // git log short options that take a value. The second list takes an
  // optional value that has to be attached (e.g. -U5). The third lists long
  // options that take a value as the next argument too (e.g. --grep x), so
  // that it isn't taken for a revision.
  const CommandLine command_line(
      platform->GetMainArgC(), platform->GetMainArgV(),
      {'n', 'S', 'G', 'O', 'I', 'L'}, {'M', 'C', 'B', 'U', 'X', 'l'},
      {"grep", "author", "committer", "since", "after", "until", "before",
       "max-count", "skip", "min-parents", "max-parents", "exclude", "glob",
       "date"});
  TaskRunner::CreateThreadLocalTaskRunner();
  // The main loop sleeps while idle. A task posted to it from another thread,
  // such as a thread pool reply, wakes it to run the task.
  TaskRunner::GetThreadLocalTaskRunner()->SetOnTaskPostedCallback(
      [platform] { platform->WakeEventLoop(); });
  ThreadPool thread_pool;
  // Auxiliary pool for deferred destruction and one-off background queries
  // (e.g. git --version). Git command workers use their own dedicated threads.
  // 3 threads is enough since these tasks are short-lived and rarely
  // concurrent.
  thread_pool.Initialize(3);

  auto gel = std::make_unique<Gel>(platform);
#ifdef NDEBUG
  // Release builds skip the graceful shutdown. Tearing down the git workers
  // and their data can take a long time on huge repos, and the OS reclaims
  // everything anyway. Settings have already been saved by Gel::Run().
  // Keep the returned renderer alive so nothing gets torn down before exit.
  [[maybe_unused]] auto result = gel->Run(command_line);
  std::fflush(nullptr);
  std::_Exit(0);
#else
  auto [renderer, imgui_backend] = gel->Run(command_line);
  thread_pool.CancelTasks();
  platform->SetObserver(nullptr);
  thread_pool.PostTask(HERE, [gel = std::shared_ptr<Gel>(std::move(gel))] {});

  if (renderer && imgui_backend) {
    // Keep the window responsive while the thread pool drains. Draw an
    // animated spinner so the user sees that shutdown is in progress.
    DeltaTimer shutdown_timer;
    float elapsed = 0;
    while (thread_pool.GetPendingTaskCount() > 0) {
      platform->Update(0);
      float dt = shutdown_timer.Delta();
      elapsed += dt;
      imgui_backend->ProcessInput(platform);
      imgui_backend->NewFrame(dt);

      const ImGuiViewport* viewport = ImGui::GetMainViewport();
      ImGui::SetNextWindowPos(viewport->WorkPos);
      ImGui::SetNextWindowSize(viewport->WorkSize);
      ImGui::Begin("##shutdown", nullptr,
                   ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                       ImGuiWindowFlags_NoSavedSettings |
                       ImGuiWindowFlags_NoBackground);

      ImVec2 center(viewport->WorkPos.x + viewport->WorkSize.x * 0.5f,
                    viewport->WorkPos.y + viewport->WorkSize.y * 0.5f);
      float radius = 16.0f;
      int num_segments = 12;
      float speed = 8.0f;
      ImDrawList* draw_list = ImGui::GetWindowDrawList();
      for (int i = 0; i < num_segments; ++i) {
        float angle =
            elapsed * speed + (float)i / (float)num_segments * 2.0f * IM_PI;
        float alpha = (float)(i + 1) / (float)num_segments;
        ImU32 color = ImGui::GetColorU32(ImGuiCol_Text, alpha);
        float dot_radius = 2.5f;
        ImVec2 pos(center.x + radius * std::cos(angle),
                   center.y + radius * std::sin(angle));
        draw_list->AddCircleFilled(pos, dot_radius, color);
      }

      ImGui::SetCursorPos(ImVec2(center.x - 50.0f, center.y + radius + 32.0f));
      ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(8.0f, 4.0f));
      if (ImGui::Button("Exit now", ImVec2(100, 0))) {
        _Exit(0);
      }
      ImGui::PopStyleVar();

      ImGui::End();

      renderer->PrepareForDrawing();
      imgui_backend->Draw();
      renderer->Present();
    }
  }

  // Always wait for all posted tasks to complete before the thread pool
  // is destroyed, even when we have nothing to render.
  while (thread_pool.GetPendingTaskCount() > 0)
    platform->Update(0);
#endif
}

}  // namespace eng

Gel::Gel(Platform* platform)
    : platform_(platform),
      main_window_(
          *this,
          *platform,
          settings_,
          [this](bool b) { OnBusyChanged(b); },
          [this] { keep_drawing_ = true; }) {}

Gel::~Gel() = default;

bool Gel::IsDarkMode() const {
  if (settings_.style == Style::kSystem)
    return platform_->IsDarkMode();
  return !IsLightStyle(settings_.style);
}

bool Gel::CreateRenderer(RendererType type) {
  if (renderer_ && renderer_->IsInitialzed() &&
      renderer_->GetRendererType() == type)
    return true;

  auto try_init = [this](RendererType t) {
    renderer_.reset();
    platform_->CreateMainWindow(t == RendererType::kOpenGL,
                                settings_.window_width,
                                settings_.window_height);
    if (!IsDarkMode())
      platform_->SetWindowBackgroundColor(0.87f, 0.87f, 0.87f);
    int icon_w, icon_h;
    unsigned char* icon_pixels = stbi_load_from_memory(
        kIconData, sizeof(kIconData), &icon_w, &icon_h, nullptr, 4);
    if (icon_pixels) {
      platform_->SetWindowIcon(icon_w, icon_h, icon_pixels);
      stbi_image_free(icon_pixels);
    }
    if (settings_.window_x != -1)
      platform_->SetWindowPosition(settings_.window_x, settings_.window_y);
    if (settings_.window_maximized)
      platform_->SetMaximized(true);
    renderer_ = Renderer::Create(t);
    if (settings_.vulkan_device[0] != '\0')
      renderer_->SetPreferredGpu(settings_.vulkan_device);
    bool success = renderer_->Initialize(platform_);
    if (success)
      platform_->ShowWindow();
    return success;
  };

  if (try_init(type)) {
    if (settings_.renderer_type != type) {
      settings_.renderer_type = type;
      settings_.Save();
    }
    return true;
  }

#if defined(OS_APPLE)
  // OpenGL is not supported on macOS.
  return false;
#else
  auto fallback = type == RendererType::kVulkan ? RendererType::kOpenGL
                                                : RendererType::kVulkan;

  DLOG(0) << renderer_->GetDebugName()
          << " initialization failed, falling back to "
          << (fallback == RendererType::kOpenGL ? "OpenGL" : "Vulkan") << ".";

  if (try_init(fallback)) {
    if (settings_.renderer_type != fallback) {
      settings_.renderer_type = fallback;
      settings_.Save();
    }
    return true;
  }

  return false;
#endif
}

void Gel::EndFrame() {
  for (Renderer::ResourceId texture : removed_textures_)
    renderer_->DestroyTexture(texture);
  removed_textures_.clear();
  uploaded_pixels_ = std::exchange(uploading_pixels_, {});
}

GraphicsDelegate::ImageId Gel::CreateImage(int width,
                                           int height,
                                           std::vector<uint8_t> rgba) {
  DCHECK(rgba.size() == static_cast<size_t>(width) * height * 4);
  // Once the main loop has ended there is no renderer to draw with.
  if (!renderer_)
    return kNoImage;
  ImageId id = next_image_id_++;
  Renderer::ResourceId texture = renderer_->CreateTexture();
  renderer_->UpdateTexture(texture, width, height, ImageFormat::kRGBA32,
                           rgba.size(), rgba.data());
  images_[id] = texture;
  // Uploaded on the renderer's thread, which can still be reading them after
  // this frame is done.
  uploading_pixels_.push_back(std::move(rgba));
  return id;
}

void Gel::DestroyImage(ImageId id) {
  auto it = images_.find(id);
  if (it == images_.end())
    return;
  // Once the main loop has ended there is no renderer to destroy the texture
  // with, nor a frame to present: the renderer frees what is left.
  if (renderer_)
    removed_textures_.push_back(it->second);
  images_.erase(it);
}

bool Gel::DrawImage(ImageId id, const ImVec2& min, const ImVec2& max) {
  auto it = images_.find(id);
  if (it == images_.end())
    return false;
  ImGui::GetWindowDrawList()->AddImage((ImTextureID)(intptr_t)it->second, min,
                                       max);
  return true;
}

RendererType Gel::GetRendererType() const {
  return renderer_->GetRendererType();
}

std::vector<std::string> Gel::GetAvailableGpus() const {
  return renderer_->GetAvailableGpus();
}

int Gel::GetSelectedGpuIndex() const {
  return renderer_->GetSelectedGpuIndex();
}

void Gel::SetBackgroundColor(const ImVec4& color) {
  renderer_->SetClearColor({color.x, color.y, color.z, color.w});
}

std::pair<std::unique_ptr<Renderer>, std::unique_ptr<ImguiBackend>> Gel::Run(
    const CommandLine& command_line) {
  platform_->SetObserver(this);

  settings_.Load();

#if defined(OS_LINUX)
  switch (settings_.display_backend) {
    case DisplayBackend::kWayland:
      platform_->SetDisplayBackendHint(GLFW_PLATFORM_WAYLAND);
      break;
    case DisplayBackend::kX11:
      platform_->SetDisplayBackendHint(GLFW_PLATFORM_X11);
      break;
    default:
      break;
  }
#endif

  if (!CreateRenderer(settings_.renderer_type)) {
    LOG(0) << "Failed to create renderer";
    return {};
  }

  renderer_->SetClearColor(IsDarkMode()
                               ? base::Vector4f{0, 0, 0, 1}
                               : base::Vector4f{0.87f, 0.87f, 0.87f, 1});

  settings_.SanitizeLayoutValues(platform_->GetWindowWidth(),
                                 platform_->GetWindowHeight());

  imgui_backend_ = std::make_unique<ImguiBackend>();
  // Used when no font is configured, or when the configured one fails to load.
  imgui_backend_->SetDefaultFont(DejaVuSansMono_compressed_data,
                                 DejaVuSansMono_compressed_size);
  imgui_backend_->Initialize(platform_, std::string(settings_.font_path),
                             settings_.font_face_index);
  imgui_backend_->CreateRenderResources(renderer_.get());
  imgui_backend_->SetGeometryChangedCallback([this] { keep_drawing_ = true; });

  // The main loop sleeps while idle, and keeps drawing while git commands
  // run. Wake it when one starts or ends, so it notices.
  BusyTracker::Get().SetOnChanged(
      [platform = platform_] { platform->WakeEventLoop(); });
  // Questions from git or ssh arrive on the askpass server's thread.
  AskpassServer::Get().SetOnRequest(
      [platform = platform_] { platform->WakeEventLoop(); });

  main_window_.Initialize(command_line);

  timer_ = DeltaTimer();

  // Main loop: process OS events, run one ImGui frame, present.
  // When all workers are idle, pass a long timeout so the platform can sleep
  // until the next user input or wake from another thread. Render at least 2
  // frames per event so ImGui can process deferred state changes (e.g. popups
  // opening on the frame after the click).
  int redraw_frames = 1;
  in_main_loop_ = true;
  for (;;) {
    // When a text input cursor is blinking, use a short timeout so the
    // cursor animation stays visible instead of freezing when idle.
    constexpr double kCursorBlinkTimeout = 0.4;
    double wait = redraw_frames > 0
                      ? 0
                      : (cursor_blinking_ ? kCursorBlinkTimeout
                                          : std::numeric_limits<double>::max());
    platform_->Update(wait);
    if (platform_->should_exit())
      break;

    if (pending_renderer_) {
      settings_.window_maximized = platform_->IsMaximized();
      platform_->GetWindowPosition(settings_.window_x, settings_.window_y);
      if (!settings_.window_maximized) {
        settings_.window_width = platform_->GetWindowWidth();
        settings_.window_height = platform_->GetWindowHeight();
      }
      renderer_.reset();
      CHECK(CreateRenderer(*pending_renderer_)) << "Failed to create renderer";
      {
        auto& bg = ImGui::GetStyle().Colors[ImGuiCol_WindowBg];
        renderer_->SetClearColor({bg.x, bg.y, bg.z, bg.w});
      }
      imgui_backend_->CreateRenderResources(renderer_.get());
      // The textures went with the old renderer, along with its uploads. The
      // UI finds its images gone when it draws them and loads them again.
      images_.clear();
      removed_textures_.clear();
      uploading_pixels_.clear();
      uploaded_pixels_.clear();
      pending_renderer_.reset();
      continue;
    }

    // Decide whether to draw. Active animations, background tasks, user
    // input, a blinking cursor, or a pending tooltip delay all require
    // continuous redrawing. We render at least 2 frames per event so
    // ImGui can process deferred state changes (e.g. popups opening on
    // the frame after the click).
    ImGuiContext& g = *ImGui::GetCurrentContext();
    bool tooltip_delay_active =
        g.HoverItemDelayIdPreviousFrame != 0 &&
        (g.HoverItemDelayTimer < g.Style.HoverDelayNormal ||
         g.HoverItemUnlockedStationaryId != g.HoverItemDelayIdPreviousFrame);
    // Always taken, not short-circuited away: WakeEventLoop() posts no wake
    // while the flag is set, so sleeping with it set would miss the next one.
    bool new_event = platform_->NewEventReceived();
    if (new_event || std::exchange(keep_drawing_, false) ||
        mouse_busy_tasks_.load(std::memory_order_relaxed) > 0 ||
        BusyTracker::Get().busy() || platform_->IsAnyMouseButtonDown() ||
        platform_->IsAnyKeyDown() || cursor_blinking_ || tooltip_delay_active) {
      redraw_frames = 3;
    }
    if (redraw_frames <= 0)
      continue;
    --redraw_frames;

    DrawFrame(/*process_input=*/true);
  }
  in_main_loop_ = false;

  // Cancels the questions not answered, and removes the server's socket.
  AskpassServer::Get().Stop();

  // Save window geometry and panel layout before exiting.
  settings_.window_maximized = platform_->IsMaximized();
  platform_->GetWindowPosition(settings_.window_x, settings_.window_y);
  if (!settings_.window_maximized) {
    settings_.window_width = platform_->GetWindowWidth();
    settings_.window_height = platform_->GetWindowHeight();
  }

  settings_.Save();

  // Clear the callback before handing imgui_backend_ to the caller, since the
  // callback captures |this| and the caller may outlive this Gel instance.
  imgui_backend_->SetGeometryChangedCallback(nullptr);

  // The last frame is presented: destroy what it removed. With |renderer_|
  // handed to the caller, images removed from here on, as MainWindow goes,
  // are only dropped, and the renderer frees the textures left. The pixels
  // of the last uploads are kept until this object goes.
  EndFrame();
  return {std::move(renderer_), std::move(imgui_backend_)};
}

void Gel::DrawFrame(bool process_input) {
  in_frame_ = true;

  // Rebuild the font atlas between frames (before NewFrame) so the atlas
  // is valid for the entire frame.
  if (pending_font_) {
    imgui_backend_->RebuildFont(pending_font_->path, pending_font_->face_index);
    pending_font_.reset();
  }

  float frame_delta = timer_.Delta();
  // Input taken from inside Platform::Update() is left for the main loop,
  // which goes on to take it once Update() returns.
  if (process_input)
    imgui_backend_->ProcessInput(platform_);

  // Enable keyboard nav while the settings modal is open so Tab/Shift+Tab
  // cycles through all widgets (combos, sliders, etc.), not just text inputs.
  auto& config_flags = ImGui::GetIO().ConfigFlags;
  if (main_window_.IsSettingsModalOpen() ||
      main_window_.IsDirectoryBrowserOpen())
    config_flags |= ImGuiConfigFlags_NavEnableKeyboard;
  else
    config_flags &= ~ImGuiConfigFlags_NavEnableKeyboard;

  imgui_backend_->NewFrame(frame_delta);

  // Confine the cursor to the content area while ImGui is capturing the mouse
  // with a button held (e.g. scrollbar drag).  This prevents the cursor from
  // reaching window decorations where GLFW/WM would consume the button
  // release and leave ImGui's capture state stuck. Not needed when the
  // window draws its own title bar, which can start any time (Wayland), so
  // the capture is released then.
  platform_->SetCursorCaptured(
      !main_window_.using_csd() && ImGui::GetIO().WantCaptureMouse &&
      (platform_->IsMouseButtonDown(MouseButton::Left) ||
       platform_->IsMouseButtonDown(MouseButton::Right) ||
       platform_->IsMouseButtonDown(MouseButton::Middle)));

  TaskRunner::GetThreadLocalTaskRunner()->RunTasks<Consumer::Single>();

  auto ur = main_window_.Update(
      frame_delta, mouse_busy_tasks_.load(std::memory_order_relaxed));
  if (ur.pending_renderer)
    pending_renderer_ = ur.pending_renderer;
  if (ur.pending_font)
    pending_font_ = ur.pending_font;

  cursor_blinking_ =
      main_window_.IsWindowFocused() && ImGui::GetIO().WantTextInput;

  renderer_->PrepareForDrawing();
  imgui_backend_->Draw();
  renderer_->Present();
  EndFrame();
  in_frame_ = false;
}

void Gel::OnBusyChanged(bool busy) {
  if (busy)
    mouse_busy_tasks_.fetch_add(1, std::memory_order_relaxed);
  else
    mouse_busy_tasks_.fetch_sub(1, std::memory_order_relaxed);
  // Called from worker threads too, while the main loop may be asleep.
  platform_->WakeEventLoop();
}

void Gel::OnWindowCreated() {
  if (renderer_)
    renderer_->Initialize(platform_);
}

void Gel::OnWindowCloseRequested() {
  main_window_.RequestExit();
}

void Gel::OnFramebufferResized(int width, int height) {
  main_window_.SetCSDInteractive(false);
  if (renderer_ && (width != renderer_->GetFramebufferWidth() ||
                    height != renderer_->GetFramebufferHeight())) {
    renderer_->OnFramebufferResized(width, height);
  }
}

void Gel::OnRedrawNeeded() {
  // Only between the main loop's frames: not before the loop has set up what a
  // frame draws, nor from inside a frame, should it run a loop of its own that
  // asks for the window to be painted (a native dialog).
  if (!in_main_loop_ || in_frame_)
    return;
  DrawFrame(/*process_input=*/false);
}

void Gel::LostFocus() {
  main_window_.OnLostFocus();
}

void Gel::GainedFocus() {
  main_window_.OnGainedFocus();
  // Reset the delta timer so the first frame after regaining focus doesn't
  // get a large delta from the time spent unfocused.
  timer_ = DeltaTimer();
}
