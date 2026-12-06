# JPEGView - Image Viewer and Editor

This is a fork of [sylikc/jpegview](https://github.com/sylikc/jpegview) and [KrokusPokus/JPEGView_L](https://github.com/KrokusPokus/JPEGView_L) that supports display color profiles and more types of image color profiles, and provides `PreciseDisplayColors` option, which improves color accuracy by taking a special code path that avoids 8-bit int rounding errors, sacrificing image adjustment features.

## New options

All color accuracy and color profile options are enabled by default.

| JPEGView.ini Option | Description |
| ---------- | ----------- |
| `PreciseDisplayColors` | `true` (default): Improves color accuracy by taking a special code path that avoids 8-bit int rounding errors. <br> To achieve it, the following image adjustment features are unavailable with this option: contrast, brightness (gamma), saturation, color balance, auto correction, local density correction, landscape mode, unsharp mask (sharpen is available), free rotation (90/180/270 degree rotation is available), perspective correction and image size editing (zoom is available)<br>If your display profile is matrix based, this is fast (if you are unsure about your profile type, usually it's matrix based). If your display profile is LUT based, you may notice this is slow, especially when navigating through many images by holding a key with the next shortcut. This is because JPEGView with this option calculates the float color conversion without optimization (i.e. approximation) to achieve the best accuracy for LUT based profiles. For matrix based profiles, it's fast while achieving almost identical results to the float color conversion without optimization.<br>`false`: Disables this feature. All image adjustment features, free rotation, perspective correction and changing the image size become available.|
| `DisplayColorProfile` | `true` (default): Uses the profile assigned to the display in Windows color management.<br> `false`: No display profile, the display is treated as sRGB.<br> `path: <filepath>`: An ICC profile filepath (`.icc`, `.icm`), absolute or relative to the JPEGView folder, e.g. `path: C:\My Profiles\display.icc`. Zero or more spaces between `path:` and `<filepath>` are allowed.|
| `ImageColorProfile` | `true` (default): Uses the color profiles of images, which include embedded ICC profiles, nclx of HEIF/AVIF, cICP (priority over ICC), gAMA and cHRM of PNG, the Adobe RGB marking in the EXIF data of camera JPEGs and RAW previews.<br> `false`: Ignores them, RGB images are shown as sRGB.|
| `LinearFloatWorkingSpace` | Only used with `PreciseDisplayColors=true`. CMYK images (JPEG, TIFF, PSD), Lab images (PSD) and images whose embedded profile is LUT based are converted when loaded, and kept for later repainting (e.g. changing the zoom). This option changes the data type of this converted image.<br>`true` (default): Converts them to 32-bit float. This is the most precise option. <br>`false`: Converts them to 16-bit int Rec. 2020. Setting this `false` reduces RAM usage for the above types of images by 6 bytes per pixel (e.g. 300 MB for a 50MP image). There are slight drawbacks: 1. 16-bit int rounding errors. This does not change the rendered image so much that humans can notice the difference. 2. Colors outside of Rec. 2020 will be clipped. Your display most likely can't show colors outside of Rec. 2020 so this is practically not an issue.|

The display is treated as sRGB when it has no profile, `DisplayColorProfile` is `false`, or Windows color manages the display itself (HDR or "Automatically manage color for apps").

## Changes from JPEGView_L

* Up- and downsamples images in linear space. This is beneficial for lineart, where lines and edges otherwise come out too dark and screentones can show moiree patterns that don't exist in the actual image. This is of course also a problem with photographs, where image detail of the zoomed down on screen image will come out too dark, and while professional image editing tools like Photoshop and GIMP have been using linear light scaling for a long time, very few image viewers exist that actually give correct output, sticking to a incorrect but faster method of calculation instead. JPEGView_L uses multi-threading and SSE/AVX2 extensions to maintain a high resampling speed (~70% of IrfanView) while not cutting any corners quality-wise.
More information: http://www.ericbrasseur.org/gamma.html
* The selection of available downsampling filters have been extended to offer the well understood 'Hermite', 'Mitchell', 'Catrom' for INI setting "DownSamplingFilter".
More information on how resampling filters work: http://legacy.imagemagick.org/Usage/filter/
* Support for CBZ and CB7 comic book archive format. Shoutout to [sdneon](https://github.com/sdneon/jpegview) who came up with the implementation
* Bookmark support for CBZ/CB7 files. Those archives are automatically opened on the page you last closed them on. Bookmarks are stored in "%AppData%\JPEGView\Bookmarks.ini"
* Custom zoom size for Book Mode as percentage of window height (new INI setting: BookModePageHeight)
* One instance per folder mode (INI setting: SingleInstance=PerFolder)
* Smooth scrolling with vsync for panning keys (new INI setting: SmoothPanning=true)
* Smart panning keys that combine scrolling and jumping to next/previous image based on zoom (new INI setting: SmartPanningKeys=true)
* Allows using the default file type icons on your system as the JPEGView window icon (new INI setting: TitleBarUseFileIcon=true)
* Checkerboard background (instead of solid color) mode for files with transparency channel (new INI setting: TransparencyMode=Checkerboard). Implementation again done by [sdneon](https://github.com/sdneon/jpegview) for his own fork.
* Improved caching. Keeps the 2 images before and after the currently visible in cache. (new INI setting: CacheRange=2)
* Settings default to a more viewer centric workflow. Just the image - no Bottom Panel, Navigation Panel or Zoom Navigator overlay by default. (Note: This fork uses the same settings file location as the upstream version, "%AppData%\JPEGView", so if an older setting file already exists there, it will use the older settings)

JPEGView_L requires 64-bit Windows 7 or higher and a CPU with SSE2 (AVX2 recommended).

## Description

JPEGView is a lean, fast and highly configurable image viewer/editor with a minimal GUI.

### Formats Supported

JPEGView has built-in support the following formats:

* Popular: JPEG, GIF
* Lossless: BMP, PNG, TIFF, PSD/PSB
* Web: WEBP, JXL, HEIF/HEIC, AVIF
* Other: QOI, TGA, WDP, HDP, JXR
* Camera RAW formats:
  * Adobe (DNG), Canon (CRW, CR2, CR3), Nikon (NEF, NRW), Sony (ARW, SR2)
  * Olympus (ORF), Panasonic (RW2), Fujifilm (RAF)
  * Sigma (X3F), Pentax (PEF), Minolta (MRW), Kodak (KDC, DCR)
  * A full list is available here: [LibRaw supported cameras](https://www.libraw.org/supported-cameras)

Many additional formats are supported by Windows Imaging Component (WIC)

### Basic Image Editor

Basic on-the-fly image processing is provided - allowing adjusting typical parameters:

* sharpness
* color balance
* rotation
* perspective
* contrast
* local under-exposure/over-exposure

### Other Features

* Small and fast, uses AVX2/SSE2 and up to 4 CPU cores
* High quality resampling filter, preserving sharpness of images
* Basic image processing tools can be applied realtime during viewing
* Movie/Slideshow mode - to play folder of JPEGs as movie


# Installation

## Releases

Releases are made on this fork's [GitHub Releases](https://github.com/adusamr/jpegview/releases) page. Each release includes:

* **Portable archive** - unzip and run
* **Windows Installer (MSI)** - for installs
* **Source code** - build it yourself

The package managers that offer JPEGView (WinGet, Scoop, Chocolatey, PortableApps, Npackd) install the upstream sylikc/jpegview version, not this fork.

## Portable

JPEGView _does not require installation_ to run.  Just **unzip, and run** either the 64-bit version, or the 32-bit version depending on which platform you're on.  It can save the settings to the extracted folder and run entirely portable.

## MSI Installer

For those who prefer to have JPEGView installed for All Users, a 32-bit/64-bit installer is available.

The installer replaces an installed official (sylikc) JPEGView. The MSI is not code signed.

## System Requirements

* Windows 7 SP1 or later, 64-bit only. 32-bit builds are no longer made, as the JPEGView_L code does not support them.
* [Microsoft Visual C++ Redistributable (x64)](https://learn.microsoft.com/en-us/cpp/windows/latest-supported-vc-redist) (the X64 version of the latest supported download) for JPEG XL, HEIF/HEIC, AVIF and modern camera RAW files (LibRaw).
  It is not included in the portable archive or the installer: the GPL license of JPEGView does not allow distributing it together with the program
  (see [extras/third_party/README.md](extras/third_party/README.md)). Many systems already have it; if not, JPEGView shows an error with the download link when opening these files.
  All other formats work without it, and with the default settings camera RAW files then use the built-in decoder, which supports fewer cameras.

## What's New

* See what has changed in the [releases](https://github.com/adusamr/jpegview/releases)
* Or check the [CHANGELOG.txt](CHANGELOG.txt) to review new features in detail.

# Localization

By default, the language is auto-detected to match your Windows Locale.  All the text in the menus and user interface should show in your language.  To override the auto-detection, manually set `Language` option in `JPEGView.ini`

JPEGView is currently translated/localized to 28 languages:

| INI Option | Language |
| ---------- | -------- |
| ar | Arabic (العربية) |
| be | Belarusian |
| bg | Bulgarian |
| cs | Czech |
| de | German |
| el | Greek, Modern |
| es-ar | Spanish (Argentina) |
| es | Spanish |
| eu | Basque |
| fi | Finnish |
| fr | French (Français) |
| hu | Hungarian |
| it | Italian |
| ja | Japanese (日本語) |
| ko | Korean (한국어) |
| pl | Polish |
| pt-br | Portuguese (Brazilian) |
| pt | Portuguese |
| ro | Romanian |
| ru | Russian (Русский) |
| sk | Slovak |
| sl | Slovenian (Slovenščina) |
| sr | Serbian (српски) |
| sv | Swedish |
| ta | Tamil |
| tr | Turkish (Türkçe) |
| uk | Ukrainian (Українська) |
| zh-tw | Chinese, Traditional (繁體中文) |
| zh | Chinese, Simplified (简体中文) |

See the upstream [Localization wiki page](https://github.com/sylikc/jpegview/wiki/Localization#localization-status) for the translation status of each language.

# Help / Documentation

The JPEGView documentation is a little out of date, but should still give a good summary of the features. All options are described in `JPEGView.ini`.

This [readme.html](https://htmlpreview.github.io/?https://github.com/adusamr/jpegview/blob/main/src/JPEGView/Config/readme.html) is part of the JPEGView package.

# License

JPEGView is licensed under the GNU General Public License v2 or (at your option) any later version, see [LICENSE.txt](LICENSE.txt) and [COPYING.txt](COPYING.txt). It contains or uses third-party libraries under their own licenses (MIT, BSD, zlib, IJG, libpng, Unlicense, MPL 2.0, MS-PL, GNU LGPL 2.1 and 3), listed with their full license texts in [THIRD-PARTY-NOTICES.txt](THIRD-PARTY-NOTICES.txt).

# Brief History

JPEGView was created by [David Kleiner](https://sourceforge.net/projects/jpegview/). The SourceForge project was abandoned, with the last update on [2018-02-24 (1.0.37)](https://sourceforge.net/projects/jpegview/files/jpegview/).

In 2020, [sylikc](https://github.com/sylikc) continued the project on GitHub as [sylikc/jpegview](https://github.com/sylikc/jpegview), starting from a direct clone of the SourceForge SVN repository, so all previous commits and original author comments are retained. Its last release was 1.3.46 (2023-10-07).

This fork builds on sylikc/jpegview and adds display color profile support.

## Special Thanks
Special thanks to [qbnu](https://github.com/qbnu) for adding additional codec support!
* Animated WebP
* Animated PNG
* JPEG XL with animation support
* HEIF/HEIC/AVIF support
* QOI support
* ICC Profile support for WebP, JPEG XL, HEIF/HEIC, AVIF
* LibRaw support (all updated RAW formats, such as CR3)
* Photoshop PSD support

Thanks to all the _translators_ which keep JPEGView strings up-to-date in different languages!  See [CHANGELOG.txt](CHANGELOG.txt) to find credits for translators at each release!
