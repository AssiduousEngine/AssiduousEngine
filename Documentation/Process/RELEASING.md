# Releasing

How a version of the engine goes out, from the checks before it to the website after it. The rules
behind it (the changelog, the version label, the `release` branch) are in
[CONVENTIONS.md](CONVENTIONS.md), under Releases; this is the manual that carries them out.

A release is: a commit on master that names the version, the `release` branch moved to it, a tag
on it, and the release workflow (`.github/workflows/release.yml`) building and publishing what users
download. Then the docs, the sample games' web builds and the website follow.

## The version

`project(VERSION)` and `ENGINE_VERSION_LABEL` in the root `CMakeLists.txt` make the version a person
reads: `0.1.0-beta.6` is `VERSION 0.1.0` with the label `beta.6`. Between releases master's label is
`dev`. A pre-release has a label (`beta`, `beta.2`, ...); a final release has none, and the workflow
marks a release a pre-release exactly when its tag has a `-` in it. Compatibility checks (plugins,
export templates, project files) compare `project(VERSION)` alone, so a beta's plugins and projects
work with the final release of the same version.

## 1. Before the release

- **The version.** Decide it: the next `beta.N`, or the final with no label.
- **Master is green.** CI's last run on master's last code change passed every job: Linux clang
  and gcc Debug, Linux clang shared, Windows MSVC Debug and clang Debug, the two Windows shared
  library jobs, the Android build, and the Linux and Windows release distributions
  (`gh run list --branch master`; a run on a later commit that changed only documents counts). CI
  does not run the wasm build or the ASAN lane: run them locally (AGENTS.md, Test) when a release
  asks for them, or when the cycle changed what they catch (memory, the web build).
- **A Shipping build.** CI builds no Shipping configuration, and the web template is one: a
  helper only profiling reads is an unused function there, an error under `-Werror` (0.1.0-beta.6's
  first web template stopped on one). Build the player in `wasm-shipping` (or `clang-shipping`)
  before cutting: `cmake --build build/wasm-shipping --target Engine.Player -j4`.
- **The changelog.** Every commit since the last tag (`git log --oneline vLAST..master`) is
  either covered by a line under `## Unreleased`, internal (a refactor, a test, CI, a document),
  or a fix to something that came in after the last release and so never reached a user. Add what
  is missing, in public terms. A line written after a release's tag belongs under Unreleased, not
  under the release it was tagged in. Unreleased keeps its parts in order: Added, Changed, Fixed,
  Removed.
- **The docs.** The user docs (the `AssiduousEngine/docs` repository) cover what is new. Commit
  them there; pushing publishes them, so they are pushed with the release, not before it.

## 2. Cut it

On master, with nothing else changed:

1. **The release commit**, `Release: <version>`: `ENGINE_VERSION_LABEL` set to the release's
   label (empty for a final), and `## Unreleased` renamed `## <version> - <date>`.
2. **Master back to dev**, `Release: master is <version>-dev again`: the label `dev` again, a new
   empty `## Unreleased` above the release's heading, and after a final release
   `project(VERSION)` bumped to the next version.
3. **The `release` branch** fast-forwarded to the release commit (never to the dev commit):
   `git branch -f release <release commit>`. It only ever moves forward.
4. **The tag**, annotated, on the release commit: `git tag -a v<version> -m "<version>" <commit>`.
5. **Push** master, `release` and the tag:
   `git push origin master release v<version>`. The tag starts the release workflow.

## 3. The release workflow

It runs on the tag and refuses it unless the tagged commit is on `release` and the tag matches
`v` + `project(VERSION)` + `-` + the label. Its jobs each attach their files to the GitHub
release of that tag:

- the editor distribution for Linux x64 and Windows x64, each with its export template and the
  template's symbols;
- the deployment templates for the web, the Steam Deck and Android (arm64, with symbols);
- the sample games (`scripts/pack-samples.py`): each game's archive, its picture, and
  `samples.json` with their sizes and hashes, which the editor of this version reads to offer them.

Watch it to the end (`gh run watch`); every job must pass.

**A job fails.** Fix it on master as usual, then make the release again on top of the fix: a new
`Release: <version>` commit (the label set, the changelog's heading kept), master back to dev
after it, `release` fast-forwarded to it, and the tag moved there
(`git tag -f -a v<version> ...`, `git push -f origin v<version>`), which runs the workflow again
(0.1.0-beta.5 went out this way, its tag moved once). Moving a tag is allowed only before the
release is announced; after that, a fix is the next version.

## 4. After the release

In this order: nothing is announced until every sample game has been played on what the release
published.

1. **The release notes.** Write the GitHub release's notes by hand from the changelog's section:
   what a user will want first, then the rest. The maintainer reviews and edits them before the
   release is announced.
2. **The release's own templates.** Download the deployment templates the workflow attached to the
   GitHub release (Linux, Windows, web, Steam Deck, Android) and install each with
   `Tools.Export --template import <dir>` (or the editor's Import Template), so the exports below
   use exactly what users will download, not a local build.
3. **The sample games' builds.** Export each sample game on those templates (the editor, or
   `project_export` through Tools.Mcp): its Web preset, and the desktop and Steam Deck builds it
   offers as downloads, zipped in its `Dist` as `<name>-Windows.zip`, `-Linux.zip`,
   `-SteamDeck.zip`.
4. **Play every one.** Each sample game, in each build that will be published: the web build in a
   desktop browser and on a phone, and every desktop, Steam Deck and Android build there is. Each
   starts, its menus and saves work, its levels play through their opening, and it looks and sounds
   as it did in the editor. These checks are the maintainer's: input, looks and sound are judged by
   playing. A game that fails stops the release: fix it on master and make the release again as in
   section 3 above ("A job fails"), then export and play again.
5. **Publish the samples.** The website repository's `scripts/publish-demos.sh` copies each game's
   web build and its zips into one fresh commit, force-pushed to the public demos repository.
6. **The docs.** Push the docs repository's commits for this release (its workflow publishes them).
7. **The website.** In the website repository, set `version` in `src/data/site.ts` to the new
   version (with `released` true once the assets are up), and add a news post under
   `src/content/news/` (`0-1-0-beta-6.md` for 0.1.0-beta.6) saying what the release brings, in
   public terms and naming no unannounced project. Pushing publishes it.
8. **The local export templates.** Rebuild the templates this machine exports with
   (`scripts/build-export-templates.sh`, and `scripts/build-steamdeck.sh` for the Steam Deck), so
   an export made here later runs the released engine, not an older one.
9. **Announce it** once the notes, the samples, the website and the docs are out.

Playing the samples by hand (step 4) is meant to become a check a machine runs; see
`Plans/backlog-next.md`, "Test the published samples on the release's templates automatically".

## Where things are

| What | Where |
|---|---|
| Version and label | root `CMakeLists.txt`, `project(VERSION)` and `ENGINE_VERSION_LABEL` |
| Changelog | `CHANGELOG.md` at the root |
| The release workflow | `.github/workflows/release.yml` |
| Editor distribution, templates | `scripts/build-editor-dist.*`, `scripts/build-export-templates.*`, `scripts/build-steamdeck.sh` |
| Sample games' packages | `scripts/pack-samples.py`, from `Data/SampleProjects/Samples.json` |
| User docs | the `AssiduousEngine/docs` repository |
| Website, news, web demos | the `AssiduousEngine/website` repository (`src/data/site.ts`, `src/content/news/`, `scripts/publish-demos.sh`) |
