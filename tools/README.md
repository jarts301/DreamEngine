# Tools

Offline tools such as shader compilation and asset cooking. Tools run on the development machine and
are not part of a shipped game.

| Tool | Purpose |
|---|---|
| `dream/` | The `dream` command: `dream new <name>` makes a game project from `templates/game` (ADR 0045). Installed into the SDK's `bin` folder. |
| `editor/` | `dream_editor`, which edits a project's scene files, with Play through hot reload (ADR 0046). Installed into the SDK's `editor` folder. |
| `pack/` | `dream_pack`, which packs a PC game's assets into `assets.pak`, and each of its bundles into `<bundle>.pak` (ADR 0024, 0047). |
| `model_cook/` | `dream_model_cook`, which makes models' levels of detail, builds their clips, and takes out and puts back the images inside them for cooking, at build time (ADR 0042, 0072, 0144). |
| `atlas_cook/` | `dream_atlas_cook`, which packs folders of sprite images into atlases at build time (ADR 0052). |
| `icon_cook/` | `dream_icon_cook`, which makes a game's icon at each size Windows and Android need at build time (ADR 0138). |
| `shader_relax/` | `dream_shader_relax`, which turns compiled SPIR-V shaders' 16-bit floats into 32-bit ones marked RelaxedPrecision at build time (ADR 0078). |
| `relay/` | `dream_relay`, the relay that passes on players' encrypted messages when they can't reach each other, in rooms joined by a code (ADR 0123). A room waits `host_grace_seconds` for a host that dropped to take it back (ADR 0128). `dream_relay_server` is the same for a container, built with `server/Dockerfile`. |
| `check_layers.py` | Fails if code breaks the layer rules. Needs Python 3 and runs in CI. |
| `test_check_layers.py` | Tests for `check_layers.py`. |
| `check_release_label.py` | The **Release label** check: a pull request carries exactly one `release:` label, and a `release: breaking` one raises the version line in `CMakeLists.txt` (docs/release-plan.md). Runs in CI. |
| `test_check_release_label.py` | Tests for `check_release_label.py`. |
| `check_dependencies.py` | Checks the libraries' licenses, asks OSV for their published vulnerabilities and the workflows' actions', and those of a release's list with `--release`, and writes that list (ADR 0141, 0145). What vcpkg doesn't say is in `dependencies.toml`. Needs Python 3.11 or later, and runs in CI. |
| `library_list.py` | The form of a release's list of libraries, for `check_dependencies.py`. |
| `test_check_dependencies.py` | Tests for both. |
| `retry.py` | Runs a command that downloads again when a server doesn't answer, for CI and the servers' container build (ADR 0140). |
| `test_retry.py` | Tests for `retry.py`. Run in CI. |
| `release_version.py` | Works out the version a merge releases, such as `0.3.0-beta.2`, from the `engine-v*` tags, the release label and the line in `CMakeLists.txt`; the release workflow passes it to CMake as `DREAM_RELEASE_VERSION` (docs/release-plan.md). |
| `test_release_version.py` | Tests for `release_version.py`. Run in CI. |
| `iphone_checks.py` | Runs the samples' Metal and MoltenVK checks on an iPhone over USB, compares each sample's two pictures, and reads its start times (ADR 0092); and `arcade_duo`'s online checks, each passing when its log has what its test on a computer requires (ADR 0126). iOS ends one that runs past 20 seconds, since it shows no screen. Needs Xcode and Pillow. |
| `make_sample_models.py` | Generates the models in `samples/assets`, which the samples share. |
| `make_sample_sounds.py` | Generates the sounds in `samples/assets`. |
| `make_sprite_art.py` | Draws the platformer's pixel art. |
| `make_top_down_art.py` | Draws the top-down sample's pixel art, and writes its first Tiled map and tileset. |
| `make_feature_models.py` | Generates the feature samples' models: spheres and lamps in `samples/assets_3d`, and the forest's trees and rocks. |
