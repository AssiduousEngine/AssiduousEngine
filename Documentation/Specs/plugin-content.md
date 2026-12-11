# Plugin content

> PROPOSED 2026-12-09, amended the same day after a review and a read of how Traktor links its
> engine content into a project, and again on 2026-12-10 after a second review and the user's
> ruling that nothing reads file permissions. Work began 2026-12-10 on the branch `plugin-content`,
> cut from dev at the user's word; steps 1 to 9 are built, and step 10's documents written. Facts are from master
> at fc8ac7c68, read and not run, and from Traktor at c3e3207. The physics and audio plugin
> branches are not on master yet; where they change a fact below it is said.

A plugin today is code and a manifest. Anything else it needs lives in the engine's own data
folders or does not exist. This plan lets a package carry its own content, so a plugin is whole in
its folder: enabled, its content is there; left off, none of it ships.

## What "content" means here

Two different things, with different machinery.

1. **Data files.** Files read by path through the data mount: shaders, editor markup, style
   sheets, icons, code language definitions. Every host reads them through one mount of the data
   root (`DefaultApplicationImpl.cpp:193-212`).
2. **Assets.** Records with ids in a content database, cooked, and referenced by a game: a
   material, a texture, a prefab, a GUI document, a sound. A project holds these in `Content/`,
   `Sources/` and `Cooked/` (`Editor.Project/Project.cppm:9-18`).

## Where things stand

- A package is `Plugin.xml` and its part folders only. None of the eight packages under
  `Code/Plugins/` holds a data or content folder.
- The manifest has an id, versions, dependencies, slots, parts and platforms with `deploy` files
  (`Runtime/PluginManifest.cppm:217-224`). It has no word for content.
- Plugin data files sit in the engine's folders, read by name:
  - Shaders in `Data/Engine/Shaders`: `particle*.hlsl`, `particletrail*.hlsl`, `terrain*.hlsl`,
    `imgui.*.hlsl` (twelve files). `ShaderSystemHost` reads one folder, `Engine/Shaders`, or its
    pack (`Shaders.System/ShaderSystemHost.cppm:11-21`, `:52-58`).
  - Editor markup in `Data/Editor`: `Dialogue/CastPage.xml`, `Dialogue/AssetsPage.xml`,
    `Dialogue/DialoguePage.xml`, `ParticleEffectPage.xml`, loaded by path from the plugin's Editor
    part (`Dialogue.Editor/DialoguePages.cppm:111`, `:128`, `:145`;
    `Particles.Editor/ParticleEffectPage.cppm:75`).
  - Icons in `Data/Editor/Icons/Types` for particles, terrain, vegetation and navigation (and
    audio and physics, which become plugins on their branches).
  - Code language definitions in `Data/Editor/Code`: `angelscript.xml`, `csharp.xml`, `luau.xml`,
    `dialogue.xml`. (`css.xml`, `hlsl.xml` and `xml.xml` are the editor's own.)
- The engine ships no assets of its own. `Data/Engine` holds `Fonts` and `Shaders` and nothing
  else, so there is no engine content database to copy the design from.
- **An official plugin's package folder exists only in a source checkout.** Its manifest is
  compiled into each host (the generated `<target>_PluginRegistry.cpp` embeds every `Plugin.xml`).
  The `<binary>.plugins` list beside a binary names source-tree paths
  (`.../Code/Plugins/Dialogue`), which export templates read. The editor distribution
  (`scripts/build-editor-dist.sh:126-131`) copies `Data/Engine`, `Data/Editor`, `Data/Branding`
  and `Data/Templates`, and no package folder. A project's own packages, under
  `<project>/Plugins/`, are on disk wherever the project is.
- There is no build data root. Every host finds the data root by walking up from its executable,
  then from the working directory, to a `Data/` holding `.dataroot` (`VFS/DataRoot.cppm:43-80`):
  in a checkout that is the checkout's own `Data/`. No CMake file copies or stages `Data/`; the
  suites read it through `TEST_SOURCE_DIR` and the web samples preload from the source `Data/`.
- An editor distribution marks its shaders with `Engine/Shaders/.pack-first` (start from the
  pack), and nothing marks the distribution as such.
- A content database reads and writes through one file system mount, by paths relative to it
  (`Content/ContentModule.cppm:535-580`); its groups are that mount's folders.
- `foundation.vfs` has no file system that lays folders over one another or links one into
  another. `VirtualFileSystem` routes by scheme (`project://...`) to one backend each
  (`VFS/VirtualFileSystem.cppm`).
- A project's resources are read through `LayeredContentDatabase`: the cooked database first, the
  sources beneath for record types that are never cooked (`Content/ContentModule.cppm:621-678`).
- `CookDriver` takes one source database, one cooked database and one sources mount
  (`Pipeline.Cook/CookDriver.cppm:235-238`). `PlanFor` already plans from roots: it returns the
  roots and their whole dependency closure as `reachable`, which export pruning ships
  (`CookDriver.cppm:203-205`). The editor's continuous cook plans the whole project
  (`driver->Plan(force)`, `Editor.Project/CookServiceImpl.cpp:137`); `PlanFor` serves only its
  narrower requests (`:182`).
- An export packs the cooked products and scenes into one `Content.pak`, optionally pruned to what
  the entry points reach (`Editor.Project/Export.cppm:6-16`, `:55-62`). A plugin's `deploy` files
  are staged under `plugins/<id>/` (`ExportTemplate.cppm:41-42`). The export cooks its own shader
  pack from the data root (`ExportImpl.cpp:211-242`).
- The web player fetches `Data/.dataroot` and `Data/Engine/Shaders/shaders.dpak`, and no shader
  file one by one (`Engine.Player/WebMain.cpp:278-279`).
- The archived systems-as-plugins spec left this open as G7, "plugin shaders", optional
  (`Archive/systems-as-plugins-history.md:152-154`; `Plans/backlog-next.md:616`).

## How Traktor does it

Read at c3e3207, for the asset half.

- A project has two databases, named in its `.workspace`: `Editor.SourceDatabase` (`data/Source`)
  and `Editor.OutputDatabase` (`data/Output`). There is no separate system database.
- The engine's content is linked into the project's source database. Every project template
  carries `data/Source/System.xgl`, a `traktor.db.LocalFileLink` naming
  `$(TRAKTOR_HOME)/data/Source/System`. Listing a folder, the file database turns an `.xgl` into a
  child group over the linked folder, flagged `GfLink`, and an `.xil` into one linked instance
  (`Database/Local/LocalGroup.cpp:115-135`). Any number of links may be dropped into any group.
- The linked content is editable. `GfLink` only makes the browser show the link's own name in
  bold and refuse to rename it (`Editor/App/DatabaseView.cpp:1232-1237`); the groups and
  instances inside are ordinary, so an edit from any project writes into the engine's
  `data/Source/System`. This is how Traktor's own content is authored.
- Read-only comes from the files: an instance is read-only when its file is read-only on disk
  (`Database/Local/DefaultFileStore.cpp:36`) or not checked out under Perforce.
- One system tree serves every module: `data/Source/System` holds Shaders, Terrain, Weather,
  Spray, UiKit and more, about 1,300 instances in 24 MB. Shaders are assets there, not loose data
  files.
- A build starts from the project's `Editor.RootInstances` and builds what they reach
  (`Editor/App/EditorForm.cpp:1887-1896`): every project links all the system content and builds
  only what it uses.

What this design takes from it: a plugin's content is linked into the project's one source
database rather than opened as a database of its own, official content is edited through the link
in a source checkout, and only what a project reaches is cooked. What it does not take: shaders
stay data files here, the links come from the enabled plugins rather than from files in the
project, and read-only is the host's to say, never read from file attributes, which do not carry
across platforms, archives and copies.

## Design

### Package layout

```
<package>/Plugin.xml
<package>/<Name>.<Part>/...       code, as today
<package>/Data/Engine/...         data files a game needs (Shaders/)
<package>/Data/Editor/...         data files only the editor needs
<package>/Content/                the plugin's source assets (.xasset)
<package>/Sources/                raw files its assets import from
```

The same layout serves an official plugin under `Code/Plugins/<Name>/` and a project's package
under `<project>/Plugins/<Name>/`. A folder that is absent means the plugin has none of that kind;
the manifest gains no field.

### Data files

- **Laid over the data root at runtime, wherever the package folder is on disk.** Each host lays
  the `Data/` of every plugin it has a folder for over the data root with a layered mount: in a
  source checkout the official packages, found through the `<binary>.plugins` list; and an enabled
  project package under `<project>/Plugins/`. `Editor/Dialogue/CastPage.xml` stays that path after
  the file moves into the Dialogue package, so no call site changes. A path two packages, or a
  package and the data root, both hold is refused at load, naming both, and a test over the
  official packages keeps the tree free of such clashes. Nothing shadows anything.
- **Staged only where a tree is already copied.** An official package's folder does not exist in a
  distribution, an export or the web, so the steps that copy a tree take its files: the editor
  distribution script copies each official package's `Data/` into `Data/Plugins/<id>/Data/` and the
  distribution's host lays them over as a checkout's does; an export's shader pack and the web dist
  take the shaders of the plugins the project enables on the platform.
- Shaders: the dev provider reads `Engine/Shaders` through the mount, so hot reload reads the real
  file in the package, for an official plugin and a project's alike. Which shaders belong to which
  plugin is the folder they are in.
- `Data/Editor` of a package is never staged into an export.

### Assets

- **A link, not a database.** An enabled plugin's `Content/` is linked into the project's sources
  database as the group `Plugins/<id>`, and its `Sources/` into the project's sources mount at the
  same path. The link lives in the file system under the database: the mount routes
  `Plugins/<id>/...` to the package's folder. The database scans, reads and writes through its
  mount as today, so lookup by id and by path, the resource view and the cook all see one source
  database; `LayeredContentDatabase` keeps its two layers.
- **The links come from the project's plugin list.** Enabling a plugin links its content and
  turning it off unlinks it; there is no link file to commit. An official plugin's folder is found
  as the build recorded it (the `.plugins` list, or the editor distribution's copy); a project
  package's under `<project>/Plugins/`.
- **Read-only is the host's to say, never the file's.** Nothing reads file permissions: they do
  not survive an archive extracted on another system or a copied install. The host makes each link
  read-only or not when it makes it:
  - An official plugin's link is editable in a source checkout and read-only in a distribution. A
    distribution is known by a marker the distribution script writes beside `.dataroot`
    (`Data/.distribution`). In a checkout an official plugin's content is edited from any project
    that enables it, and the edit writes into the package under `Code/Plugins/`; that is how
    official content is authored.
  - A project package's link is always editable, as the project's own content is.
  The mount refuses a write through a read-only link, the content database passes the refusal on,
  and the editor and MCP say so.
- **Where official content is in a distribution.** The editor distribution script copies each
  official package's `Content/` and `Sources/` to `Data/Plugins/<id>/Content` and
  `Data/Plugins/<id>/Sources`, which the distribution's host links as a checkout's links
  `Code/Plugins/<Name>/`.
- **The link's own group is fixed.** `Plugins/` and each `Plugins/<id>` cannot be renamed, moved,
  deleted or created by hand; the asset browser shows them as links. A project whose own content
  has a root group named `Plugins` cannot enable a plugin with content: the enable is refused,
  saying the group must be renamed first. Nothing on disk is moved for the user.
- **Clashes.** An id held by two plugins, or by a plugin and the project, is reported by the
  project health check, naming both; the project's record answers, then the plugins' in load
  order. A plugin asset may refer to its own assets and to those of plugins it depends on; a
  reference to any other is reported by the health check.

### Cooking

- Plugin assets cook in the project's cook, into the project's `Cooked/`: one driver, one source
  database, one cache, and the project's platform and quality settings apply to them as to its own.
- **Only what the project reaches cooks.** The plan treats the project's own records as roots and
  takes their closure through `PlanFor`; a plugin asset outside it is not cooked. A plugin asset the
  editor shows (its page, a picker's preview, a thumbnail) is cooked when first shown, as a reached
  one is.
- **This changes the editor's continuous cook.** It plans the whole project today; it must instead
  plan from the project's records, keep the reached set as it goes rather than walking every
  reference on each cook, and take requests to cook a plugin asset when one is shown. That is the
  largest part of the cooking step, though far smaller than a second database in the driver.
- A plugin asset's cook key takes in the plugin's version, and for an official plugin the engine
  version too, so an updated plugin cooks again.
- Official plugins' content is swept for outside changes only in a source checkout, where it is
  editable; a project's own package is swept as its `Content/` is.

### Export and the player

- Plugin products go into `Content.pak` with the project's, whether or not the preset prunes: a
  plugin asset ships only when something reaches it or it is flagged (Always Export names a guid,
  which a plugin's asset has as any other). The dist needs no second pak.
- A player run from a project folder links the enabled plugins' content into its sources mount as
  the editor does, beside `Content/` and `Cooked/` (`Engine.Player/PlayerApplication.h:112-137`).
- A reference to an asset of a plugin that is off or absent stays as written and resolves to
  nothing, as a component of an absent plugin does. The health check lists such references.

## Decisions for the user

Each has a recommendation; the design above assumes it.

1. **Scope.** Data files only, or assets too? *Recommended: both, data files first.* Data files
   close a known gap and move files that exist. Assets are new machinery with no user yet.
2. **Referenced or copied.** A game refers to a plugin's assets in place, or enabling a plugin
   copies them into the project. *Recommended: in place, through the link.* They update with the
   plugin and are never duplicated. "Copy to project" can be an editor action later.
3. **Where plugin assets cook.** In each project's cook, or once, shipped cooked beside the plugin.
   *Recommended: in the project's cook.* Formats and quality are the project's choice per
   platform, and a released editor ships no cooked data per platform.
4. **Path of a plugin's assets.** *Recommended: the link group `Plugins/<id>/`.*
5. **Editing.** *Decided (user, 2026-12-10): read-only is the host's, no file permission check.*
   Official content is editable in a source checkout and read-only in a distribution; a project
   package's is editable.
6. **Official plugin data files.** Staged at build, or laid over at runtime? *Recommended: laid
   over at runtime in a checkout, staged where a tree is already copied.* There is no build data
   root to stage into, and the real file in the package is what hot reload reads.
7. **Scripts as plugin content.** A plugin carrying script files a game imports needs each
   language's import paths to know the link root. *Recommended: not in this work; say so in the
   authoring document.*

## Order of work

Each step is a commit or a few, with its tests, on the branch `plugin-content`, cut from dev (where
audio and physics are plugins already). Step 3's staging lands before step 2's move: the editor
distribution, the web build and the export's shader pack read `Data/Engine/Shaders` and
`Data/Editor` as folders, so moving the files first would leave them out there.

1. **Plugin data laid over at runtime.** The layered mount, refusing a path two places hold; each
   host lays over the official packages' `Data/` in a checkout (from `<binary>.plugins`) and an
   enabled project package's. Tests: a file found by the engine's path; a duplicate refused by
   name; the package turned off, its files gone; the official packages holding no path twice.
2. **Move the files.** Particle, terrain and Imgui shaders; the Dialogue and particle pages; the
   plugins' icons; the three languages' and Dialogue's code definitions. Audio's and physics' move
   with their branches once merged. A test that `Data/Engine` and `Data/Editor` in the tree hold no
   file a plugin's part loads.
3. **Staged where a tree is copied.** The editor distribution copies each official package's
   `Data/` to `Data/Plugins/<id>/Data` and writes `Data/.distribution`; the export's shader pack and
   the web dist take only the enabled plugins' shaders. Tests: a plugin shader in the pack when
   enabled and absent when not; a distribution's host finding a plugin's file by the engine's path.
4. **Linked folders in a mount.** A native file system routes a sub-path to another folder, and a
   link made read-only refuses writes. Tests: read, write, enumerate and rename through a link; a
   write through a read-only link refused; the link removed, its files gone from the mount.
5. **Plugin content in the project.** The enabled plugins' `Content/` and `Sources/` linked at
   `Plugins/<id>`, read-only in a distribution; the fixed link groups; enabling refused while the
   project has its own `Plugins` group; the health check's clashes and references. Tests: a plugin
   record read by id and by path; an edit written into the package through an editable link and
   refused through a read-only one; the enable refused, naming the group; the plugin turned off,
   its records gone.
6. **Cook.** The continuous cook planned from the project's records, keeping the reached set;
   plugin assets outside it left uncooked and cooked when first shown; the plugin's version in the
   key. Tests: reached and unreached assets, one cooked when shown, a version change cooking
   again, the plugin turned off.
7. **Editor.** The browser shows the link groups, each with an icon of its own (the user,
   2026-12-10), so a linked group is told from a project's own at a glance; pickers offer plugin
   assets; thumbnails; read-only refusals said. MCP: asset listings say which plugin a record is from.
8. **Export, player and distribution.** Reached plugin products in the pak; the folder-run player
   links the content; the editor distribution copies official content to `Data/Plugins/<id>/`, linked
   read-only there; unresolved
   references kept and reported. Tests: an export with a plugin asset reached, one with none, one
   with the plugin off.
9. **First real use.** One official plugin ships an asset a sample uses. Dialogue's default
   conversation box (a GUI document and its sheet), used by Millbrook, is the candidate, authored
   in a source checkout through the link.
10. **Documents.** The plugin authoring guide, `McpGuide.md` where a tool changed, `CHANGELOG.md`,
    the weekly. Then the other lanes and the Android build.

Steps 1 to 3 stand alone and can be released without 4 to 9.

## Risks

- **Clashing data paths are found at load, not at build.** Two packages holding one path is a
  load-time refusal; the test over the official packages catches it for them before a release, and a
  project package's clash is the user's to fix when it is reported.
- **Editing official content by accident.** In a source checkout an edit made while working on a
  game lands in the engine's tree. The browser marks the link groups, and the change shows in the
  engine's git status like any other.
- **Read-only refusals.** Every editor and MCP operation that changes a record must report a
  refused write rather than lose it; one that ignores the status loses the edit silently.
- **Cook cache.** A plugin updated in place with its version unchanged would leave stale products;
  for official plugins the engine version stands in the key as well.
- **The reached set.** Keeping it current in the editor's incremental cook is new; an asset that
  falls out of reach keeps its product until the next export prunes.
- **Reload Project Plugins.** A project package's link must be removed and made again with its
  code, with resources that came from it released first.
