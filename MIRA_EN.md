# Mira build

The version is `<upstream version>.N`, where N counts the non-merge commits this repository carries on top of upstream. It is the fourth part of the `eff.dll` version resource, for example `2.0.21.10`. Differences from upstream:

- **External installation**: `eff.dll` reads and writes its settings, log, cache and Mods relative to its own directory: `eff.ini`, `eff_ui.ini`, `eff_appearance.ini`, `eff_log.txt`, `.eff-cache/` and `Mods/`. The Mira manager installs EFF under its own `data\EFF`, and `EFFLoader.exe` loads it after the game starts, so no files go into the game directory. Where the upstream guide says `plugin/eff.ini` and `plugin/mods/`, this installation uses `data\EFF\eff.ini` and `data\EFF\Mods\`. When no other loader starts the game, `EFFLoader.exe --launch <Games.exe>` starts it with the official launcher's `Games.exe` as parent process (the launcher build requires this; the XXMI Launcher does the same) and then loads EFF.
- **On-demand loading** (the parts of a community fix by BakaMai that upstream has not adopted):
  - A standalone `.asset` target whose file name matches its Mesh counts as located once its path is found, without a search through each bundle.
  - Before a replacement bundle is submitted, and before a load falls back to the original bundle, EFF unloads the bundle it loaded under the same name, so Unity does not reject a duplicate `CAB-*`.
  - Adjacent uncompressed blocks are merged when a replacement bundle is spliced, a lookup by name reads Mesh entries only, and the readback check for a Mesh is not repeated for the same bundle.
- **Build**: `qaqr/build.cjs` runs `build.bat` and writes the component package the manager uses; `EFF_VERSION_REVISION` sets the fourth part of the version. The three author tool submodules are marked `update = none` and are not checked out.
