# HoldoutAS's tools

HoldoutAS is Holdout in AngelScript: the same yard, the same art, the same waves, with the
gameplay written in the engine's own script language rather than C#. The content was taken from
Holdout as it stood, ids and all, so the scenes and prefabs bind to these scripts without a
change; what was rewritten is `scripts/`.

The scripts that build the game through the engine's MCP tools. By default each starts a headless
`Tools.Mcp` (from the engine checkout's `Bin/Debug/Linux64-Clang`, or `$TOOLS_MCP`) and opens the
project in it; with `HOLDOUT_MCP=http` they talk to an editor that has the project open with its MCP
server on instead (`Tools.Editor Data/SampleProjects/HoldoutAS --mcp-port 7405`), so the build can be
watched. Each script's header says what it makes and what it needs first. Generated files land in
`generated/` (gitignored); the imported copies live in the project's `Sources/`, its code in `Code/`.

## What the port changes

A C# game is one assembly: every behaviour sees every other, so Holdout's scripts talk through
statics (`Game.Playing`, `Game.EnemyDown()`, a `Combat` registry of what can be hurt). **Each
AngelScript behaviour is a module of its own, and nothing reads another's names.** So the port
carries the same game over three mechanisms the engine already has:

- **The scene's event bus** for what the yard tells the game: `self.scene.events.emit(name,
  payload)` arrives as `on<Name>(payload)` on any behaviour that declares it. `Game.as`'s header
  lists the seven events the game listens for.
- **Messages to one entity** for what used to be a direct call on an interface:
  `entity.send("Damage", Float4(where, how much))`, which whatever is hurt takes as
  `onDamage(Float4)`. A shot walks up from the collider it hit to the prefab's root, where the
  behaviour sits, and addresses that. Nothing keeps a registry: a message to an entity that
  handles none of it does nothing, and what IS hurt reports `"Hit"` itself, for the crosshair's
  marker.
- **`run::timeScale()`** for whether a run is being played. The game already holds the yard still
  behind every menu, so time running at all is the answer, and the player, its weapons and the
  pickups ask that rather than a static.

Two consequences worth knowing:

- **The four shared scripts are gone.** `Combat.cs` became the two mechanisms above; `Aim.cs`,
  `Arsenal.cs` and `Sounds.cs` were helpers one assembly made free to share, so each is now the
  helper of whoever needs it: the angles live beside the behaviour that turns, the weapons' numbers
  in `Weapon.as`, and a sound's id in the script that plays it. Twelve C# scripts are eight
  AngelScript ones.
- **A health pack reads what the player last reported** (`"PlayerHealth"`, the health and the most
  it can be) rather than asking the player's behaviour outright, as `Pickup.cs` did through the
  registry. A pack taken in the same frame the player reaches full health is the one place the two
  games can differ.

Nothing else was redesigned: the waves, the weapons' numbers, the enemies' distances and every
other constant are Holdout's, and the screens, sheet, sounds and models are the same assets.

## In order

1. `setup.py <kit folder>`: the project (when it does not exist) and the models from Quaternius's
   Toon Shooter Game Kit (CC0), which is downloaded by hand from its page (its Google Drive
   refuses scripts). The characters go to `Models/Characters`, the weapons to `Models/Guns` and the
   yard's pieces to `Models/Yard`. AngelScript needs no project file of its own, as C# does.
2. `fonts.py`: the UI font, Russo One (`fonts/`, SIL Open Font License), imported as a distance-field
   font and made the project's default UI font.
3. `controls.py`: the input map (Controls), made the project's default: move, look (the mouse or
   the right stick), fire, jump, sprint, reload, the weapons and pause.
4. `sounds.py --kenney <folder>`: the sounds (`Audio`). The three gunshots are made here; the rest
   are from Kenney's Impact Sounds, Interface Sounds and Sci-Fi Sounds (CC0), downloaded from
   kenney.nl and unzipped into the folder given. Before `importscripts.py`, whose scripts name them.
5. `importscripts.py`: the screens (`ui/*.xml` over `ui/HoldoutSheet.css`, each checked with
   `gui_validate`, the sheet made the project's GUI sheet) and the AngelScript (`scripts/*.as`)
   imported and cooked, `Game.as` made the startup script. A `{{GUI:Hud}}` (or Scene, Prefab,
   Audio, Clip) in a script is filled with that asset's id first. The scripts:
   - `Game.as`: the title, the waves, the HUD, pause and the end of a run, and the events the
     yard reports to it.
   - `Player.as`: first-person look and movement on the character body, and its health.
   - `Weapon.as`: the three weapons and their numbers, hitscan from the eye, reloads and the
     muzzle's flash.
   - `Enemy.as` and `Projectile.as`: the brawlers, the gunners and their slow rounds.
   - `Pickup.as`: a weapon or a health pack that comes back after it is taken.
   - `Barrel.as`: an exploding barrel, its blast found with a sphere over the physics world.
   - `Target.as`: a practice crate that flashes when shot.
6. `enemies.py`: the enemy prefabs (Enemy, Gunner, Hazmat) and the gunners' round (Shot).
7. `yard.py`: the Yard, the one level, made the project's default scene, with the dusk look of
   `look.py`: the player at the south end, loose crates to practise on, the exploding barrels, the
   pickups, and the navigation baked over it. It sizes each piece's collider from
   `kit_sizes.json`, the kit's measured bounds (written by `setup.py` from the kit's files).

`scenegen.py` (the scene document writer) and `mcp.py` (the MCP client) are the helpers the others
share. `scenegen.py` seeds its generated entity ids from the name `holdout-sample`, as Holdout's
does, so a rebuilt yard here carries the same ids as Holdout's; `look.py`'s two profiles keep their
`Holdout` names, the names the copied scene asks for.
