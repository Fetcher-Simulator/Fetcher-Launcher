# Startup checks and automatic restart

Opening the GUI checks the registry and release metadata. The browser polls every 30 seconds
while visible and idle. A separate worker fetches the registry and probes the hosts. An intervening
foreground action invalidates the result. Only the affected cells, rows and ordering change.
A failed poll leaves the previous list, notices and activity log intact.

Join and Direct Connect check the configured client and verify the local inventory. Server setup
also checks the selected profile digest. Only the local channel and the fixed tester tools release
can supply executables. The experimental channel uses protocol 27. A different known server protocol
blocks joining while leaving the listing and mod review available. The launcher keeps one game
client and uses separate server configurations, identities and load orders.

The review identifies client, launcher and mod downloads. Approval is tied to the reviewed releases.
First-time **Download and Set Up** prepares the profile. **Update and join** continues the pending
connection after successful installation. Cancellation or failure ends that attempt.
Use `--no-self-update` to skip launcher/tools updates through staging and restarts.

When a verified update changes the running executable or UI, the new process receives only the
operation, endpoint and login-form preference. It uses the existing saved identity and revalidates
the profile. A one-use Windows event grants permission after the new bridge acknowledges readiness
within 15 seconds. The child consumes the request at startup and makes no second automatic update
attempt. No password, account key or pending connection file is written. If handoff or startup checks
fail, join again manually. Headless requests do not restart the GUI.

## Checking the interface

Run `FetcherLauncher.exe --smoke-test-ui --install-root <isolated-folder> --log-file <result.json>`.
The WebView2 checks include DOM mutation counts, sorting, focus, failed polls, approval, cancellation,
restart dispatch, protocol warnings and both ways to leave rocket mode. The native tests use a
recording game process and controlled release metadata. Process-to-process restart and live server
acceptance are separate integration checks.

## Historical validation — 2026-10-23

- All five native suites pass. New checks cover read-only startup discovery/release checks,
  offline retry and launch behavior, unchanged runtime, executable/UI-only differences, verified
  staging, incomplete/duplicate inventories and legacy capability selection.
- Real staged WebView2 testing uses the disposable fixture prepared by
  `tests/prepare_launcher_restart_fixture.py`. Public metadata receipts mark its fake client and
  tools current; the real transaction helper installs replacement test runtime snapshots. This
  isolates the handoff from downloading an older public build during development.
- Startup automatically completes its update check. An unchanged update leaves PID 16524 running.
  A verified executable/UI replacement followed by update completion opens PID 19532 and closes
  16524 after readiness acknowledgement. The visible interface changes from V1 to V2.
- An unverified UI edit rejects the handoff and keeps PID 19532 usable with a retry button.
  Repairing the fixture and retrying opens PID 42552 and closes 19532. Exactly one fixture GUI
  remains, and personal configuration/settings/fake key markers are unchanged throughout.
- Native package integration and all 32 native bootstrap process operations pass. No real client
  or server is launched/restarted by these checks. Fixture data/receipts are retained under ignored
  `release-assets/launcher-auto-restart-20261023`.

Prepare a new fixture root using `seed --root ... --build launcher/build/bin`; open its executable
with Computer Use. Use `stage --variant V2` and press Install updates to test handoff, or `corrupt`
to test rejection. Repair with a fresh `stage --variant V3` and use Restart launcher. `verify`
checks personal markers. This helper performs file/process setup only; Windows inputs remain
explicit Computer Use actions.
