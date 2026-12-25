# Architecture

The Windows Widgets board hosts and renders an Adaptive Card. The package registers an out-of-process COM provider; Windows starts it on demand. There is no separate model window, Start menu entry, or embedded web UI.

## Components

| File | Responsibility |
| --- | --- |
| [AppxManifest.xml](../AppxManifest.xml) | Package identity, Widgets definition and sizes, COM server, and runtime dependency. |
| [src/main.cpp](../src/main.cpp) | Provider activation, action dispatch, refresh throttling, in-memory readings and page state, publishing updates. |
| [src/quota.cpp](../src/quota.cpp) | CLI discovery and process lifetime, JSON-RPC framing and parsing, card template and data. |
| [src/models.cpp](../src/models.cpp) | GitHub device authorization, credential storage and renewal, personal billing report parsing and aggregation. |
| [src/tests.cpp](../src/tests.cpp) | Offline regressions and opt-in live/platform diagnostics. |
| [build.ps1](../build.ps1), [assets.ps1](../assets.ps1) | Dependency restore, compilation, asset generation, and packaging. |

## Data flow

1. On activation or manual refresh, the provider starts the signed-in Copilot CLI in headless mode and calls `account.getQuota` over stdin/stdout. The CLI supplies included usage, entitlement, remaining percentage, and reset time. A failed refresh may retain an unexpired cached reading, labeled as cached.
2. When connected, the provider requests the current UTC month's personal AI credit report from GitHub. Gross credit quantities rank the model rows; net amounts report billed additional spend. Without a successful billing reading the card estimates extra spend from CLI overage at $0.01 per credit. Budget configuration stays on GitHub.
3. Connect uses a GitHub App user access token with read-only Plan permission. The card shows the device code and opens GitHub in the user's browser; access and refresh tokens are stored in Windows Credential Manager, not in card data. The CLI and browser sessions are independent; use the same GitHub account when comparing totals with model data. Organization-paid activity is outside the personal report.
4. The provider publishes the template and JSON data together. Template conditions use the host's widget size; the progress meter uses Adaptive Card columns. Model pagination republishes the cached data without making a new billing request. Windows renders the card and owns its layout and accessibility.
