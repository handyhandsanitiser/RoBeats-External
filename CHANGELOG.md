# Changelog

## 1.2.0

The UI is rewritten from WPF to a plain Win32 + Direct3D 11 + Dear ImGui window, and the timing
engine is rebuilt around explicit judgement windows instead of a percentage of "Great" presses.

### Added

* **Judgement mix.** The `Timing` tab has one slider each for `Perfect`, `Greats`, `Okays` and
  `Miss`. Weights are relative; the normalised share is printed under the sliders, so
  `40 / 35 / 20 / 5` reads back as `40% / 35% / 20% / 5%`. Every note draws its own judgement
  from the mix, and the mix is persisted in `RoBeats.config`.
* **Per-judgement counter.** The `Stats` tab shows how many notes were scored as Perfect, Great,
  Okay and Miss, alongside presses, early/late presses, tracked notes and the pacer period.
* **Offset auto-update.** On start the DLL resolves the field offsets for the Roblox build that is
  installed from `https://offsets.imtheo.lol/<version>/offsets.json`, applies every field the dump
  publishes, and caches the result (`offsets.json`, `offsets.version`, `offsets.current.ini`) next
  to the DLL. A cache that already matches the installed build means no request is made.
* **Loading screen.** Pressing `Attach` now covers the window with a spinner and the offset line
  the DLL is working on, because the attach call fetches the offset table before the loop starts.
* **Channel gate.** If an attach ends without a usable offset table the same screen turns into
  `Offsets are unavailable` with the reason, a link to
  `offsets.imtheo.lol/docs/live-channel`, and `Try again` / `Close`. The question it asks is
  whether the client is on the Production channel, since the dump is published for that build.
* **`Offsets` tab.** Shows the resolved build and a per-field summary, and can force a refresh
  while detached.
* **`offsets.ini` overrides.** Any offset can be overridden without rebuilding: drop an
  `offsets.ini` next to `RoBeats.dll` with one `FieldName=0x1234` per line, using the field names
  from `RoBeats/Offsets.h`.
* **Automated tests** for the config layer, the judgement pick, the offset parser and the DLL ABI.

### Changed

* The app is named `RoBeats External.exe` (window title, file description and version resource
  all read `RoBeats External`); it used to build as `RoBeatsUI.exe`.

* The front end is the ImGui window in `UI/ImGuiUI` (`RoBeats External.exe`). Dear ImGui 1.90.9 is
  vendored under `UI/ImGuiUI/vendor/imgui` (MIT).
* Both projects are **x64 only**, matching 64-bit Roblox.
* The UI requests elevation through its manifest; a non-elevated handle is denied
  `PROCESS_VM_READ` and attaching fails with `NO RBLX`.
* Timing decisions are expressed in **milliseconds** relative to the lane plane instead of loop
  iterations, so changing the read rate no longer changes the judgement.
* The memory read rate is configurable from 30 to 1000 Hz and is paced by a dedicated thread
  instead of being tied to the UI frame.
* `RoBeats.config` still loads files written by the WPF UI; missing fields keep their defaults.

### Fixed

* Offsets no longer stick at `unknown build | ... (HTTP 404)` when the client you run is newer than
  the published dump. The updater falls back to the build the service calls live and says which
  build's table is in use.
* Offset detection follows the client the DLL is actually attached to. Two clients can run at once
  (a Fishstrap install next to the official one, or two accounts), and the previous code took
  whichever process the snapshot listed first, so it could sync for the wrong build.
* The Offsets summary names the installed build instead of `unknown build` when no table could be
  applied.

### Removed

* The WPF project in `UI/UI` is gone. Its history is still in git if the old front end is ever
  needed.
* The `Legit mode`, `Greats` and `Great only` controls are gone from the UI. The mix replaces them;
  the app pins `LegitMode = true` and `ForceGreats = false` at startup so an old config file cannot
  override the sliders.

### Known limitations

* Only 3D mode is supported.
* Automatic key detection still only works on the default stage; event stages need `Manual Keys`.
* The `Miss` weight applies to note heads. Held-note tails still release near the head's plane.
* Making Roblox the focused window is required, because presses are simulated input.

## 1.1

* Issue templates and README updates.

## 1.0

* Initial release.
