## 0.6.17 - Plugin loading and object indexing

- Keep explicitly configured groundcover-only providers out of world plugin loading, exterior reference resolution and blocker indexing. Preserve files registered as both content and groundcover, resolved provider precedence, original input order, and manual-list semantics without an explicit OpenMW configuration. Use file identity for output and separately loaded Regenerate/Fix target exclusions.
- Disable groundcover-role exclusion conservatively if the legacy flat configuration parser cannot establish complete roles/providers (including configuration chains, data-local, relative/token paths or unhandled syntax). Retain selected world inputs and log the fallback; exact output/target exclusion still applies. Verify four actual Generator counterexamples against the previous baseline.
- Preserve excluded files for placement-only STAT lookup when object-ID placements need model bounds. Skip their CELL/LAND/LTEX payloads and isolate their metadata from world collision definitions. Reuse metadata from already loaded world files.
- Cache repeated blocker-base classification and model resolution within a bounded generation-local cache. Reuse the ordered const reference view instead of copying all reference objects for each cell. Keep per-reference transforms, scales, warnings, counters and final clearance unchanged.
- Avoid redundant reader seeks only at already-consumed record/subrecord boundaries. Preserve overread checks and seeks over unread payloads; compare malformed-input observations against 0.6.16.
- Decode imported OpenMW paths as UTF-8 on Windows. Retain imported groundcover roles through load-order clones and keep those files available as repair targets. Add optional CLI `--openmw-config`.
- Split startup log phases into input selection, world loading/placement definitions, and exterior reference resolution. Add input-role, placement-metadata, reader and blocker-cache regressions plus whole-generator controls for installed grass copies, metadata precedence, real rock clearance and Regenerate.
- Keep the paired INI unchanged. Synthetic startup timings and isolated tests do not establish the runtime or appearance of the full installed modlist.

## 0.6.16 - Exact-output performance update

- Cache weighted mesh distributions, patch shapes and zero-distance texture bans; avoid copying full INI rules and property trees in hot paths; retain mesh ID lookup results.
- Index winning LAND providers and independent CELL metadata fallbacks; reuse terrain-square slope calculations with snapshot-safe thread-local caches.
- Add conservative 512-unit blocker shortlists, prepared reference transforms, triangle BVHs and bounded parallel final collision batches. Preserve the original RNG and source/output order; run small batches serially.
- Cache supported parsed model geometry after exact current source-byte and mode validation. Rebuild derived acceleration from validated triangles; preserve fallback behavior.
- Reuse completed source-cell chunks only with matching configuration, relevant terrain/palettes/blockers/models, source metadata and incoming RNG state. Regenerate affected chunks conservatively, retain cross-cell jittered output, and rebuild final plugin metadata freshly. Validate corrupt/truncated checkpoints before mutation and use bounded atomic cache writes.
- Resolve fixed nonzero position jitter directly, avoiding the old equal-range random-distribution hang. The supplied INI has no explicit equal nonzero position ranges; this is not an established cause of the reported runtime.
- Record stage timings and cache/worker counters. Keep Pause/Resume/Stop active through parallel and cache paths, with transactional output replacement.
- Add a saved GUI "Keep layout for faster repeats" option, enabled by default. Keep the selected seed across repeated Generate/Regenerate runs and normal restarts so validated cell checkpoints can be reused; clear it to choose a new layout. Select and save the seed before launching work; preserve the existing generator RNG algorithm and CLI seed control.
- Add full-output baseline equivalence, selective invalidation, model-cache, terrain, BVH, configuration/RNG and concurrency regressions. Keep the paired 0.6.15 INI byte-for-byte unchanged. Full user-modlist runtime and visual results are not established by synthetic tests.

## 0.6.15 - Static footprint clearance

- Opt-in `bLawnmowerStaticFootprint` and `fLawnmowerStaticFootprintPadding` (12 units). Use positively classified rock and compact solid STAT references, including names inferred from the resolved NIF basename. Preserve explicit skip and no-grass marker policy.
- Use reliable visible surfaces together with available explicit collision. Test the compact root envelope from terrain to the top of the transformed static; suppress roots beneath overhangs and restore uncovered ground. Entirely buried geometry below the ground tolerance no longer cuts the surface. Preserve the old radius for unsupported assets, or supported explicit collision when visible geometry cannot be obtained. No claim of full coverage for unsupported meshes.
- Ensure footprint clearance crosses exterior cell borders even when legacy DeepClean is off. Apply to final jittered base and patch placement roots. Keep architecture, tree, density, sparse-tile, reference-winner and pause/stop behavior.
- Add synthetic static footprint ESP smoke tests and focused geometry and classifier checks. User-modlist visual/performance validation remains outstanding.

## 0.6.14 - Pause / Resume / Stop

- Cooperative generator cancellation, pause/resume and transactional ESP output. No density changes.

## 0.6.13 - World-wide groundcover coverage candidate

- Resolve exterior placed reference winners in plugin order, using the original cell and master-qualified reference number; honor reference DELE and paired MVRF/CNDT/FRMR relocation records. Keep unrelated plugin-local numbers distinct and preserve repeated CELL reference blocks. Log overrides, deleted winners, moved winners, active entries and malformed MAST slots.
- Correct inverted sparse tile acceptance for base and patch placement gaps above 512; new explicit `fSparseTileChance` and `fPatchSparseTileChanceN` probabilities allow existing tuned configurations to preserve density. Existing parent tile gating remains in effect for its patches.
- With architecture clearance enabled, eligible generic static blockers can use supported explicit collision geometry; only positively classified architecture may use visual fallback. Expand compact decorative flora classification, preserving protected structures and explicit no-grass markers.
- Optional `fLawnmowerLegacyObjectPatchPadding` reduces excessive non-marker legacy patch padding; unresolved core blocker radii remain unchanged.
- Paired INI: tune 201 already-dense profiles to gap 40 and tighter position jitter, increase 65-degree base limits to 80 degrees, explicitly preserve existing patch spacing and inherited settings, retain sparse density of 99 profiles, and add five Ascadian Isles mixed-terrain overrides. No plugin-specific generator hardcoding.
- New coverage regression and synthetic ESP tests. Full-user-modlist visual and performance validation remains outstanding.

## 0.6.12 - architecture clearance (test candidate)

- Opt-in geometry-based clearance for existing fence, wall, door and building blockers; explicit collision preferred, static visible geometry used if no usable collision triangles exist.
- Compact root footprints; independent architecture-only patch padding; legacy fallback for unsupported models.
- Preserve existing tree, rock, organic flora and explicit no-grass policies and the 0.6.11 Unicode changes.

# Changelog

## 0.6.10 - 2026-11-09

### Fixed
- Recheck patch padding after position jitter, including legacy radius mode.
- Check every generated mesh choice after final rotation/scale against model-backed solid trees and rocks when the new option is enabled. Geometry-backed objects bypass origin-circle prechecks.
- Recognize terrain rocks omitted by the legacy table, including `terrain_rock_ai_12`.
- Index blocker influence across exterior CELL boundaries when DeepClean is enabled, including references in cells without LAND.

### Added
- Opt-in `bLawnmowerMeshClearance` (default 0, enabled in the paired INI) and optional `sLawnmowerOpenMWConfig`. GUI generation retains the exact imported configuration.
- Bounded STAT metadata resolution, classic BSA resource lookup and sequential NetImmerse 4.0.0.2 collision/visual geometry parsing. No new third-party dependency.
- Optional per-placement horizontal solid-clearance margins and once-per-model fallback diagnostics. Unsupported geometry uses explicitly logged legacy/point fallback; coverage is not silently claimed.

### Preserved and limits
- All 666 paired texture sections, dense grass, natural edges, flowers, saplings and organic/small-flora policy. Responsive 0.6.8 import remains in place.
- Classic static geometry only; missing explicit collision, unreliable animated generated bounds and unsupported records retain fallbacks. Open-shell containment is approximate. The inherited effective CELL reference override/deletion/move limitation remains open.
- This package requires fresh groundcover generation. It does not modify the installed ESP by itself or establish in-game results.

## 0.6.8 - 2026-11-09

### Fixed
- Move plugin-import preparation off the wxWidgets event thread so configuration reading, path resolution and load-order preparation do not freeze the window.
- Show import progress and stage text while work is running. Keep the displayed plugin list until a replacement is ready, and restore the controls after success or failure.
- Keep worker-owned import state separate from widgets and handle window closure without a worker accessing a destroyed frame.

### Distribution
- Include the matching complete project source as a separate source archive alongside the ready Windows GUI/CLI package.
- Preserve the 0.6.7 organic-plant, small-flora, tree and reference-scale behavior. This UI update does not require a new generation INI or change an existing grass ESP.

## 0.6.7 - 2026-11-09

### Added
- Added independent optional `fLawnmowerSmallFloraRadius` and `fLawnmowerSmallFloraPatchPadding` settings for recognized decorative bushes, shrubs, ferns, grass, saplings and bonsai. Each omitted setting preserves the object's existing treatment, including tree-specific settings where applicable. The paired dense-grass INI selects radius `16` and extra patch padding `0`.
- Added opt-in `bLawnmowerScaleDownVegetation` (default `0`). Vegetation clearance and its patch padding can shrink with a placed reference's `XSCL`; the effective multiplier is `min(clamp(scale, 0.5, 2), 1)`. Missing or invalid scale uses `1`. This never increases an existing circle or rescales structures, rocks or explicit no-grass blockers.
- Added regression coverage for independently omitted settings, protected IDs, placed-reference scale, final jitter and a plant beside actual vanilla decorative grass/bush records.

### Fixed
- An unrelated unidentified placeable record no longer disables all organic-plant exemptions. Ambiguous records conservatively invalidate the recovered candidate IDs only; malformed known-ID records still mask older definitions. Cross-type collision protection remains in force.
- Optional metadata strings use bounded record strings: a missing NUL terminator is accepted within the declared payload, and bytes after the first NUL are ignored. Required empty identities/models remain invalid for the plant exemption.
- Log small-flora and scale settings, and distinguish unidentified/ambiguous metadata diagnostics from per-object eligibility. These diagnostics do not establish the cause of every photographed clearing.

### Scope
- All 666 texture sections in the paired complete INI are preserved byte-for-byte. This update does not regenerate or replace an installed grass ESP by itself.
- Object cutting remains based on names and reference origins, without mesh footprints or vertical overlap. Effective CELL reference override/deletion/move resolution remains an open limitation; it is not repaired in this release.

## 0.6.6 - 2026-11-09

### Added
- Added global `fLawnmowerTreeRadius` (default `120`) and `fLawnmowerTreePatchPadding` (defaults to the effective `fLawnmowerPatchPadding`). This permits closer grass and flowers around recognized tree/parasol IDs while leaving the original object-radius tables and non-tree patch padding unchanged.
- Tree-only settings preserve skip precedence and exclude explicit rock, structural and no-grass ID collisions. Generic `ex_` and style prefixes alone do not disqualify a tree. Classification remains based on case-insensitive base-object IDs, not mesh geometry or reference scale.
- Explicit tree settings must be finite, nonnegative numbers. Zero radius retains the exact-origin rejection; it is not a blanket disable switch. Flower padding applies before position jitter, and the final tree-radius check still applies after jitter.
- Log the effective tree radius and tree patch padding. Added policy, configuration and synthetic generation regressions covering defaults, inherited padding, invalid values, protected objects, organic plants, and jittered placement.

## 0.6.5 - 2026-11-09

### Added
- Added opt-in global `bLawnmowerIgnoreOrganicPlants` (default `0`). Eligible organic plant containers no longer create lawnmower clearance in ordinary grass or flower patches; tree, rock, structural and no-grass classifications retain their previous radius.
- Added bounded optional CONT metadata parsing with case-insensitive load-order resolution. Deleted, nonorganic and malformed winning records remain negative evidence instead of exposing older organic definitions.
- Log the effective setting and number of cached plant references omitted from cutting.
- Added focused metadata/policy tests and synthetic plugin integration coverage. The policy is based on container metadata and names; it does not infer mesh dimensions, reference scale or script-only harvesting.

## 0.6.4 - 2026-06-04

### Fixed
- Made Lawnmower object cutting patch-aware. Patch/cluster candidates are now pre-cut with configurable padding so dense flower patches do not creep into no-grass rings around exterior objects.
- Added global INI switches `bLawnmowerPatches` and `fLawnmowerPatchPadding`.

## 0.6.3 - 2026-05-29

### Added
- Integrated Lawnmower-style object cutting during generation. Generated groundcover can now be skipped around exterior objects such as houses, doors, shrines, rocks, tents, flora, and `nograss_*` blocker refs using the Lawnmower radius tables.
- Added global INI switches `bLawnmower` and `bLawnmowerDeepClean`.

## 0.6.2 - 2026-04-05

### Added
- A setting for iZPositionModifier based on the selector (i.e. ground texture)

## 0.6.1 - 2026-03-21

### Added
- A setting for minimum allowed rotation from the vertical axis

### Fixed
- Allowed non-contiguous LTEX records to be loaded

## 0.6.0 - 2025-04-28

### Removed
- Removed the deprecated bSclRand and bPosRand configuration options

### Added
- Per placement properties for scale, rotation etc
- A setting for a maximum allowed rotation from the vertical axis

### Updated
- Generated STAT gids are now based on the mesh id to ensure no conflicts between mods

## 0.5.7 - 2025-03-20
### Fixed
- Fixed writing of unrelated record types (e.g. GMST) when using the Fix tool
- Fixed a crash caused by a configuration entry not having any placements. These configuration entries are now silently ignored when loading the configuration

## 0.5.6 - 2025-03-08
### Fixed
- Fixed error when loading .omwaddon that contain OpenMW specific record types

## 0.5.5 - 2025-03-03

### Added
- Support for setting the Morrowind location (rather than only inferring from the Windows registry)

### Fixed
- Improved error messages when loading corrupt/invalid mods

## 0.5.4 - 2025-03-02

### Fixed
- Removed usages of static offsets when using the Regenerate tool
- Various fixes for underwater groundcover
   - Support for LAND records which have no height or texture data
   - Correct default land height when there is no height data or LAND record

## 0.5.3 - 2024-08-02

### Fixed
- Removed use of static offsets when using the "Fix" tool to better support existing mods

## 0.5.2 - 2024-06-15

### Added
- Basic CLI (only supports generation) [[#1](https://github.com/Yacoby/mw-groundcover-generator/issues/1)]

### Fixed
- Bugfix to texture banning
- Support for existing grass mods that have MVRF subrecords

## 0.5.1 - 2024-05-01

### Added
- A guide on how to use the software

### Updated
- Updated how the "Regenerate" tool worked. It is now complex but should do a better job at regenerating the correct groundcover.

### Fixed
- Allowed exclusion offsets to be unset (previously an unset offset would crash the program)

## 0.5 - 2024-04-27

### Changed
- Banning placed objects from being near a texture now works correctly
- Change probabilities (iChanceX in the configuration) to be a weight. This means that they no longer need to sum to 100%

## 0.4 - 2024-04-24

### Added
- Tooling to fix existing floating groundcover
- Tooling to regenerate groundcover where land has changed
- UI fields are now saved and restored (for ease of testing)

### Fixed
- Placed objects are written to the correct CELL record in all cases

### Changed
- Program name from "MW Mesh Generator" to "Morrowind Groundcover Generator"
- ESM dependencies are added to generated files (for ease of testing)

### Removed
- Ubuntu build (as the Ubuntu GitHub runner has an old version of GCC which doesn't support modern language features)

## 0.3.3 - 2024-04-09

### Fixed
- Fixed coordinates in generated CELL records

## 0.3.2 - 2024-04-08

### Added
- Execution logs, which are written to `MWMeshGenLog.txt`

## 0.3.1 - 2024-04-08

### Fixed
- Correctly load textures when multiple files change the same land record
- Minor fixes to OpenMW resource resolution
- Performance

## 0.3 - 2024-04-06

### Changed
- Simplified configuration. Almost all configuration options now have sane defaults
- Deprecated `bPosRand` and `bSclRand`
- Removed z offset and id prefix from the UI and moved it to the config file
- No longer write `REGN`, `NAM5` to `CELL` records

### Removed
- Removed configuration options `sName`, `sRecType` and `sScript`
- Removed the Morrowind directory as a first class citizen. The option to set this is no longer present on the UI and
  instead the output path should set to the full path as it is no longer relative to the Morrowind directory path.

### Added
- Load order (i.e processing order) is now displayed in the UI
- First class OpenMW support
- Automated testing
  - Snapshot tests
  - Validation of existing mod configuration

### Fixed
- Crash (out of bounds memory access) when getting heights at a point
- Correctly sorts ESMs before ESPs
- Sort based on ESM dependencies as well as time


## 0.2 - 2024-03-29

### Added
- Added an option "bAlignObjectNormalToGround" (default true) which when set to false ("0") doesn't align the placed object to the angle of the terrain.
- Added error checking for common cases and support for displaying failures to users
- Allowed the dialog box to be resized to support differing font sizes etc
- Allow processing of cells further than 512 units from the origin
- Support for OS X (and probably Linux)
  - Ensuring all line endings are handled when reading ini files
  - Made path handling agnostic of separator
- Automated builds using github actions
- Use Steam and GOG registry keys to get the installation location

### Fixed
- Ini categories using the texture path and region (e.g. `[texuture.tga:region]`) now work correctly
- Use fixed size datatypes to allow building on a 64bit system (allowing greater RAM usage on 64bit systems)
- Improved performance by at least 30% by removing redundant lookups and copies
- Documentation to cover more details
- Various memory leaks have been addressed
- Simplified the code:
  - Load only required features from the datafiles which is intended to result in faster loading with less memory usage
  - Don't defer loading of LAND records. This simplification will increase memory usage when multiple data files are loaded
    (because we now load LAND records from all files, rather than just the latest file to touch the cell) but should result
    in improved performance and simpler code.

### Removed
- Any testing or support for 32 bit systems
- Windows XP is now unsupported due to the usage of [RegGetValueA](https://learn.microsoft.com/en-us/windows/win32/api/winreg/nf-winreg-reggetvaluea)
- Settings editor - as far as I know this wasn't used and as such isn't worth maintaining
