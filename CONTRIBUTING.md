# Contributing

Use Windows 11 x64, Windows PowerShell 5.1 or later, Visual Studio or Build Tools with **Desktop development with C++**, and the Windows 11 SDK (22621 or newer). See the [README](README.md) for runtime requirements and local registration prerequisites.

## Build and test

From the repository root:

```powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File .\build.ps1 -Test
```

The build script restores pinned NuGet packages to `.packages`, generates C++/WinRT headers and preview assets, and builds the provider and an unsigned MSIX under `out`. `-Test` also builds and runs the native test executable against synthetic quota and billing data; it does not need a signed-in account. Do not commit the caches, generated output, or local signing material.

Use `-Test -Live` only after connecting GitHub in the widget. It checks a real account quota request with the stored token, not the device flow or the billing report.

## Check a local package update

For an installed update, increment the four-part package version in [AppxManifest.xml](AppxManifest.xml) before rebuilding. The build stages a separate directory for each version so it can build while the previous provider is in use. With Developer Mode enabled, use `-Register` for local registration or, if the previous provider is running, register the staged manifest explicitly:

```powershell
# Replace <version> with the version in AppxManifest.xml.
Add-AppxPackage -Register '.\out\package-<version>\AppxManifest.xml' -ForceTargetApplicationShutdown
.\out\QuotaTests.exe --platform
```

Keep the registered staging directory in place. The `--platform` diagnostic checks packaged activation, Widgets API access, and a real account quota read. For an extension discovery and provider lifecycle check before pinning, use `.\out\QuotaTests.exe --registration`.

On an unlocked desktop, refresh the card in Win+W. For layout changes, verify the available widget sizes: Included credits stays visible, Additional usage appears at medium and large, and Model usage appears only at large. Check one forward and backward page, the centered footer link, and clipping. For auth changes, check Connect, cancellation, success, and **Customize widget → Sign out** using a test account without exposing tokens or altering someone else's saved credentials.
