# The Code node in the Assets panel

**Status:** APPROVED 2026-12-15, not built.

## The problem

The Assets panel shows the source database's groups under "Content", and nothing else. A
project's `Code/` folder is linked into the sources mount as the code group
(`EditorProject::LinkSourceFolders`), but code assets join ordinary groups: a file new in
`Code/Enemies/` lands in group Enemies (`EditorProject::AdoptNewCode`). The files of `Code/` that
are no asset (a `.luaurc`, a script project's own files) are reachable only through the code
opener: a log line's file reference, or Project > Open Code Folder. An author cannot browse the
code folder from the editor.

What already exists: `EditorPages::OpenFile` opens a file that is no asset in a `TextFilePage`
(plain text in the code editor, saved to disk), and the code opener opens a file where the Code
Editor preference says (the built-in page, VS Code or a command).

## The design

- **A "Code" node beside "Content"** in the panel's tree, listing the folders and files under
  `Code/` as they are on disk, folders first. Build output and dot-folders (`bin/`, `obj/`,
  `.cache/`, any name starting with a dot) are not listed.
- **Opening a file:** a file an asset owns opens as that asset (its page, or its usual opener). Any
  other file opens where the Code Editor preference says, the same path a log line's file
  reference takes, so one rule covers both. The preference wins for every kind of file.
- **The node's menu:** Open, Open in Outside Editor (when the preference is the built-in editor),
  Reveal in File Manager, Copy Path.
- **Kept in step with the disk:** the node refreshes from a watch on `Code/`, swept off the frame.
  The cook's sweep already walks the code link through the sources mount; the node is told what
  that sweep found, rather than walking the folder a second time.
- **MCP:** nothing new; `code_open` already opens a file by its `Code/...` path.

## Not in the first pass

Making, renaming, deleting or moving files from the node. A plain file operation can break a
project (a moved script project file, a renamed folder a group is named after), so those need
rules of their own.

## Open question

Whether the node also lists the project's own plugin packages under `Plugins/`, which are code
too.

## Steps

1. The code folder's tree as a model (folders, files, the skip rule, refreshed from a sweep's
   changes), with tests.
2. The panel's node, its opening rule and its menu, with tests through the panel.
