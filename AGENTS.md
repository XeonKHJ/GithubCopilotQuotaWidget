# Agent guide

This repository builds a native Windows 11 Widgets board (Win+W) card for GitHub Copilot usage. It is an x64 packaged C++/WinRT COM provider, not a standalone desktop UI.

## Where to start

- [README](README.md): setup and user-facing behavior.
- [Architecture](docs/architecture.md): provider lifecycle, data sources, and card constraints.
- [Contributing](CONTRIBUTING.md): build, validation, and local package updates.

## Working rules

- Keep the card host-rendered Adaptive Cards. Do not add a WebView, an independent window, or a background polling service. Win+W does not expose a custom WinUI control or an inner scroll view for this card; use the existing four-row pagination for large cards.
- Account quota comes from the undocumented `copilot_internal/user` endpoint; keep the billing-report fallback partial. A missing reading is not zero, gross model credits are not the included quota counter, and the billing report provides no total allowance or budget.
- Keep auth changes in [`src/models.cpp`](src/models.cpp). Use GitHub's device flow and Windows Credential Manager; never read browser cookies or commit tokens, device codes, client secrets, signing keys, or personal billing responses. A GitHub App Client ID is a public identifier, not a secret.
- Keep source changes compatible with MSVC C++20 and `/W4 /WX`. Update focused cases in [`src/tests.cpp`](src/tests.cpp) for changes to parsing, formatting, or card data. Update [README](README.md) and [`assets.ps1`](assets.ps1) when visible behavior or the picker preview changes.
- Use [`build.ps1`](build.ps1) as the build entry point. Run `powershell.exe -NoProfile -ExecutionPolicy Bypass -File .\build.ps1 -Test` for code changes. Live checks and package registration affect the local environment; run them when relevant and distinguish them from fixture-based tests in reports.
