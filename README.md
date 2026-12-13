
# Morrowind Groundcover Generator  (aka MW Mesh Generator)


This program automatically places objects over the Morrowind landscape
with objects meshes being placed on specific ground textures. It also includes
functionality to update existing groundcover mods.

The motivation for this tool was to enable groundcover mods in Morrowind

## Custom 0.6.17 startup performance update

Import your OpenMW configuration before generating. The generator now keeps
`content=` world inputs separate from files registered only as `groundcover=`.
An installed previous grass plugin remains available as a Regenerate or Fix
target, but its millions of grass references are no longer loaded or indexed as
world scenery. A file also registered as `content=` remains a world input.
Roles follow the resolved file path; matching filenames alone never cause a
file to be omitted. The current output and a separately loaded repair target
are also excluded from world inputs by file identity.

Placements configured by object ID can still use STAT definitions from excluded
files, in the original input order. These definitions are read separately and
cannot override terrain, CELL references or world collision metadata. Mesh-path
placements skip excluded plugin payloads entirely. A manual plugin list retains
its world-input meaning unless an OpenMW configuration is explicitly selected.
CLI users can provide `--openmw-config path/to/openmw.cfg`. The existing INI
setting `sLawnmowerOpenMWConfig` also supplies this context when mesh clearance
is enabled; with that feature disabled, an unused resource-config setting
remains ignored. Automatic asset-configuration discovery does not silently
change input roles. Selected groundcover-only ESM dependencies are retained
for object-ID placement definitions, while output/target self-dependencies are
excluded.

The importer retains its existing flat configuration parser. If a selected
configuration uses role/provider features it cannot resolve fully, such as a
configuration chain, `data-local`, relative/token paths or unhandled syntax,
groundcover-role exclusion is disabled and the reason is logged. Selected
plugins remain world inputs in that case, while exact output/target exclusion
still applies. This conservative fallback preserves input coverage; the main
groundcover-skipping speedup requires a supported explicit configuration.

Object indexing also reuses classification and model lookup for repeated base
IDs and reads the existing reference list without copying each cell's objects.
The bounded cache is local to one generation. File reading avoids redundant
seeks at already-consumed record boundaries while retaining checked limits.
The log separates world loading, reference resolution and object indexing and
records excluded input counts.

Use the same paired INI. Density, supported static footprints, architecture
clearance, seed behavior, reference winner order and Pause/Resume/Stop remain
covered by the regression suite. Exact output is compared against 0.6.16 for
unchanged world inputs; the deliberate exclusion of groundcover world data is
compared against 0.6.16 world-only controls. Full installed-modlist timings and
in-game appearance still require a run with the user's actual content.

## Custom 0.6.16 performance update

This release retains the 0.6.15 placement settings and all earlier coverage,
static footprint, architecture, Unicode-path, reference-resolution and
Pause/Resume/Stop behavior. Use your current 0.6.15 INI unchanged.

The first run uses indexed terrain, cached weighted choices and patch shapes,
fast zero-distance texture bans, 512-unit object shortlists, per-model triangle
BVHs, and prepared object transforms. Final collision checks run in bounded
parallel batches when enough work exists; small batches remain serial. Random
choices and output ordering stay on one coordinator, so increasing worker
count does not intentionally move, remove, or thin the grass.

Parsed model caches verify the current resolved NIF bytes, including loose-file
and BSA winners. Completed source cells can also be reused on later Generate or
Regenerate runs. A cell checkpoint binds configuration, incoming random state,
source name/region, the relevant terrain and plugin-local texture palettes,
placement model bounds, and ordered nearby blockers and their geometry. Changed
inputs invalidate matching work. When an earlier change alters the random
sequence, later cells are recomputed until a valid matching checkpoint exists.
Reused chunks include placements jittered into neighboring destination cells.

The GUI's **Keep layout for faster repeats** option is on by default. The first
run chooses a random seed; later Generate and Regenerate runs reuse that seed,
including after a normal restart. The seed and preference are saved in the
tool's existing settings file before starting work. This makes checkpoint reuse
available during ordinary GUI use while retaining the chosen grass layout.
Clear the option when you want a new random layout. A new seed also means fresh
cell calculations; parsed model caches can still be reused. Command-line users
can retain the same layout with the existing `--seed` argument.

Caches are automatic. On Windows they live in
`%LOCALAPPDATA%\MWGroundcoverGenerator\Cache`, with a 2 GiB budget for cell
checkpoints. Missing, corrupt, unwritable or full caches cause normal fresh
calculation. Completed checkpoints may be reused after Stop; the destination
ESP is still replaced only after a successful transactional save. Cache writes
never enter the plugin commit phase. The log records phase times, worker
scheduling, cache hits and generated/reused cell counts. Fixed nonzero jitter
ranges also complete instead of entering the old random-distribution retry loop.

For diagnosis, `MWGC_WORKERS=1` forces serial clearance;
`MWGC_DISABLE_MODEL_CACHE=1` and `MWGC_DISABLE_CELL_CACHE=1` force fresh work.
These environment variables are optional developer controls. No command-line
configuration is required for normal GUI use.

The optimization is checked with complete ESP byte comparisons for the same
seed and input against the
exact 0.6.15 source, dedicated geometry/terrain/caching/concurrency tests, and
cache-invalidating input mutations. Synthetic timings do not predict the
runtime of a specific full modlist. No reduction of density, view distance,
root margins or supported geometry checks is used as a speed shortcut.

## Custom 0.6.15 static footprint clearance

Enable the following in `[global]` along with `bLawnmowerMeshClearance=1`:

```ini
bLawnmowerStaticFootprint=1
fLawnmowerStaticFootprintPadding=12
```

The paired INI changes only these two settings. The option is off in old INIs that omit it. Recognized rocks and compact solid statics (rubble, pillars, menhirs, statues, Dwemer blocks) use a transformed footprint based on supported visible geometry and explicit collision, if available. This is not a bounding-box or radius shrink: a vertical prism around the generated root is tested against actual triangles, including overhangs. The root margin is combined with explicit per-placement safety margins, not stacked with the old patch halo. Cross-cell indexing is enabled whenever footprint mode and mesh clearance are active. Grass blades can overlap a rock edge visually even with the root outside the padded footprint. Missing, unsupported or incomplete meshes retain conservative fallbacks and emit diagnostics; their exact visible footprints are not established. Architecture and tree rules and explicit no-grass markers remain unchanged. No change to density or grass meshes.

Run `tests/static_footprint_smoke.py <path-to-MWGroundcoverArchitectureSmoke>` to generate and inspect synthetic ESPs. Full regeneration with the new executable and paired INI is required. The existing Pause/Resume/Stop behavior is retained.

## Custom 0.6.13 coverage update

Use the paired 0.6.13 INI and generate a fresh plugin, not an incremental update. The new reference resolver applies valid TES3 reference overrides, deletions and paired cross-cell move records in load order. A local master slot is translated through the current file's MAST list, not the global plugin index. Malformed master slots stay isolated; this is content-file resolution, not savegame or runtime script state.

For a gap above 512 the default per-tile acceptance is now `512 / iGap`, rather than its complement. `fSparseTileChance` (0..1) explicitly overrides that probability. `fPatchSparseTileChanceN` does the same for a patch group; the parent gate still applies to the entire tile. The paired INI deliberately preserves the old effective acceptance on every sparse section, apart from an explicitly scoped mixed-dirt override.

`fLawnmowerLegacyObjectPatchPadding` is optional; the paired INI sets 32. Explicit no-grass markers retain the global margin. Generic geometry uses supported explicit collision only, and missing/unsupported models retain their legacy core radii. No change to the Unicode asset lookup or architecture-specific visible geometry policy.

The new config/classification test target is `MWGroundcoverCoverageTest`. It accepts the paired INI as an optional argument. The synthetic `tests/coverage_generator_smoke.py` script accepts the path to `MWGroundcoverArchitectureSmoke` and tests reference winners and sparse base/patch placement end to end.

## Installation

### Custom Windows distribution

This source archive matches the custom 0.6.17 Windows GUI/CLI package. It
includes the accepted coverage and final-position solid-footprint changes,
Pause/Resume/Stop, and the performance update described above.
The upstream release links below describe the original project; they are not
the custom 0.6.17 download.

Use the separately supplied ready Windows package to run the tool. To build
locally, keep this archive's CMake files, source, tests and dependency manifest
together, and use your existing dependency installation. Third-party dependency
source trees, including the vcpkg submodule, are not bundled in this archive.

- Download the binary from either:
  - [GitHub](https://github.com/Yacoby/mw-groundcover-generator/releases/latest)
  - [Nexus Mods](https://www.nexusmods.com/morrowind/mods/23065)
- Extract the files to any location
- Run `MWGroundcoverGenerator`

## Using the software

See the User Guide (in the docs directory) for a user guide.

## Solid trees and rocks (custom 0.6.10)

The paired INI enables model-based clearance and cross-cell checks:

```ini
[global]
bLawnmowerMeshClearance=1
bLawnmowerDeepClean=1
```

Import from OpenMW before generating. The imported configuration path is retained
with the plugin list and used to resolve models. For a manual/CLI load order, set
`sLawnmowerOpenMWConfig` to your actual `openmw.cfg`; a relative path is resolved
beside the generation INI. With neither path supplied, the usual configuration
locations are searched for asset resolution only. An unavailable configuration stops generation with an
error instead of silently pretending mesh clearance ran.

Recognized solid STAT trees and rocks use explicit collision geometry from their
winning model. This replaces their origin circles, follows the reference's full
position, rotation and effective scale, and checks the generated mesh's visible
bounds after jitter, rotation and scale. It covers both weighted base choices and
flower patches. `terrain_rock_ai_12` and other positively recognized terrain rocks
can now participate even when the older radius table omitted them. Small-flora
radii and qualifying organic-plant exemptions retain their existing rules.

Loose files override archives; later data directories and later fallback archives
have precedence. Classic Morrowind BSA and supported NetImmerse 4.0.0.2 records
are read directly. The resolver supports relative paths, ordinary `config=`
directory chains, `data-local`, and `replace=data` / `replace=fallback-archive`.
Engine-specific `?token?` paths and `replace=config` are rejected explicitly.
Implicit engine installation/global settings are not reconstructed: select the
configuration containing your resource entries or its explicit config chain.

Missing, malformed, unsupported or collision-less solid models retain radius
fallbacks, with a diagnostic identifying the object/model. Unreliable generated
bounds (for example animated or billboard geometry) fall back to the placement
origin and any explicit margin. Those fallbacks do not establish full mesh
coverage. Parsed source paths, fallback reasons and totals are written to
`MWGroundcoverGenLog.txt`. The reader tests triangle contact and interior
containment per collision shape; interior tests for uncapped meshes are a
conservative approximation, not a reconstruction of an unseen closed volume.

Optional `fSolidClearanceN` adds a horizontal margin to base placement N;
`fPatchSolidClearanceM_N` does the same for placement N of patch M. The fallbacks
are `fSolidClearance` for a selector and `fPatchSolidClearanceM` for a patch.
Values default to zero, must be finite and nonnegative, and scale with the
placed mesh. The larger of this margin and applicable flower padding is used.
Small decorative flora do not gain this extra margin. The supplied dense-grass
INI does not add these optional margins or change any texture-section values.

Flower padding is now retained at the final jittered position even in legacy
radius mode. Mesh-backed trees/rocks bypass the old pre-jitter circle check.
With DeepClean enabled, an influence index includes nearby references from
exterior CELLs without LAND and covers their actual reach across cell boundaries.

Generate a fresh grass plugin to apply these changes; an unchanged-landscape
"regenerate only changed cells" pass can leave old intersecting placements in
place. Keep the same grass assets and use the paired INI. This release preserves
the responsive 0.6.8 import UI, existing texture mappings, edge blending, density,
flowers and saplings. Since 0.6.13, valid CELL reference overrides, deletions and
paired cross-cell moves are resolved in load order as described above.
Actual in-game appearance and performance must be checked on the user's build.

## Grass beneath organic plants (custom 0.6.7)

The optional setting below lets eligible organic plant containers stop cutting a
bare circle into generated grass. Add it to the existing `[global]` section:

```ini
bLawnmowerIgnoreOrganicPlants=1
```

The default is `0`, preserving the previous lawnmower behavior. The option only
applies while `bLawnmower` is enabled. It uses the last loaded `CONT` definition
for each case-insensitive object ID, checks its Organic flag, and requires a
`flora` or `plant` ID that would otherwise receive the existing small-object
radius. Tree, parasol, rock, structure and no-grass identifiers in either the ID
or model keep their existing clearance. The rule applies to ordinary grass and
the padded flower-patch check because qualifying plant references are omitted
from their shared blocker cache.

This is a conservative container/name rule. It does not inspect mesh dimensions,
reference scale, scripts or harvesting state. Script-only activators, nonorganic
flora and uncertain records retain their old clearance. Later deleted,
nonorganic or malformed container definitions cannot fall back to an older
organic definition. IDs also defined in another placeable object type retain
clearance regardless of order; the generator does not guess cross-type engine
precedence. Since 0.6.7, unrelated unidentifiable records do not disable the
exemption globally. Ambiguous records conservatively invalidate their recovered
candidate IDs only. Bounded strings may omit a NUL terminator; bytes after the
first NUL are ignored. Empty required IDs and models remain invalid. Metadata
diagnostics are logged separately from eligible-reference counts.

The log includes `lawnmowerIgnoreOrganicPlants` in the loaded configuration,
`ignoreOrganicPlants` in the lawnmower startup line, and a total of omitted cached
plant references. That count refers to input references, not necessarily unique
in-game objects. Regenerate the groundcover to apply the change. Other texture,
height, slope and object restrictions remain in force.

### Small decorative vegetation (custom 0.6.7)

The paired complete INI adds independent `fLawnmowerSmallFloraRadius=16` and
`fLawnmowerSmallFloraPatchPadding=0` settings for eligible decorative bushes,
grass, ferns, shrubs, saplings and bonsai. Either omitted key inherits that
object's previous rule, including existing tree settings. Protected structures,
rocks and no-grass IDs retain their rules. This closes an overlap case where
a nearby decorative object can exclude grass beneath an exempt plant.

`bLawnmowerScaleDownVegetation=1` optionally shrinks vegetation clearance
and patch padding for placed references below scale 1; larger scales never
enlarge the circles. Its default is 0. See [the User Guide](docs/UserGuide.md)
for matching rules, scale handling and known reference-cache limitations.

### Focused organic-plant tests

The normal Boost suite includes the production metadata parser/policy tests and
synthetic plugin integration tests. A standard-library-only harness can also be
built from the source directory without Boost, wxWidgets or spdlog:

```sh
g++ -std=c++20 -Wall -Wextra -Wpedantic -Werror -O2 -I src tests/native/OrganicPlantTests.cpp src/esp/ContainerMetadata.cpp src/logic/Lawnmower.cpp -o organic_plant_tests
./organic_plant_tests
```

The native harness exercises the actual bounded payload parser and production
classification code; it does not replace the full GUI/CLI build or generation
integration tests.

## Building from source

This uses [vcpkg](https://vcpkg.io/) for dependency management, vckpg is a submodule of this repository (so ensure the submodule is checked out prior to running the below commands)

To build:
```shell
mkdir build
cd build
cmake -DCMAKE_TOOLCHAIN_FILE=../vcpkg/scripts/buildsystems/vcpkg.cmake ..
ninja
```

To run the tests:
```shell
make MWGroundcoverGeneratorTests
CTEST_OUTPUT_ON_FAILURE=1 ninja test
```

### UI

The UI is built using wxFormBuilder. The project file is `src/gui/Grass.fbp`

## Thanks
Feedback and testing:
- Vality7
- PirateLord
- zackg

Grass configurations used for testing:
- [Aesthesia Groundcover](https://www.nexusmods.com/morrowind/mods/46377)
- [Remiros' Groundcover](https://nexusmods.com/morrowind/mods/46733)
