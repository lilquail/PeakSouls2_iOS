# PeakSouls iOS — Landscape Gameplay, Display Scaling & Liquid Glass UI Specification

> Historical design notes. These reflect an earlier development build. See the [README](../README.md) for current behavior and build instructions.

Technical research and implementation blueprint for:
1. Running *Dark Souls II: Scholar of the First Sin* in **horizontal (landscape) fullscreen** with ergonomic touch/controller UX and optional resolution scaling.
2. Migrating PeakSouls's native iOS shell (`src/ios/*`, cross-compiled on Windows without Xcode via `tools/build_ios.py`) to **iOS 26/27 Liquid Glass** and native UIKit navigation/sheet components.

All current-state references below are verified against [App.m](../src/ios/App.m), [Gamepad.m](../src/ios/Gamepad.m), [Launch.m](../src/ios/Launch.m), [StartupReport.m](../src/ios/StartupReport.m), [Platform.h](../src/ios/Platform.h), [MetalD3D11.m](../src/ios/MetalD3D11.m), [d3d11_runtime.c](../src/graphics/d3d11_runtime.c), [recomp_win32.c](../src/recomp/recomp_win32.c), and [build_ios.py](../tools/build_ios.py).

---

## 1. Current State Audit

| Area | Current Implementation | Why It Blocks Landscape / Native Liquid Glass |
|---|---|---|
| **Orientations** | [build_ios.py](../tools/build_ios.py#L145): `"UISupportedInterfaceOrientations": ["UIInterfaceOrientationPortrait"]` | iOS locks the entire app to portrait; rotating the iPhone never triggers landscape layout. |
| **Game Mode & Immersion** | Missing `LSSupportsGameMode`, `LSApplicationCategoryType`, status-bar hiding, home-indicator auto-hide, and edge-gesture deferral | iOS does not activate Game Mode (lower Bluetooth/audio latency, background throttling) and edge swipes can pull down Notification Center / Home bar mid-combat. |
| **Game Viewport** | [App.m](../src/ios/App.m#L139-L147): `16:9` fit in portrait (`width = min(w, h * 16/9)`), `drawableSize = 1280×720` | In portrait the game occupies ~30% of the screen; `MTKView` and D3D11 swap chain are hardcoded to `1280×720`. |
| **Landscape Touch Pad** | [Gamepad.m](../src/ios/Gamepad.m#L387-L420): opaque `alpha: 0.78` rectangles; right stick (`bottom - 100`) and face buttons (`shY + shH + 14 + 2*fs`) collide on ~402 pt iPhone landscape heights | Visually heavy over gameplay, overlapping right-side controls, and stays visible even when a Bluetooth/USB-C `GCController` is attached. |
| **Mach-O SDK Version** | [build_ios.py](../tools/build_ios.py#L480): `-platform_version ios 18.0 18.0` | **Critical:** Linking against SDK `18.0` forces iOS 26/27 into legacy iOS 18 compatibility mode — disabling Liquid Glass across alerts, sheets, keyboards, pickers, and buttons. |
| **UIKit Chrome** | Hand-framed `UIView`/`UIButton`/`UILabel` with flat colors; Options is a `UIAlertController`; Startup Report uses custom `Done`/`Copy`/`Share` buttons | No `UIGlassEffect`, `UIButtonConfiguration`, SF Symbols, `UINavigationController`, or `UISheetPresentationController`. |

---

## 2. Part 1 — Horizontal (Landscape) Gameplay & Display Architecture

### 2.1 `Info.plist` Updates (`tools/build_ios.py`)

Update `manifest()` in [tools/build_ios.py](../tools/build_ios.py#L130-L163):

```python
"UISupportedInterfaceOrientations": [
    "UIInterfaceOrientationPortrait",
    "UIInterfaceOrientationLandscapeLeft",
    "UIInterfaceOrientationLandscapeRight",
],
"LSApplicationCategoryType": "public.app-category.games",
"LSSupportsGameMode": True,
```

- **`LSSupportsGameMode`** (replaces deprecated `GCSupportsGameMode` from early iOS 18): signals iOS 18–27 to engage Game Mode automatically when Scholar renders, reducing background CPU contention and doubling Bluetooth controller / AirPods polling rates.
- Keeping **Portrait + LandscapeLeft + LandscapeRight** in `Info.plist` lets the launcher stay comfortable in portrait (or adapt to both) while gameplay auto-rotates to landscape.

### 2.2 Programmatic Orientation Locking (`UIWindowSceneGeometryPreferencesIOS`)

Since iOS 16, `UIDevice.orientation` KVC hacks are disabled. The official UIKit flow in `PSController` ([App.m](../src/ios/App.m)) is:

1. **Declare dynamic orientation mask** on `PSController`:
   ```objc
   enum {
       UIInterfaceOrientationMaskPortrait           = 1 << 1,
       UIInterfaceOrientationMaskLandscapeLeft      = 1 << 4,
       UIInterfaceOrientationMaskLandscapeRight     = 1 << 3,
       UIInterfaceOrientationMaskLandscape          = (1 << 3) | (1 << 4),
       UIInterfaceOrientationMaskAllButUpsideDown   = (1 << 1) | (1 << 3) | (1 << 4),
   };

   - (NSUInteger)supportedInterfaceOrientations {
       if (gameSurface && !preferPortraitGame) return UIInterfaceOrientationMaskLandscape;
       return UIInterfaceOrientationMaskAllButUpsideDown; // or Portrait for launcher
   }
   ```
2. **Request rotation when entering/exiting Scholar**:
   ```objc
   - (void)applyOrientationMask:(NSUInteger)mask {
       [self setNeedsUpdateOfSupportedInterfaceOrientations];
       UIWindowScene *scene = self.view.window.windowScene;
       if (!scene) return;
       Class prefCls = NSClassFromString(@"UIWindowSceneGeometryPreferencesIOS");
       if (!prefCls) return;
       id prefs = [[prefCls alloc] initWithInterfaceOrientations:mask];
       [scene requestGeometryUpdateWithPreferences:prefs errorHandler:^(NSError *err) {
           (void)err;
       }];
   }
   ```
   - Call `[self applyOrientationMask:UIInterfaceOrientationMaskLandscape]` in `prepareGameDisplay:` when Scholar starts.
   - Call `[self applyOrientationMask:UIInterfaceOrientationMaskPortrait]` (or allow free rotation) in `folderReady:` when Scholar exits.
   - Using `NSClassFromString(@"UIWindowSceneGeometryPreferencesIOS")` avoids needing a new strong `.tbd` symbol while staying 100% public ABI.

### 2.3 Fullscreen Immersion & System Gesture Deferral

Override three `UIViewController` properties on `PSController` and refresh them whenever `gameSurface` appears/disappears (`setNeedsStatusBarUpdateAppearanceUpdate`, `setNeedsUpdateOfHomeIndicatorAutoHidden`, `setNeedsUpdateOfScreenEdgesDeferringSystemGestures`):

```objc
- (BOOL)prefersStatusBarHidden {
    return gameSurface != nil;
}
- (BOOL)prefersHomeIndicatorAutoHidden {
    return gameSurface != nil;
}
- (NSUInteger)preferredScreenEdgesDeferringSystemGestures {
    // UIRectEdgeAll = 15: first swipe from top/bottom/sides stays inside the game.
    return gameSurface ? 15 : 0;
}
```

> **Note:** On iPhone 17 Pro in landscape, deferring all edges (`UIRectEdgeAll`) prevents accidental Home-bar exits when swiping the bottom thumbsticks and prevents Control Center / Notification Center pull-downs when hitting LB/LT/RB/RT near the top edge.

### 2.4 Aspect Ratio, Safe Area & Render Resolution

#### iPhone 17 Pro Landscape Geometry
- Logical bounds: **`874 × 402 pt`** (`2622 × 1206 px` @ 3×, aspect ratio **`2.174:1`** / `~19.5:9`).
- Safe area insets (landscape): `left/right ≈ 62 pt` (Dynamic Island side + symmetry), `bottom ≈ 21 pt` (home bar), `top = 0 pt`.
- A **`16:9`** game frame filling the full `402 pt` height is **`715 × 402 pt`** — centered horizontally, leaving **`~79.5 pt`** black wings on the left and right edges!
  - Notice how cleanly this works on modern iPhones: the Dynamic Island sits **completely inside the left/right wing**, never covering a single pixel of the 16:9 game frame, while thumbsticks and triggers get natural breathing room on the sides!

#### How `DarkSoulsII.exe` Handles Aspect Ratio
- **Verified PC behavior:** *Dark Souls II: Scholar of the First Sin* natively enforces **16:9** (`1.7778`) internally. Passing a `19.5:9` or `21:9` resolution (e.g., `1560×720`) to DXGI causes the game engine itself to render **pillarboxed 16:9** inside the wider swap chain unless the executable's aspect-ratio & HUD projection constants are patched (the mechanism behind PC's *Flawless Widescreen* / FOV mod).
- **Recommended display fit modes** (configurable in Settings):
  1. **`16:9 Fit` (Default):** Crisp 16:9 viewport filling 100% of screen height (`715 × 402 pt` on iPhone 17 Pro). Zero cropping, zero stretching, Dynamic Island never overlaps the HUD.
  2. **`Fill Screen` (Optional Crop/Zoom):** Scales `MTKView` (or adjusts `screenVS` UVs in [MetalD3D11.m](../src/ios/MetalD3D11.m#L1920)) to cover the full `874 × 402 pt` width, cropping ~9% top/bottom (acceptable in open exploration, slightly tight on top/bottom HUD).
  3. **`Native 19.5:9 Ultrawide` (Future Phase 4):** Requires locating Scholar's hardcoded `16.0/9.0` (`0x3fe38e39`) projection clamp and UI scissor/aspect scale in `DarkSoulsII.exe` and offering an optional runtime override — not needed for Phase 1 landscape.

#### Render Resolution Scaling (`720p` → `900p` / `1080p`)
Currently `1280×720` is hardcoded in three places:
- [App.m](../src/ios/App.m#L168-L169): `[gameView setDrawableSize:(CGSize){1280,720}]` and `initWithDevice:... width:1280 height:720`
- [recomp_win32.c](../src/recomp/recomp_win32.c#L2120): `SCREEN_WIDTH = 1280, SCREEN_HEIGHT = 720` (used by `GetSystemMetrics`, `GetClientRect`, `CreateWindowExW`)
- [d3d11_runtime.c](../src/graphics/d3d11_runtime.c#L243): `PSDxgiGetDisplayModeList` already advertises `{800, 450}`, `{1280, 720}`, `{1920, 1080}` (we can add `{1600, 900}`).

Because iPhone 17 Pro currently holds **58.6 FPS** at `1280×720` with **~9.9 ms** GPU batch time (`16.6 ms` frame budget), making resolution a **pre-launch setting** (`720p` Performance / `900p` Balanced / `1080p` Sharp) is straightforward:
- Store chosen `(width, height)` in `NSUserDefaults` and pass it into `PSAOTSetDisplaySize(w, h)` before starting Scholar, so `recomp_win32.c`, `PSD3D11Init`, and `MTKView.drawableSize` all agree from frame 0 with zero mid-session `ResizeBuffers` risk.
- Note on VRAM: DS2's deferred G-buffer + shadow/HDR targets scale with resolution (`720p` ≈ 650 MiB GPU / 1.5 GiB app peak; `900p` ≈ +120 MiB; `1080p` ≈ +250 MiB — well within iPhone 17 Pro's 12 GB RAM, monitor via `App sampled peak`).

### 2.5 Landscape On-Screen Controls & Hardware Controller UX (`Gamepad.m`)

Fixing the landscape layout in [Gamepad.m](../src/ios/Gamepad.m) should target console-grade playability on `~874 × 402 pt` screens:

```
┌──────────────────────────────────────────────────────────────────────────────┐
│ [LB] [LT]                     ( Stop · Pad · ⚙ )                   [RT] [RB] │  top safe + 10
│                                                                              │
│                                                                              │
│      (  L-Stick  )                                          (Y)              │
│       (movement)                                         (X)   (B)           │
│                                                             (A)              │
│         [ ▲ ]                                                                │
│      [◀]   [▶]                                        (  R-Stick  )          │
│         [ ▼ ]          [L3]  [BACK]  [START]  [R3]      (camera)             │
└──────────────────────────────────────────────────────────────────────────────┘
```

Key improvements over the current [Gamepad.m](../src/ios/Gamepad.m#L387-L420):
1. **Zero right-side collision:** On `h = 402 pt`, place the **Face Diamond (A/B/X/Y)** upper-right (`fs = 42 pt`, diamond span `~128 pt`) and the **Right Stick (camera)** lower-right (`stick = 88 pt`, tucked slightly inward or below-left of the diamond — classic mobile Souls/Genshin thumb arc so the thumb pivots naturally between dodge `B`, lock-on `R3`, and camera!), with `LB/LT` and `RB/RT` as sleek curved glass pills along the top corners (`shH = 32 pt`).
2. **Optional Touch-Drag Camera Zone:** Allow dragging anywhere on the open right half of the viewport (outside buttons) to pan the right analog stick — huge quality-of-life boost in DS2 where players dodge (`B`) and rotate camera constantly.
3. **Auto-Hide on Hardware Controller (`GCController`):**
   - Observe `GCControllerDidConnectNotification` / `GCControllerDidDisconnectNotification` (or check `[GCController controllers].count > 0` in `pollTick`).
   - When a Backbone, DualSense, Xbox, or MFi controller connects, automatically fade out the on-screen touch controls (while keeping `pollTick` active so hardware input continues feeding XInput!) and show a subtle status toast / icon change on the `Pad` pill. Manual tap on `Pad` still overrides visibility.
4. **Pass-Through Hit Testing:** Override `hitTest:withEvent:` on `PSGamepadOverlay` to return `nil` when a touch lands on empty background space (rather than a button or stick), ensuring future overlays or direct touch gestures aren't blocked.
5. **Tactile Haptics:** Lightweight `UIImpactFeedbackGenerator` (`UIImpactFeedbackStyleLight = 0` on face/D-pad, `UIImpactFeedbackStyleMedium = 1` on triggers/L3/R3), toggleable in Settings.

---

## 3. Part 2 — Adopting iOS 26/27 Liquid Glass & Native UIKit Without Xcode

### 3.1 The Key Unlock: Mach-O `LC_BUILD_VERSION` SDK `26.0`

In [tools/build_ios.py](../tools/build_ios.py#L480), `ld64.lld` currently emits:

```python
"-platform_version", "ios", "18.0", "18.0",
```

On iOS 26 and iOS 27, UIKit inspects the binary's `LC_BUILD_VERSION` **`sdk`** field at launch:
- `sdk < 26.0` → **Legacy compatibility mode** (pre-Liquid Glass alerts, sheets, keyboards, buttons, document picker).
- `sdk >= 26.0` → **Native Liquid Glass enabled app-wide** (refractive glass alerts, floating glass keyboards, glass modal sheets, glass navigation/tool bars, and full `UIGlassEffect` / `UIButtonConfiguration` glass rendering).

Changing the linker flag to:

```python
"-platform_version", "ios", "18.0", "26.0",
```

keeps `MinimumOSVersion = "18.0"` (backward compatibility) while telling iOS 26/27 that PeakSouls is built for the iOS 26+ Liquid Glass design system — **with zero Xcode dependency**. (And do **not** set `UIDesignRequiresCompatibility` in `Info.plist`, since Apple deprecates that escape hatch in iOS 27.)

### 3.2 Cross-Compiled Objective-C ABI & Safe Runtime Guards

Because PeakSouls cross-compiles Objective-C on Windows with `-ffreestanding` and hand-maintained `.tbd` stubs in [tools/build_ios.py](../tools/build_ios.py#L51-L115), we must split symbols into two tiers:

#### Tier A — Baseline iOS 18+ UIKit Symbols (Safe to Add Directly to `LIBS["UIKit"]` in `build_ios.py`)
These exist on every iOS 18+ device and can be strong-linked in `LIBS["UIKit"]`:
- `_OBJC_CLASS_$_UIVisualEffectView`
- `_OBJC_CLASS_$_UIBlurEffect`
- `_OBJC_CLASS_$_UIButtonConfiguration`
- `_OBJC_CLASS_$_UIImage`
- `_OBJC_CLASS_$_UINavigationController`
- `_OBJC_CLASS_$_UIBarButtonItem`
- `_OBJC_CLASS_$_UIImpactFeedbackGenerator`
- `_OBJC_CLASS_$_UIScrollView`
- `_OBJC_CLASS_$_UISegmentedControl`
- `_OBJC_CLASS_$_UISwitch`
- `_OBJC_CLASS_$_UISheetPresentationControllerDetent`
- `_OBJC_METACLASS_$_UINavigationController` (only if subclassed)
- Foundation additions (if not already present): `_OBJC_CLASS_$_NSNotificationCenter`, `_NSClassFromString`

#### Tier B — iOS 26+ Liquid Glass Classes (Resolve Dynamically via `NSClassFromString`)
Never strong-link iOS 26-only class symbols in `LIBS["UIKit"]` while `MinimumOSVersion` is `18.0` — otherwise `dyld` will refuse to launch on iOS 18–25. Instead, resolve them at runtime with `NSClassFromString` and selector checks (`respondsToSelector:`):

| iOS 26+ API | Exact Objective-C Selector / Enum | Runtime Lookup & iOS 18–25 Fallback |
|---|---|---|
| **`UIGlassEffect`** | `+effectWithStyle:(NSInteger)style` (`Regular = 0`, `Clear = 1`), `.interactive` (`BOOL`), `.tintColor` (`UIColor *`) | `Class g = NSClassFromString(@"UIGlassEffect");` → fallback: `[UIBlurEffect effectWithStyle:UIBlurEffectStyleSystemUltraThinMaterialDark]` (`16`) |
| **`UIGlassContainerEffect`** | `[[cls alloc] init]`, `.spacing` (`CGFloat`) | `Class c = NSClassFromString(@"UIGlassContainerEffect");` → fallback: plain container `UIView` |
| **`UICornerConfiguration`** | `+capsuleConfiguration`, `+configurationWithRadius:(id)r` (with `UICornerRadius` `+fixedRadius:(CGFloat)r`) | `Class cc = NSClassFromString(@"UICornerConfiguration");` → fallback: `view.layer.cornerRadius = r; view.clipsToBounds = 1;` |
| **`UIButtonConfiguration` glass** | `+glassButtonConfiguration`, `+prominentGlassButtonConfiguration`, `+clearGlassButtonConfiguration`, `+prominentClearGlassButtonConfiguration` | Check `[UIButtonConfiguration respondsToSelector:@selector(glassButtonConfiguration)]` → fallback: `+tintedButtonConfiguration` / `+grayButtonConfiguration` |
| **`UIWindowSceneGeometryPreferencesIOS`** | `-initWithInterfaceOrientations:(NSUInteger)mask` | `NSClassFromString(@"UIWindowSceneGeometryPreferencesIOS")` (exists on iOS 16+) |

#### Reference Freestanding Helper (`src/ios/UITheme.h` / `LiquidGlass.h`)

```objc
// Enum values verified against Apple UIKit headers:
enum {
    PSGlassStyleRegular = 0, // UIGlassEffectStyleRegular
    PSGlassStyleClear   = 1, // UIGlassEffectStyleClear
    PSBlurStyleDarkThin = 16, // UIBlurEffectStyleSystemUltraThinMaterialDark
    PSCornerStyleCapsule = 4, // UIButtonConfigurationCornerStyleCapsule
};

static inline UIVisualEffectView *PSMakeGlassView(NSInteger style, BOOL interactive, UIColor *tint) {
    Class glassCls = NSClassFromString(@"UIGlassEffect");
    id effect = nil;
    if (glassCls && [glassCls respondsToSelector:@selector(effectWithStyle:)]) {
        effect = [glassCls effectWithStyle:style];
        if (interactive && [effect respondsToSelector:@selector(setInteractive:)])
            [effect setInteractive:1];
        if (tint && [effect respondsToSelector:@selector(setTintColor:)])
            [effect setTintColor:tint];
    } else {
        effect = [UIBlurEffect effectWithStyle:PSBlurStyleDarkThin];
    }
    return [[UIVisualEffectView alloc] initWithEffect:effect];
}

static inline void PSSetCapsuleCorners(UIView *view, double fallbackRadius) {
    Class cc = NSClassFromString(@"UICornerConfiguration");
    if (cc && [view respondsToSelector:@selector(setCornerConfiguration:)]) {
        [view setCornerConfiguration:[cc capsuleConfiguration]];
    } else {
        view.layer.cornerRadius = fallbackRadius;
        view.clipsToBounds = 1;
    }
}

static inline UIButton *PSMakeGlassButton(NSString *title, NSString *sfSymbol,
                                          BOOL prominent, UIColor *tint,
                                          id target, SEL action) {
    id cfg = nil;
    SEL sel = prominent ? @selector(prominentGlassButtonConfiguration)
                        : @selector(glassButtonConfiguration);
    if ([UIButtonConfiguration respondsToSelector:sel]) {
        cfg = prominent ? [UIButtonConfiguration prominentGlassButtonConfiguration]
                        : [UIButtonConfiguration glassButtonConfiguration];
    } else {
        cfg = prominent ? [UIButtonConfiguration filledButtonConfiguration]
                        : [UIButtonConfiguration grayButtonConfiguration];
    }
    [cfg setTitle:title];
    if (sfSymbol) [cfg setImage:[UIImage systemImageNamed:sfSymbol]];
    if (tint) [cfg setBaseBackgroundColor:tint];
    [cfg setCornerStyle:PSCornerStyleCapsule];
    UIButton *b = [UIButton buttonWithConfiguration:cfg primaryAction:nil];
    [b addTarget:target action:action forControlEvents:UIControlEventTouchUpInside];
    return b;
}
```

> **SF Symbols Bonus:** Calling `[UIImage systemImageNamed:@"..."]` gives access to Apple's entire SF Symbols library (crisp vector glyphs automatically tinted and scaled for Liquid Glass) at **0 bytes** of IPA size. Useful glyphs:
> - `play.fill`, `stop.fill`, `xmark`, `gamecontroller.fill`, `gearshape.fill`, `wrench.and.screwdriver.fill`, `folder.fill`, `doc.on.doc`, `square.and.arrow.up`, `checkmark.circle.fill`, `exclamationmark.triangle.fill`, `person.crop.circle`, `rectangle.landscape.rotate`.

---

## 4. Screen-by-Screen Native Liquid Glass Redesign Plan

### 4.1 In-Game Overlay & HUD (`App.m` + `Gamepad.m`)
1. **Floating Top-Center Glass Pill (`UIGlassContainerEffect`):**
   - Replace the two bare corner text buttons (`Stop`, `Pad`) with a compact, centered **`UIGlassContainerEffect`** pill group at `safe.top + 8` containing three circular/capsule **`UIGlassEffectStyleClear`** (`interactive = YES`) icon buttons:
     - `xmark` (Stop Scholar — with optional confirmation alert so accidental taps don't lose unsaved progress!)
     - `gamecontroller.fill` (Toggle on-screen touch pad / shows dim tint when hardware pad is driving input)
     - `slider.horizontal.3` (Quick in-game overlay sheet: pad opacity, aspect Fit/Fill, hide HUD)
   - Auto-dim the top pill to subtle translucency after 3 seconds of gameplay, brightening on tap.
2. **Liquid Glass Touch Controls (`Gamepad.m`):**
   - Replace flat gray `UIView` / `UIButton` backgrounds (`alpha: 0.78`) with **`UIVisualEffectView` + `UIGlassEffectStyleClear` (`interactive = YES`)** for the thumbstick wells, thumbstick knobs (tinted ember gold on touch!), face buttons, D-pad arms, and top shoulder/trigger pills.
   - Because `UIGlassEffectStyleClear` refracts the live `MTKView` Metal framebuffer behind it, controls stay legible over both dark caves (Things Betwixt) and bright vistas (Majula) without looking like opaque blocks.
   - **Performance check:** Verify on iPhone 17 Pro that ~16 `UIGlassEffect` subviews (grouped inside 2–3 `UIGlassContainerEffect` clusters — left cluster, right cluster, center cluster — as Apple explicitly recommends!) keep GPU frame time flat at 60 FPS. Apple designed `UIGlassContainerEffect` specifically so clustered controls render in a **single shared glass compositing pass** instead of 16 separate passes!

### 4.2 Launcher Home & Diagnostics (`Launch.m`)
1. **Hero Card (`PSVista`):**
   - Keep PeakSouls's signature original pixel-art bonfire vista, framed inside a continuous rounded container (`UICornerConfiguration`, `24 pt` radius) with a subtle bottom gradient / floating Liquid Glass title badge (`PEAKSOULS` / `Dark Souls II: Scholar of the First Sin`).
2. **Adaptive Portrait & Landscape Layout:**
   - **Portrait:** Hero card on top, grouped glass/dark status card (Steam · Scholar license · Game files with SF Symbol status icons), prominent ember-gold Liquid Glass primary CTA (`Launch Scholar`) + secondary Liquid Glass `Options` pill.
   - **Landscape:** Two-column split (Hero card on left ~48%, status card + Liquid Glass CTA buttons on right ~48%) so the launcher looks native and balanced even if the user holds the phone horizontally before launching.
3. **Top Floating Bar:**
   - Replace bare text `Diagnostics` button with a capsule `glassButtonConfiguration` pill (`wrench.and.screwdriver` + `"Diagnostics"` / `"chevron.left"` + `"Home"`).

### 4.3 Native Settings / Options Sheet (New `PSSettingsSheet` replacing `UIAlertController`)
Replace the cramped `UIAlertController` Options menu in [App.m](../src/ios/App.m#L334-L361) with a real native **`UISheetPresentationController`** (wrapped in `UINavigationController` with automatic Liquid Glass sheet chrome, drag grabber, `mediumDetent` + `largeDetent`):

| Section | Controls | Backing Storage |
|---|---|---|
| **Display** | Orientation (`Landscape` / `Portrait`), Render Resolution (`720p` / `900p` / `1080p`), Aspect (`16:9 Fit` / `Fill`) | `NSUserDefaults` (`PSDisplay*`) |
| **Controls** | Auto-hide touch pad with controller (`UISwitch`), Touch pad style (`Liquid Glass` / `Minimal`), Haptics (`UISwitch`) | `NSUserDefaults` (`PSControls*`) |
| **Steam & Files** | Steam Account, Choose Game Folder, Choose Steam Folder, Last Startup Report | Existing `PSSteamLogin` / `PSGameFolder` handlers |

### 4.4 Startup Report (`StartupReport.m`) & Steam Login (`SteamLogin.m`)
- **`StartupReport.m`:** Wrap `PSStartupReport` in a `UINavigationController` presented as a native sheet (`UISheetPresentationController`). Move `Done`, `Copy`, and `Share` into native `UIBarButtonItem`s (which automatically render as floating Liquid Glass pills in the navigation/tool bar on iOS 26+!) with SF Symbols (`doc.on.doc`, `square.and.arrow.up`, `xmark`).
- **`SteamLogin.m` & In-Game Keyboard:** Simply bumping the Mach-O SDK to `26.0` upgrades all `UIAlertController` prompts (Steam login, Steam Guard, Character Name input) and `UIDocumentPickerViewController` to native iOS 26/27 Liquid Glass automatically, with zero code changes required in `SteamLogin.m`.

### 4.5 App Icon
- Current icon: `Peak60@2x.png` (`120×120`) and `Peak60@3x.png` (`180×180`) generated procedurally in [tools/build_ios.py](../tools/build_ios.py#L166-L186).
- On iOS 26/27, legacy PNG app icons automatically receive system Liquid Glass specular edges and dark/tinted home-screen adaptation. For true multi-layer parallax Liquid Glass icons (`.icon` compiled via Apple's `actool` into `Assets.car`), a pre-compiled `Assets.car` can optionally be committed later without changing the Windows build pipeline.

---

## 5. Phased Implementation Roadmap

Each phase is self-contained, testable via `python peak.py test` + dev-server IPA push, and decoupled from the ongoing movie/audio work:

### Phase 1 — Landscape Gameplay + Game Mode + Ergonomic Controls
- [tools/build_ios.py](../tools/build_ios.py): add Landscape orientations, `LSSupportsGameMode = True`, `LSApplicationCategoryType = "public.app-category.games"`, and `_NSClassFromString` / `UIImpactFeedbackGenerator` TBD symbols.
- [src/ios/App.m](../src/ios/App.m): implement `supportedInterfaceOrientations`, `applyOrientationMask:` (`UIWindowSceneGeometryPreferencesIOS`), `prefersStatusBarHidden`, `prefersHomeIndicatorAutoHidden`, `preferredScreenEdgesDeferringSystemGestures`, and clean landscape `16:9` viewport layout.
- [src/ios/Gamepad.m](../src/ios/Gamepad.m): fix right-stick vs face-button overlap in landscape, add `hitTest:withEvent:` pass-through, auto-hide when a hardware `GCController` connects, and add light haptics.
- **Verify:** Launch Scholar on iPhone → auto-rotates to horizontal fullscreen, Game Mode banner appears, Dynamic Island stays in the wing outside 16:9, hardware controller hides touch pad, Stop returns cleanly to portrait.

### Phase 2 — Mach-O SDK `26.0` Switch + Liquid Glass In-Game HUD & Touch Pad
- [tools/build_ios.py](../tools/build_ios.py): bump linker flag to `-platform_version ios 18.0 26.0`; add baseline UIKit TBD symbols (`UIVisualEffectView`, `UIBlurEffect`, `UIButtonConfiguration`, `UIImage`, `UINavigationController`, `UIBarButtonItem`, `UIScrollView`, `UISwitch`, `UISegmentedControl`, `UISheetPresentationControllerDetent`).
- [src/ios/UITheme.h](../src/ios/UITheme.h) / [src/ios/Platform.h](../src/ios/Platform.h): add freestanding ObjC declarations and runtime-guarded `PSMakeGlassView` / `PSMakeGlassButton` helpers (`NSClassFromString` for iOS 26+ classes + iOS 18 fallback).
- [src/ios/App.m](../src/ios/App.m) & [src/ios/Gamepad.m](../src/ios/Gamepad.m): group in-game HUD pill and touch clusters inside `UIGlassContainerEffect` + `UIGlassEffectStyleClear` (`interactive = YES`) with SF Symbols.
- **Verify:** Measure `Timing p95/max` and `GPU batch` in `StartupReport` on iPhone 17 Pro to confirm Liquid Glass compositing keeps gameplay locked at ~60 FPS (`0` missed frames).

### Phase 3 — Native Liquid Glass Launcher, Settings Sheet & Startup Report
- [src/ios/Launch.m](../src/ios/Launch.m): Liquid Glass primary/secondary buttons, continuous-corner hero card, SF Symbol status indicators, and adaptive 2-column landscape support.
- New `src/ios/SettingsSheet.h/.m` (added to `IOS_SHELL_SRCS` in `tools/config.py`): native `UINavigationController` + `UISheetPresentationController` Options/Settings sheet replacing `UIAlertController`.
- [src/ios/StartupReport.m](../src/ios/StartupReport.m): native navigation bar + Liquid Glass `UIBarButtonItem`s.

### Phase 4 — Resolution Scaling (`720p` / `900p` / `1080p`) & Optional Aspect Modes
- [src/recomp/recomp_win32.c](../src/recomp/recomp_win32.c), [src/recomp/recomp_ios.h](../src/recomp/recomp_ios.h), [src/graphics/d3d11_runtime.c](../src/graphics/d3d11_runtime.c), [src/ios/App.m](../src/ios/App.m): plumb pre-launch `(width, height)` (`1280×720`, `1600×900`, `1920×1080`) through Win32 display metrics, DXGI mode list, D3D11 backbuffers, and `MTKView.drawableSize`.
- Optional `16:9 Fit` vs `Fill` presentation toggle in `MetalD3D11.m` / `App.m`, plus optional future research into DS2's `16:9` projection clamp for true `19.5:9` ultrawide.

---

## 6. Key Risks & Gotchas to Keep in Mind

1. **Never strong-link iOS 26-only symbols in `build_ios.py`:** Keep `UIGlassEffect`, `UIGlassContainerEffect`, and `UICornerConfiguration` behind `NSClassFromString(...)` so `MinimumOSVersion = "18.0"` remains valid.
2. **Use `UIGlassContainerEffect` for clustered controls:** Putting 16+ independent `UIGlassEffect` views directly over a 60 FPS `MTKView` creates separate backdrop capture passes; grouping left controls, right controls, and the top HUD pill into 3 `UIGlassContainerEffect` containers coalesces GPU compositing.
3. **Check `Stop` button safety in landscape:** When the top HUD pill is centered near the top edge, adding a quick confirmation alert (or requiring a 2-tap / Settings sheet action) prevents accidentally ending a session mid-boss.
4. **Dynamic Island orientation flip:** Always use `self.view.safeAreaInsets` (never hardcoded pixel margins) because `LandscapeLeft` and `LandscapeRight` put the Dynamic Island on opposite sides.
5. **Respect `-Wall -Wextra -Werror` & `-ffreestanding`:** Every new UIKit class/selector used in `src/ios/*.m` needs a clean declaration in [Platform.h](../src/ios/Platform.h) (guarded by `#if !__has_include(<UIKit/UIKit.h>)`) so both the Windows cross-build and future Xcode builds stay warning-free.
