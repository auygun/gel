#ifndef ENGINE_PLATFORM_PLATFORM_OBSERVER_H
#define ENGINE_PLATFORM_PLATFORM_OBSERVER_H

namespace eng {

class InputEvent;

class PlatformObserver {
 public:
  virtual ~PlatformObserver() = default;

  virtual void OnWindowCreated() = 0;
  virtual void OnWindowDestroyed() = 0;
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
