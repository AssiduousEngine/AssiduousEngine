# Export Reachability

> Status: CURRENT
> Verified: 2026-11-15 @ c18ee48f5
> Track: [[settings-and-export-track]]

Pruning a dist to what the game actually needs: with `ExportPreset::pruneToReachable` on (opt-in,
default off = pack everything), a dist ships only the CLOSURE of its entry points instead of the
whole cooked dir. Phases 1 + 2 shipped. Overview: `Documentation/Systems/export.md`.

## Phase 1 - mechanics (shipped)

`pruneToReachable` seeds roots (`CollectExportRoots`) from `defaultSceneId`, the startup script's own
asset, and every asset the manifest's settings name (`ManifestDefault`: the input map, the bus
layout, the UI fonts and sheets, the loading document, the quality levels, through
`engine::project::ForEachSettingAsset`), and every asset the settings of the plugins the export
loaded name, for each plugin the project enables on the preset's platform (the dialogue's cast,
through `ForEachPluginSettingAsset`); a `SceneReferenceScanner` bridges the scene->asset edges the
`CookDriver`'s plan cannot see; the closure (`ExpandReachableRoots`, then `CookReachable` over `CookDriver::PlanFor`) drives BOTH cook
and pack, and applies to every content variant pak; an `export-report.txt` (`FormatPruningReport`:
kept roots + reasons, dropped list) is written beside the dist (an Android export keeps it beside the
app, not inside it). Proven on a real project: 139 MB vs 719 MB,
179 unreferenced instances dropped.

The CLI (`Tools.Export`) supplies the scanner (`engine::ScanSceneReferences` from `Engine.Composition`:
loads a scene over the manager set, `CollectUnresolved`, reads parked prefab instances). The EDITOR prunes too, via a main-thread pre-scan:
the scanner must LOAD scenes to enumerate refs, but the editor runs export on the editor task pool's build lane
background thread where scene loading is not safe; so a `SceneRefScanner` hook on `EditorContext` (set by
the scene editor's services over the same `engine::ScanSceneReferences`) is driven on the MAIN
thread up front, and the precomputed reachable-root guid set is passed into the background job.

## Phase 2 - Always Export (shipped)

A project-level `ExportRootsSet` (`:export_roots` partition): flagged instance GUIDs (rename/move-proof)
+ flagged group PATHS (subtree-as-root, dynamic membership), persisted as a committable
`export_roots.xml` beside the project (mirroring `export_presets.xml`), loaded by `EditorProject::Open`,
CLI-loadable (`LoadExportRoots` / `SaveExportRoots`). `CollectExportRoots` appends `Flag` (instances) + `Group` (every instance under a flagged
subtree via `CollectGroupInstances`) roots, deduped by guid (highest-priority reason wins). Editor UX:
the Assets panel's context menus toggle "Always Export" (an asset) and "Always Export Its Contents" (a
group), saved immediately with a notice; a flagged asset shows a mark in its tile's corner, or a
highlighted icon in its own column of the list.

## A plugin's content (shipped)

A plugin's assets (its `Content/`, linked into the project as `Plugins/<id>`) ship only where the
game reaches them or they are flagged, whether or not the preset prunes. A preset that does not
prune, in a project with plugin content, takes the same closure from different roots
(`ContentRoots`): every record of the project's own (`Own`) and the roots above, so all of the
project's content ships and a plugin's only when something reaches it. Its scene edges are found
where scenes load: the editor's main thread passes them to the job (`ExportPlugins::contentReach`),
the CLI scans them inline. With neither, nothing is dropped: the plugins' content ships whole, and
the log says so. A product whose source is gone (the plugin turned off, before a cook swept it)
never ships; a reference to it is kept as written and resolves to nothing, as a component of an
absent plugin does.

## Deferred

- **Phase 3 - typed `AssetRef<T>`** (literal reference edges the scanner reads directly instead of a
  bridging scan). Not built (no `AssetRef` type exists).
- **Phase 4 - the script-load lint** (a STRETCH goal, user-prioritized 2026-07-20): a LANGUAGE-NEUTRAL
  safety lint over genuinely-dynamic `Load` calls that survive - warn that a dynamically-loaded asset is
  not in the closure, escalatable warn->error in shipping mode. Must be backend-agnostic (AngelScript +
  Luau), behind a per-language cook hook. Not built. Explicit "Always Export" is the real
  answer; the lint is a convenience that catches misses.
- **Phase 5 - runtime capture** ("loaded but not in closure" diagnostics from a running build). Not
  built.
- **Minor UI follow-ups**: an undoable Always-Export toggle command (immediate-save mirrors favorites
  today), an Export-Roots audit panel (the pruning report + marks already give auditability), a mark
  on a flagged group in the group tree, and a future "Never Export" flag.
