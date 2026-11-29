// The game: the title, the waves, the score and the end of a run.
//
// The title comes up first with the yard held still behind it. Play starts the first wave: after a
// short lull the wave's enemies come in through the three gaps, a few seconds apart (brawlers, then
// gunners from the second wave and the heavy hazmat suits from the fourth), and once every one of
// them is down the next wave follows, bigger and quicker. The run ends when the player falls
// or the last wave is cleared; the end screen shows the score and the best (saved), and plays again
// or goes back to the title. The HUD shows the wave, the score, the player's health, the weapon and
// its rounds, and a hit marker. Pause (Escape, Start, or a pointer lock the browser ended) holds the
// yard behind the pause menu: resume, restart or back to the title.
//
// The C# game reached its behaviours through statics, one assembly holding them all. Each
// AngelScript behaviour is a module nothing else can read, so the yard reports to the game on the
// scene's event bus and the game answers one entity at a time:
//
//   "EnemyDown"      an enemy fell; the score goes up by the wave's worth
//   "PlayerHurt"     the player was hurt, with the health left; at none the run is over
//   "PlayerHealth"   the health and the most it can be, whenever either changes
//   "Hit"            a shot landed on something that can be hurt; the marker shows
//   "WeaponName"     the weapon in hand, as the HUD spells it
//   "WeaponRounds"   its rounds, or what it is doing ("Reloading")
//   "AskDifficulty"  a freshly spawned enemy, which is sent "Difficulty" back
//
// Whether a run is being played is the one piece of state the yard reads rather than is told: the
// game holds the yard still behind every menu (Hold), so time running at all is the answer, and
// the player, its weapons and the pickups each ask `run::timeScale()`.
const int kWaves = 6;
const string kBestKey = "best";

const string kTitleDoc = "{201c1f62-4f2e-4809-8ab9-f56ae5eb677f}";
const string kHudDoc = "{2f377ba9-ba65-48b4-87e6-4fba2e1cea35}";
const string kEndDoc = "{d9ca4ad9-598b-45cb-a39c-bf3bffbf3224}";
const string kPauseDoc = "{719602b7-527b-4711-a159-a1da49d3694d}";

const string kEnemyPrefab = "d219b0bc-1afb-4279-9f1b-805041793de9";
const string kGunnerPrefab = "43b797b1-f59e-43ed-a994-74fd9f89d8b0";
const string kHazmatPrefab = "9e063c7c-3142-451c-bddd-beee9ecbac67";
const string kYardScene = "bd9364eb-553f-4ad6-860d-1964af5da10e";

const string kClickSound = "fc6e8b1f-96da-4f87-b163-316d8323a00a";
const string kHitSound = "ea7e8308-a3e7-46bc-8ab2-c1acfbc7fed8";
const string kWaveSound = "65f1330b-4c95-42b9-a9f4-315c8bd32a94";
const string kHeldSound = "3278b4b0-acbd-4b65-b5ee-c07776e8d1aa";
const string kOverrunSound = "af060505-b290-4006-8686-57b6386319f8";

// A GUI event's handler (a button's click).
funcdef bool EventHandler(GuiEvent e);

ScreenStack@ screens()
{
    return ScreenStack::of(gui::root().find("screens"));
}

// Searches the top screen first. A screen just cleared or popped stays in the tree while its exit
// animation plays, with the same ids, and would otherwise be found first.
Node@ find(const string &in id)
{
    Screen@ top = screens().top();
    Node@ n = top !is null ? top.find(id) : null;
    return n !is null ? n : gui::root().find(id);
}

// Skips a node the current screens do not have (the yard reports while the title is up).
void setText(const string &in id, const string &in text)
{
    Node@ n = find(id);
    if (n !is null)
    {
        Label@ label = Label::of(n);
        if (label !is null)
        {
            label.text = text;
        }
    }
}

// Where enemies come in: just outside the north, east and west gaps.
Float3 gapAt(int i)
{
    if (i == 0) { return Float3(0.0f, 0.0f, -17.5f); }
    if (i == 1) { return Float3(21.0f, 0.0f, -4.0f); }
    return Float3(-21.0f, 0.0f, 6.0f);
}

class Game : RunBehavior
{
    private bool m_playing = false;
    private bool m_paused = false;
    private bool m_wasLocked = false; // the pointer was locked last frame: a lock lost since pauses
    private bool m_held = false;      // a menu holds the yard still (hold)
    private int m_wave = 0;
    private int m_toSpawn = 0;        // this wave's enemies not yet in
    private array<string> m_queue;    // their prefabs, in the order they come
    private int m_alive = 0;          // enemies in and not down
    private float m_nextSpawn = 0.0f;
    private float m_lull = 0.0f;
    private int m_score = 0;
    private float m_noteLeft = 0.0f;
    private float m_hitShown = 0.0f;
    private float m_hurtShown = 0.0f;

    void onStart()
    {
        showTitle();
    }

    void onUpdate(float dt)
    {
        updateHud(dt);
        if (!m_playing)
        {
            return;
        }
        updatePause();
        if (m_paused)
        {
            return;
        }
        if (m_lull > 0.0f)
        {
            m_lull -= dt;
            return;
        }
        if (m_toSpawn > 0)
        {
            m_nextSpawn -= dt;
            if (m_nextSpawn <= 0.0f)
            {
                spawnEnemy();
                m_nextSpawn = Math::Max(0.6f, 1.6f - 0.15f * m_wave);
            }
            return;
        }
        if (m_alive <= 0)
        {
            if (m_wave >= kWaves)
            {
                finish(true);
            }
            else
            {
                startWave(m_wave + 1);
            }
        }
    }

    // ---- the title and the end ----

    private void showTitle()
    {
        m_playing = false;
        m_paused = false;
        hold(true);
        screens().clear();
        screens().push(kTitleDoc);
        setText("title-best", bestLine());
        wire("title-play", EventHandler(this.onPlayPressed));
        wire("title-quit", EventHandler(this.onQuitPressed));
    }

    private void play()
    {
        screens().clear();
        screens().push(kHudDoc);
        m_score = 0;
        m_alive = 0;
        m_paused = false;
        m_wasLocked = false;
        setText("hud-score", "0");
        setText("hud-health", "100");
        hold(false);
        m_playing = true;
        startWave(1);
    }

    private void finish(bool held)
    {
        m_playing = false;
        SaveStore save = Saves::global();
        int best = save.getInt(kBestKey, 0);
        bool record = m_score > best;
        if (record)
        {
            save.setInt(kBestKey, m_score);
            save.flush();
        }
        hold(true);
        Audio::playOneShot(Guid(held ? kHeldSound : kOverrunSound), AudioBus::UI);
        screens().push(kEndDoc);
        setText("end-heading", held ? "The yard is held" : "Overrun");
        setText("end-waves", held ? "All " + kWaves + " waves held off"
                                  : "Fell on wave " + m_wave + " of " + kWaves);
        setText("end-score", "" + m_score);
        setText("end-best", record ? "A new best" : "Best " + best);
        wire("end-again", EventHandler(this.onAgainPressed));
        wire("end-title", EventHandler(this.onTitlePressed));
    }

    // ---- pause ----

    // Pause holds the yard behind its menu; pressed again it carries on. A lock the browser ended
    // (its Escape) pauses too, so the game never runs with the pointer loose.
    private void updatePause()
    {
        bool locked = Input::pointerLocked();
        bool lost = m_wasLocked && !locked;
        m_wasLocked = locked;
        if (m_paused)
        {
            if (Input::wasPressed("Pause"))
            {
                resume();
            }
            return;
        }
        if (lost || Input::wasPressed("Pause"))
        {
            pause();
        }
    }

    private void pause()
    {
        m_paused = true;
        hold(true);
        screens().push(kPauseDoc);
        wire("pause-resume", EventHandler(this.onResumePressed));
        wire("pause-restart", EventHandler(this.onAgainPressed));
        wire("pause-title", EventHandler(this.onTitlePressed));
    }

    private void resume()
    {
        m_paused = false;
        m_wasLocked = false;
        screens().pop();
        hold(false);
    }

    private void restart()
    {
        reload();
        play();
    }

    // The yard as it was: the run's scene loaded again, the fallen enemies and the player's health
    // with it.
    private void reload()
    {
        Guid yard(kYardScene);
        if (!yard.IsNil())
        {
            run::loadScene(yard);
        }
    }

    // Behind a menu the yard holds still, the pointer is free and the player's actions read nothing.
    private void hold(bool held)
    {
        if (held == m_held)
        {
            return;
        }
        m_held = held;
        run::setTimeScale(held ? 0.0f : 1.0f);
        Input::lockPointer(!held);
        if (held)
        {
            Input::pushSet("Menu");
        }
        else
        {
            Input::popSet();
        }
    }

    // ---- the buttons ----

    private void wire(const string &in id, EventHandler@ handler)
    {
        Node@ n = find(id);
        if (n !is null)
        {
            n.on("click", handler);
        }
    }

    private void clicked()
    {
        Audio::playOneShot(Guid(kClickSound), AudioBus::UI);
    }

    private bool onPlayPressed(GuiEvent e) { clicked(); play(); return true; }
    private bool onQuitPressed(GuiEvent e) { clicked(); run::requestExit(0); return true; }
    private bool onResumePressed(GuiEvent e) { clicked(); resume(); return true; }
    private bool onAgainPressed(GuiEvent e) { clicked(); restart(); return true; }
    private bool onTitlePressed(GuiEvent e) { clicked(); reload(); showTitle(); return true; }

    // ---- the waves ----

    private void startWave(int wave)
    {
        m_wave = wave;
        // Brawlers every wave, gunners from the second, the heavy hazmat suits from the fourth, in a
        // shuffled order.
        m_queue.resize(0);
        int gunners = wave / 2;
        int heavies = Math::MaxInt(0, wave - 3);
        for (int i = 0; i < 2 + wave; ++i)
        {
            m_queue.insertLast(kEnemyPrefab);
        }
        for (int i = 0; i < gunners; ++i)
        {
            m_queue.insertLast(kGunnerPrefab);
        }
        for (int i = 0; i < heavies; ++i)
        {
            m_queue.insertLast(kHazmatPrefab);
        }
        for (int i = int(m_queue.length()) - 1; i > 0; --i)
        {
            int j = Random::intRange(0, i);
            string held = m_queue[i];
            m_queue[i] = m_queue[j];
            m_queue[j] = held;
        }
        m_toSpawn = int(m_queue.length());
        m_nextSpawn = 0.0f;
        m_lull = wave == 1 ? 2.0f : 4.0f;
        setText("hud-wave", "" + wave);
        Audio::playOneShot(Guid(kWaveSound), AudioBus::UI);
        note(wave == kWaves ? "Last wave" : "Wave " + wave);
    }

    private void spawnEnemy()
    {
        Guid prefab(m_queue[m_toSpawn - 1]);
        Float3 gap = gapAt(m_toSpawn % 3);
        // Spread a little sideways, so two from the same gap do not stand in one spot.
        float spread = float(m_toSpawn % 3 - 1) * 1.2f;
        Float3 at = Float3(gap.x + (gap.z > -10.0f ? 0.0f : spread), gap.y,
                           gap.z + (gap.z > -10.0f ? spread : 0.0f));
        Entity spawned = run::currentScene().prefabs.spawn(prefab, at);
        if (!spawned.isValid())
        {
            Log::warn("AngelScript Game: an enemy did not spawn");
            m_toSpawn = 0;
            return;
        }
        m_toSpawn -= 1;
        m_alive += 1;
    }

    // ---- what the yard reports ----

    // A freshly spawned enemy asks how much tougher this wave is than the first's: 1 on wave 1.
    void onAskDifficulty(Entity who)
    {
        if (who.isValid())
        {
            who.send("Difficulty", 1.0f + 0.12f * float(m_wave - 1));
        }
    }

    void onEnemyDown(int unused)
    {
        m_alive = Math::MaxInt(0, m_alive - 1);
        m_score += 100 * m_wave;
        setText("hud-score", "" + m_score);
    }

    // The player was hurt: the edges flash red, and at none the run is over. The health shown is
    // the "PlayerHealth" event's work, which every change sends.
    void onPlayerHurt(float health)
    {
        m_hurtShown = 0.4f;
        if (health <= 0.0f && m_playing)
        {
            finish(false);
        }
    }

    void onPlayerHealth(Float4 health)
    {
        setText("hud-health", "" + int(Math::Ceil(health.x)));
    }

    // A shot landed: the marker round the crosshair shows and fades. A shotgun's pellets each
    // report their own, so the sound is the first of a burst's, not one a pellet.
    void onHit(int unused)
    {
        if (m_hitShown <= 0.0f)
        {
            Audio::playOneShot(Guid(kHitSound), AudioBus::Effects, 0.5f, 0.94f + 0.12f * Random::value());
        }
        m_hitShown = 0.15f;
        Node@ marker = find("hud-hit");
        if (marker !is null)
        {
            marker.opacity = 1.0f;
        }
    }

    void onWeaponName(const string &in name)
    {
        setText("hud-weapon", name);
    }

    void onWeaponRounds(const string &in rounds)
    {
        setText("hud-ammo", rounds);
    }

    // ---- the HUD ----

    private void updateHud(float dt)
    {
        if (m_hitShown > 0.0f)
        {
            m_hitShown -= dt;
            Node@ marker = find("hud-hit");
            if (marker !is null)
            {
                marker.opacity = Math::Max(0.0f, m_hitShown / 0.15f);
            }
        }
        if (m_hurtShown > 0.0f)
        {
            m_hurtShown -= dt;
            Node@ hurt = find("hud-hurt");
            if (hurt !is null)
            {
                hurt.opacity = Math::Max(0.0f, m_hurtShown / 0.4f) * 0.6f;
            }
        }
        if (m_noteLeft > 0.0f)
        {
            m_noteLeft -= dt;
            if (m_noteLeft <= 0.0f)
            {
                setText("hud-note", "");
            }
        }
    }

    private void note(const string &in text)
    {
        setText("hud-note", text);
        m_noteLeft = 2.5f;
    }

    private string bestLine()
    {
        int best = Saves::global().getInt(kBestKey, 0);
        return best > 0 ? "Best " + best : "";
    }
}
