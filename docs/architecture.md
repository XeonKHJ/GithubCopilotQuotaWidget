# Architecture

The Windows Widgets board hosts and renders an Adaptive Card. The package registers an out-of-process COM provider; Windows starts it on demand. There is no separate model window, Start menu entry, or embedded web UI.

## Components

| File | Responsibility |
| --- | --- |
| [AppxManifest.xml](../AppxManifest.xml) | Package identity, Widgets definition and sizes, COM server, and runtime dependency. |
| [src/main.cpp](../src/main.cpp) | Provider activation, action dispatch, customization (sign-out) view, refresh throttling, in-memory readings and page state, publishing updates. |
| [src/quota.cpp](../src/quota.cpp) | Account quota parsing, billing fallback reading, card template and data. |
| [src/models.cpp](../src/models.cpp) | GitHub device authorization, credential storage and renewal, account quota request, personal billing report parsing and aggregation. |
| [src/tests.cpp](../src/tests.cpp) | Offline regressions and opt-in live/platform diagnostics. |
| [build.ps1](../build.ps1), [assets.ps1](../assets.ps1) | Dependency restore, compilation, asset generation, and packaging. |

## Data flow

1. Every reading uses one GitHub App user access token with read-only Plan permission. Connect shows the device code in the card and opens GitHub in the user's browser; access and refresh tokens are stored in Windows Credential Manager, not in card data. Without a token the card reports Not connected or Sign-in expired, never zero. The widget is customizable only to expose sign-out: **Customize widget** publishes a separate settings template whose Sign out action deletes the local credential and clears cached readings; GitHub-side revocation stays on GitHub. The board shows that template in a dialog and on the pinned card (both render the same widget), closes the dialog on the next update, and re-activates the widget on every dialog open or close. Sending a second update while it rebuilds can crash WidgetBoard, so the provider sends exactly one update per transition and treats an activation after the settings card was shown as a dismissed dialog.
2. On activation or manual refresh, the provider calls `GET /copilot_internal/user`, the undocumented endpoint used by GitHub's Copilot clients. `quota_snapshots.premium_interactions` supplies used credits, entitlement, remaining percentage, overage count, overage entitlement (the additional-usage budget at $0.01 per credit), and whether overage is permitted; `quota_reset_date_utc` supplies the reset. A failed refresh may retain an unexpired cached reading, labeled as cached.
3. When connected, the provider requests the current UTC month's personal AI credit report at most every five minutes or on manual refresh. Gross credit quantities rank the model rows; net amounts report billed additional spend. If the internal endpoint fails, the card falls back to a partial reading from this report: included use is the discounted (gross minus net) credits, with no total, remaining share, or budget. Organization-paid activity is outside the personal report.
4. The provider publishes the template and JSON data together. Template conditions use the host's widget size; the progress meter uses Adaptive Card columns. Model pagination republishes the cached data without making a new billing request. Windows renders the card and owns its layout and accessibility.
