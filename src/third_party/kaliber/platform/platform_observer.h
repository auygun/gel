#ifndef ENGINE_PLATFORM_PLATFORM_OBSERVER_H
#define ENGINE_PLATFORM_PLATFORM_OBSERVER_H

namespace eng {

class InputEvent;

class PlatformObserver {
 public:
  virtual ~PlatformObserver() = default;

  virtual void OnWindowCreated() = 0;
  // The window's close was requested, e.g. by its close button. The observer
  // decides whether to go through with it, by calling Platform::Exit(), or to
  // keep the window open, e.g. to confirm first while a task is in progress.
  // Not calling Exit() leaves the window open.
  virtual void OnWindowCloseRequested() = 0;
  virtual void OnFramebufferResized(int width, int height) = 0;
  // The window needs a frame drawn while Platform::Update() is still waiting
  // on the window system, as in the loop Windows runs while the user resizes
  // the window by its frame. The observer draws one from here.
  virtual void OnRedrawNeeded() = 0;
  virtual void LostFocus() = 0;
  virtual void GainedFocus() = 0;
};

}  // namespace eng

#endif  // ENGINE_PLATFORM_PLATFORM_OBSERVER_H
