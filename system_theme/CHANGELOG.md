## 3.3.1

* Fix `SystemTheme.onChange` so multiple simultaneous listeners do not interfere with each other. ([b755eb1](https://github.com/bdlukaa/system_theme/commit/b755eb15c4c72d8ad0dd8694e0afdfd3720683a6))
* Fix unsafe asynchronous initialization of `SystemTheme.accentColor`. ([c090b87](https://github.com/bdlukaa/system_theme/commit/c090b87583826a3e16c7a52a8d8515eee8757b3d))
* Fix `SystemAccentColor.dispose()` so the object can safely be loaded again after disposal. ([ae06357](https://github.com/bdlukaa/system_theme/commit/ae0635741bfbb4d9e05461c495e15216170bab00))
* android: Correct Material You and wallpaper-based accent colors. ([9653168](https://github.com/bdlukaa/system_theme/commit/9653168be88a4f4dc29d4e02fa825561cbe93b01))
* android: Add support for listening to system accent color changes. ([#54](https://github.com/bdlukaa/system_theme/pull/54))
* linux: Add support for listening to system accent color changes. ([#54](https://github.com/bdlukaa/system_theme/pull/54))

## 3.3.0

* android: [Migrate to Built-in Kotlin](https://docs.flutter.dev/release/breaking-changes/migrate-to-built-in-kotlin) ([#49](https://github.com/bdlukaa/system_theme/pull/49))

## 3.2.0

* feat: Reactive theming for macOS ([#45](https://github.com/bdlukaa/system_theme/pull/45))
* chore: Migrate iOS and macOS to Swift Package Manager. ([#46](https://github.com/bdlukaa/system_theme/pull/46), [#45](https://github.com/bdlukaa/system_theme/pull/45))
* feat: Automatically adjust lightness if the platform doesn't support it natively. ([#46](https://github.com/bdlukaa/system_theme/pull/46))
  This is enabled by default. You can disable it by setting `SystemTheme.autoAdjustLightness` to `false`.

## 3.1.2

* fix: Add target java version to avoid compile error ([#39](https://github.com/bdlukaa/system_theme/pull/39))

## 3.1.1

* Fix Android build ([#35](https://github.com/bdlukaa/system_theme/pull/35), [#36](https://github.com/bdlukaa/system_theme/pull/36))

## 3.1.0

* [Migrate](https://dart.dev/interop/js-interop/package-web) to `package:web` over `dart:html` on web to enable WASM compatibility
* Support RGBA colors on web ([#31](https://github.com/bdlukaa/system_theme/issues/31))
* Use `compileSdkVersion` version `31` on Android ([#34](https://github.com/bdlukaa/system_theme/issues/34))

## 3.0.0

* Add support for iOS ([#32](https://github.com/bdlukaa/system_theme/pull/32))

## 2.3.1

- Fix late initialization bug when using the `onChange` stream on platforms other than Windows ([#29](https://github.com/bdlukaa/system_theme/issues/29))

## 2.3.0

- **BREAKING** Removed `SystemTheme.darkMode` ([#24](https://github.com/bdlukaa/system_theme/pull/24))
- Prevent app breaks on loading accent color failed ([#19](https://github.com/bdlukaa/system_theme/pull/19))
- React to changes in the accent color on Windows ([#7](https://github.com/bdlukaa/system_theme/pull/7))
- Added TargetPlatform.supportsAccentColor helper ([#26](https://github.com/bdlukaa/system_theme/pull/26))

## 2.2.0

- Fix app build on Android ([#14](https://github.com/bdlukaa/system_theme/issues/14))

## 2.1.0

- Bundle source code with the package for Windows ([#8](https://github.com/bdlukaa/system_theme/issues/8))
- Added `SystemTheme.fallbackColor` ([#9](https://github.com/bdlukaa/system_theme/issues/9))
- Support for Linux and macOS ([#11](https://github.com/bdlukaa/system_theme/pull/11))

## 2.0.0

- **BREAKING** `darkMode` was renamed to `isDarkMode`, and it's now sync
- **BREAKING** `accentInstance` was renamed to `accentColor`
- `SystemAccentColor` is now an extension of `Color`

## 1.0.1

- Remove external C++ source present in the repository ([#1](https://github.com/bdlukaa/system_theme/pull/1))
- Improved the example app

## 1.0.0

- Get system accent color
- Check if system is in dark mode
