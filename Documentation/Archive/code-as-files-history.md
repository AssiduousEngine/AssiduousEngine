# Code as files

> ARCHIVED 2026-12-23. All five steps built and merged to master 2026-12-23 (to 2a3a061f9), every
> lane green. Non-authoritative: the spec as approved, kept as the record of what was built and
> why; the code has moved on since.

**Status:** APPROVED 2026-12-21 (the design and its three decisions); built 2026-12-23 on the
`code-as-files` branch, all five steps.

## The problem

A project's code is content as well as code. Every script under `Code/` (Luau, AngelScript, C#)
is adopted as an asset (`EditorProject::AdoptNewCode`): a `ScriptClassAsset` whose envelope lives
in a content group under `Content/`, so each script is kept twice. A C# project has a
`ScriptAssemblyAsset`, and a native behavior a `NativeBehaviorAsset` that holds only its class
name. Scenes, prefabs, a scene's own behavior, the run behavior, the `addBehavior` script call and
the MCP tools refer to a behavior by the asset's guid, and hot reload swaps the cooked class under
that guid.

The guid gives less than it seems:

- **A rename outside the editor forks it.** A script renamed or moved on disk leaves its asset
  finding its file missing, and the new path is adopted as a new asset with a new guid; every
  scene naming the old one is left dangling, and nothing says so.
- **A rename inside the editor does not rename the file**, and a group's rename moves code files
  to follow the group, so the content tree decides where code lives.
- **The managed host keys C# classes by their short name**, so two classes alike in different
  namespaces collide.

## The design

Code is code: files under `Code/` and `Plugins/`, built or compiled by their languages, and named
where it is used by what it is. Content stays as it is.

### A behavior is named by a key that says what it is

- **A script file** (Luau, AngelScript): its path within `Code/`, `Scripts/Coin.as`. A file plays
  exactly one behavior class already (two fail the cook), so the path names it. A file with no
  behavior class is a module of helpers, as now: it is cooked for what includes it and is no
  behavior to pick.
- **A C# class:** its full type name, `Holdout.Turret`; the managed host keys by it.
- **A native behavior:** its reflected name, as it registers today, `rtti::game::Orb`.
- The key is stored with its language where the reference is stored: scenes, prefabs, a scene's
  behavior, the run behavior (in Project.xml), and the argument of `addBehavior`. The text says
  which behavior it means, and a rename shows in a diff.

### The cooked class keeps its machinery under an id made from the key

- A behavior's cooked record (its bytecode or assembly, its properties and handlers) keeps its
  shape. Its id is derived from the language and the key, so the resource manager, the content
  pak, `Reload` and hot reload work as they do now, keyed by that id. A rename changes the key
  and the id with it, which is what happened: it is another behavior now.
- The cook finds code by walking `Code/` through the sources mount (and the loaded plugins'
  native behaviors), each language claiming its files by extension, instead of reading assets.
  An include is still a cook input of the files that include it.
- Each C# project folder keeps one assembly; its id is made from its folder.

### What is missing is a check, not a dangle

- A validation pass reports every scene, prefab and setting naming a behavior no file or class
  provides, with the nearest names that exist. The editor runs it after the code changes; an
  export runs it before it builds.

### The export ships the code whole

- Every cooked behavior record goes into the content pak, as every C# class goes into its
  assembly; nothing is pruned by what scenes reference.

### The editor

- **The inspector's class field** is a picker over the behaviors the project's code provides, by
  kind: a script by its path, a C# or native class by its name.
- **The languages a project uses** are those whose files are under `Code/`, found by extension,
  instead of those with class assets.
- **A script page** edits a file, as the built-in code editor does for any other file; a code
  file opens by its path everywhere (`code_open` already takes one).
- **Groups and code are apart:** a group's rename or move no longer moves code files.
- **MCP:** `behavior_add`, `behavior_set` and the tools that name a behavior take its key;
  `script_create` writes a file and returns its key, with no cook needed to attach it;
  `native_behavior_list` answers names; the "Native Behavior" asset creator goes. The guide says
  so, and the tool count changes only if a tool is added or removed.

### The Assets panel

The Code and Plugins nodes become a file system browser that looks and behaves like Content:

- The tree lists folders only; selecting one shows its folders and then its files on the right,
  and the breadcrumb follows (Code > Enemies). A folder's row opens it; a file's row opens where
  the Code Editor preference says.
- A file or folder row has the code menu (Open, the other way to open, Reveal in File Manager, Copy
  Path); the empty area offers Reveal and Copy Path for the folder shown.
- **New Script** on a code folder (or its empty area) makes one in that folder, by language and kind,
  from the language cook's starter, and **New C# Project** makes a project file where none holds the
  folder: what File > New's script entries did, which go with the code assets. Making a file needs no
  reference rewritten, unlike a rename, a move or a delete.
- Search looks in the folder shown and under it. The type filter is Content's and hides while a
  code folder is shown. Code rows do not drag.
- **The Code node comes first**, then Content, then Plugins.

### Migration

- Each old reference is the guid of a code asset, which records its file (`Code/...`), its C#
  class or its native class name; that gives the key. The editor rewrites a project's scenes,
  prefabs and settings once, when it opens one with code assets, then deletes the code assets'
  envelopes. The sample games are migrated this way and committed.
- The player never reads the old format: an export recooks.

## Not in this work

- Renaming, moving or deleting files from the Code browser. When that comes, a rename
  rewrites the references to it across the project.
- A `require` for Luau. Scripts stand alone today; a path-based `require` fits this design later,
  and would need the player to load bytecode by path, since it has no Luau compiler.

## Steps

1. Keys and ids: each language's key, the id made from it, the managed host keyed by full type
   name; the cook finding code by walking `Code/` instead of reading assets. Tests per language.
2. References by key: entity behaviors, a scene's behavior, the run behavior, `addBehavior`;
   their data versions bumped; the migration from code assets. Tests through scenes, prefabs,
   settings and a project with code assets.
3. The editor: the class picker, the languages in use, the script page by file, groups apart from
   code, the missing-behavior validation, the MCP tools and the guide. Tests for each.
4. The code asset types, their importers, builders and creators, and `AdoptNewCode` removed; the
   sample games migrated. The export ships every behavior record.
5. The Assets panel's file system browser, the Code node first. Tests through the panel.
