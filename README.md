# Fetcher Launcher

Standalone Windows x64 launcher for [Fetcher Simulator](https://github.com/Fetcher-Simulator/Fetcher-Simulator).

## Download and play

**[Download FetcherLauncher.exe](https://github.com/Fetcher-Simulator/Fetcher-Launcher/releases/latest/download/FetcherLauncher.exe)**

1. Run the executable and choose an installation folder.
2. Allow the launcher to install the verified game client.
3. Select a server, open **View Mods**, and choose **Download and Set Up**.
4. Locate your owned Morrowind installation when prompted.
5. Press **Join** to connect. Required updates are handled before launch.

Requires Microsoft Edge WebView2 Runtime. Some mods require Nexus account approval through UMO. No separate setup executable, ZIP, batch file or PowerShell installer is needed.

## Features

- Native C++17 executable with embedded UI, images and default configuration.
- Independent client and launcher updates, verified self-replacement and graphical restart.
- Live server browser, favorites, ping, player counts and direct connect.
- Server-advertised profiles, pinned UMO downloads, FOMOD selections and generated load orders.
- Protected personal settings, optional local mods, themes and storage management.

The official profile is Fetcher Simulator, with the Fetcher Simulation mode. The retired legacy server and its compatibility patch pipeline are no longer part of the official setup.

## Release architecture

- [Launcher](https://github.com/Fetcher-Simulator/Fetcher-Launcher/releases/tag/fetcher-launcher): FetcherLauncher.exe only.
- [Game client](https://github.com/Fetcher-Simulator/Fetcher-Simulator/releases/tag/Fetcher-Simulator-Experimental): fetcher-simulator.zip, without launcher or tester tools.
- Legacy fetcher-tester-tools release: retained solely for older installation migration.

Generation 4 supports direct executable updates and same-generation repair. Downloads require SHA-256 verification and advertised size checks. Completed mismatched downloads are discarded and retried once with cache-revalidation headers. Expected and actual hashes and sizes are logged. Transaction journals protect against interrupted installation.

## Development

See [build instructions](launcher/README.md), [automatic updates](launcher/AUTO-UPDATES.md), [profile format](launcher/PROFILE-FORMAT.md) and [storage management](launcher/STORAGE.md).

GitHub Actions builds and validates x64 releases with compiler caching. Validation-only runs and optional legacy bridge publication are supported. Local builds do not publish releases.

## Hosting a multiplayer server

The Fetcher Simulator client/server releases themselves ship `Build-OpenMWServerAuthority.py` plus `server-setup-guide.md`; these are not dependent on the Fetcher updater. The Python builder is generic to this OpenMW multiplayer server branch: it reads a known-good client's `openmw.cfg`, resolves the effective VFS, and builds the portable `content-authority/` input that `ServerContentRegistry` hashes at server startup.

The canonical source and guide live in the Fetcher Simulator repository under `files/server/`. The full guide covers UDP port forwarding, host firewalls, `server.cfg`, public listing, authority generation/deployment, updates, and hash-mismatch troubleshooting.

Start with the [dedicated-server setup guide](https://github.com/Fetcher-Simulator/Fetcher-Simulator/blob/f1542ea63f07b3d9471342f408b318dac904026c/files/server/server-setup-guide.md).
Then follow [Server setup and launcher mod lists](launcher/SERVER-OWNER-GUIDE.md) to create a
pinned UMO JSON list, select exact Nexus files, hash the original archives, set data folders and
load order, and advertise `launcher-profile.json` through `[master] launcher_profile`.
The [embedded UMO example](launcher/examples/community-umo.json) uses one real pinned Nexus mod.
Players select the server and press Play; they do not paste the JSON. Nexus account/download
approval can still be required. Existing single-player installations do not yet export themselves
into a complete owner list automatically.

## Vehicle client-mod bundle

Build a candidate bundle by overlaying the redistributable vehicle runtime files onto the currently published client-mod archive:

```powershell
.\scripts\Build-FetcherClientModBundle.ps1 `
  -BaseArchivePath .\release-assets\client-mod-base\openmw-client-mods.zip `
  -VehicleDataRoot "C:\serena_workspaces_directory\fetcher-simulator\Data Files\fetcher-simulator\Gameplay\FetcherVehicles" `
  -StudioAssetsRoot "C:\serena_workspaces_directory\openmw\files\server\optional-assets\fetcher.procedural-synth" `
  -OutputPath .\release-assets\openmw-client-mods-studio-candidate.zip
```

The builder preserves the surf-map content, adds the vehicle runtime and `FetcherVehicles.omwaddon`, and optionally overlays the manifest-verified Studio meshes, textures and icon. Studio attribution/license/change notices ship under `Data Files/FetcherStudio`; truck credits remain under `Data Files/FetcherVehicles`. The candidate archive is not published automatically.

## Attribution

See [content attribution](docs/content-attribution/README.md).
