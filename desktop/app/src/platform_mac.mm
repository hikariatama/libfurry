#include "platform.h"

#ifdef Q_OS_MACOS
#import <AppKit/AppKit.h>
#import <Foundation/Foundation.h>
#include <QGuiApplication>
#include <QHash>
#include <QPointer>
#include <QWidget>
#include <QWindow>
#include <cmath>
#include <malloc/malloc.h>
#include <pthread.h>
#include <vector>

namespace libfurry::Platform {

static bool nativeViews() {
  return QGuiApplication::platformName() == QLatin1String("cocoa");
}

struct MacChromeState {
  bool laying = false;
  bool reapplyScheduled = false;
  CGFloat buttonSpacing = 20.0;
  std::vector<id<NSObject>> observers;
};

static QHash<QWidget *, MacChromeState *> &chromeStates() {
  static QHash<QWidget *, MacChromeState *> states;
  return states;
}

void configureWindowChrome(QWidget *window) {
  if (!nativeViews() || !window) return;
  auto *view = (__bridge NSView *)reinterpret_cast<void *>(window->winId());
  NSWindow *native = view.window;
  if (!native) return;
  native.titleVisibility = NSWindowTitleHidden;
  native.titlebarAppearsTransparent = YES;
  native.styleMask |= NSWindowStyleMaskFullSizeContentView;
  native.movableByWindowBackground = NO;
  if (windowControlsSpec().side != WindowControlsSide::None) {
    for (NSWindowButton btn : {NSWindowCloseButton, NSWindowMiniaturizeButton, NSWindowZoomButton}) {
      if (NSButton *b = [native standardWindowButton:btn]) b.hidden = YES;
    }
    return;
  }

  auto *state = chromeStates().value(window, nullptr);
  if (!state) {
    state = new MacChromeState();
    chromeStates().insert(window, state);
    QObject::connect(window, &QObject::destroyed, [window]() {
      if (auto *st = chromeStates().take(window)) {
        NSNotificationCenter *center = NSNotificationCenter.defaultCenter;
        for (id<NSObject> tok : st->observers) [center removeObserver:tok];
        delete st;
      }
    });
  }
  NSNotificationCenter *center = NSNotificationCenter.defaultCenter;
  for (id<NSObject> tok : state->observers) [center removeObserver:tok];
  state->observers.clear();
  layoutWindowControls(window);

  // AppKit puts the buttons back on key, screen, backing-scale and title bar changes.
  NSButton *close = [native standardWindowButton:NSWindowCloseButton];
  if (close) close.postsFrameChangedNotifications = YES;
  QPointer<QWidget> guard(window);
  auto scheduleReapply = ^{
    if (!guard) return;
    auto *st = chromeStates().value(guard.data(), nullptr);
    if (!st || st->laying || st->reapplyScheduled) return;
    st->reapplyScheduled = true;
    dispatch_async(dispatch_get_main_queue(), ^{
      if (!guard) return;
      auto *st2 = chromeStates().value(guard.data(), nullptr);
      if (!st2) return;
      st2->reapplyScheduled = false;
      layoutWindowControls(guard);
    });
  };
  auto reapply = ^(NSNotification *) {
    if (![NSThread isMainThread]) {
      dispatch_async(dispatch_get_main_queue(), scheduleReapply);
      return;
    }
    scheduleReapply();
  };
  if (close) {
    state->observers.push_back(
        [center addObserverForName:NSViewFrameDidChangeNotification object:close queue:nil usingBlock:reapply]);
  }
  for (NSNotificationName name in @[ NSWindowDidBecomeKeyNotification, NSWindowDidResignKeyNotification,
                                     NSWindowDidBecomeMainNotification, NSWindowDidResignMainNotification,
                                     NSWindowDidExitFullScreenNotification, NSWindowDidDeminiaturizeNotification,
                                     NSWindowDidChangeScreenNotification, NSWindowDidChangeBackingPropertiesNotification ]) {
    state->observers.push_back(
        [center addObserverForName:name object:native queue:nil usingBlock:reapply]);
  }
}

void layoutWindowControls(QWidget *window) {
  if (!nativeViews() || !window || windowControlsSpec().side != WindowControlsSide::None) return;
  auto *view = (__bridge NSView *)reinterpret_cast<void *>(window->winId());
  NSWindow *native = view.window;
  if (!native) return;
  const bool fullScreen = (native.styleMask & NSWindowStyleMaskFullScreen) != 0;
  if (fullScreen) return;
  NSButton *close = [native standardWindowButton:NSWindowCloseButton];
  NSButton *mini = [native standardWindowButton:NSWindowMiniaturizeButton];
  NSButton *zoom = [native standardWindowButton:NSWindowZoomButton];
  NSView *container = close.superview.superview;
  if (!close || !mini || !zoom || !container || !container.superview || container == native.contentView ||
      container.window != native) {
    return;
  }

  auto *state = chromeStates().value(window, nullptr);
  if (state && state->laying) return;
  if (state) state->laying = true;

  // Electron's trafficLightPosition {x: 15, y: 15}: centred in the 34px topbar pill that starts at y = 5.
  constexpr CGFloat left = 15, top = 15;
  const CGFloat height = close.frame.size.height + 2 * top;
  NSRect frame = container.frame;
  frame.size.height = height;
  frame.origin.y = container.superview.isFlipped ? 0.0 : (container.superview.bounds.size.height - height);
  container.frame = frame;
  [container layoutSubtreeIfNeeded];

  const CGFloat measured = mini.frame.origin.x - close.frame.origin.x;
  CGFloat spacing = (state && state->buttonSpacing > 4.0) ? state->buttonSpacing : 20.0;
  if (measured > 4.0 && measured < 60.0) {
    spacing = measured;
    if (state) state->buttonSpacing = spacing;
  }
  CGFloat x = left;
  const CGFloat superH = close.superview ? close.superview.frame.size.height : height;
  const CGFloat btnY = std::floor(std::max<CGFloat>(0.0, (superH - close.frame.size.height) / 2.0));
  for (NSButton *button in @[ close, mini, zoom ]) {
    [button setFrameOrigin:NSMakePoint(x, btnY)];
    x += spacing;
  }
  if (state) state->laying = false;
}

void startWindowDrag(QWidget *window) {
  if (!nativeViews() || !window) return;
  auto *view = (__bridge NSView *)reinterpret_cast<void *>(window->winId());
  NSWindow *native = view.window;
  NSEvent *ev = NSApp.currentEvent;
  if (!native || (native.styleMask & NSWindowStyleMaskFullScreen) || !ev || ev.type != NSEventTypeLeftMouseDown) return;
  [native performWindowDragWithEvent:ev];
}

void titleBarDoubleClick(QWidget *window) {
  if (!nativeViews() || !window) return;
  auto *view = (__bridge NSView *)reinterpret_cast<void *>(window->winId());
  NSWindow *native = view.window;
  if (!native || (native.styleMask & NSWindowStyleMaskFullScreen)) return;
  NSUserDefaults *defaults = NSUserDefaults.standardUserDefaults;
  NSString *action = [defaults stringForKey:@"AppleActionOnDoubleClick"];
  if ([action isEqualToString:@"None"]) return;
  if ([action isEqualToString:@"Minimize"] || (!action && [defaults boolForKey:@"AppleMiniaturizeOnDoubleClick"]))
    [native performMiniaturize:nil];
  else
    [native performZoom:nil];
}

WindowControlsSpec windowControlsSpec() {
  static const WindowControlsSpec cached = []() -> WindowControlsSpec {
    const QString env = qEnvironmentVariable("LIBFURRY_WINDOW_CONTROLS").trimmed();
    if (!env.isEmpty()) return parseWindowControlsOverride(env);
    return {};
  }();
  return cached;
}

bool isMacTrafficLightInsetNeeded() {
  return nativeViews() && windowControlsSpec().side == WindowControlsSide::None;
}

static bool gThemeCacheValid = false;
static bool gCachedLightTheme = false;
static bool gMotionCacheValid = false;
static bool gCachedReduceMotion = false;
static bool gDisplayObserversInstalled = false;

static void installDisplayObserversOnce() {
  if (gDisplayObserversInstalled || !nativeViews()) return;
  gDisplayObserversInstalled = true;
  [[NSDistributedNotificationCenter defaultCenter]
      addObserverForName:@"AppleInterfaceThemeChangedNotification"
                  object:nil
                   queue:[NSOperationQueue mainQueue]
              usingBlock:^(NSNotification *) {
                gThemeCacheValid = false;
              }];
  [[[NSWorkspace sharedWorkspace] notificationCenter]
      addObserverForName:NSWorkspaceAccessibilityDisplayOptionsDidChangeNotification
                  object:nil
                   queue:[NSOperationQueue mainQueue]
              usingBlock:^(NSNotification *) {
                gMotionCacheValid = false;
              }];
}

void invalidateCachedDisplayPrefs() {
  gThemeCacheValid = false;
  gMotionCacheValid = false;
}

bool systemPrefersLightTheme() {
  if (!gThemeCacheValid) {
    installDisplayObserversOnce();
    @autoreleasepool {
      NSAppearance *appearance = NSApp.effectiveAppearance;
      NSAppearanceName best = [appearance bestMatchFromAppearancesWithNames:@[ NSAppearanceNameAqua, NSAppearanceNameDarkAqua ]];
      gCachedLightTheme = [best isEqualToString:NSAppearanceNameAqua];
    }
    gThemeCacheValid = true;
  }
  return gCachedLightTheme;
}

bool reduceMotionEnabled() {
  static const bool envReduce = qEnvironmentVariableIntValue("LIBFURRY_REDUCE_MOTION") != 0;
  if (envReduce) return true;
  if (!gMotionCacheValid) {
    installDisplayObserversOnce();
    gCachedReduceMotion = NSWorkspace.sharedWorkspace.accessibilityDisplayShouldReduceMotion;
    gMotionCacheValid = true;
  }
  return gCachedReduceMotion;
}

void lowerWorkerThreadPriority() {
  pthread_set_qos_class_self_np(QOS_CLASS_USER_INITIATED, 0);
}

void releaseFreeMemory() {
  malloc_zone_pressure_relief(nullptr, 0);
}

}  // namespace libfurry::Platform
#endif
