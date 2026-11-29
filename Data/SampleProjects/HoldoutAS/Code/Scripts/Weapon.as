// The weapons in hand: hitscan from the eye along where it looks, each pellet strayed a little
// within its weapon's spread, held down for automatic fire at the weapon's rate. A shot flashes the
// muzzle light, kicks the gun model back, pushes what it hits (a loose crate) and damages it if it
// can be hurt. A magazine runs out; R (or the pad's West) reloads, as an empty one does by itself,
// the gun dipping meanwhile. 1 to 3 (or the pad's North for the next) choose among the weapons
// carried; the pistol is always carried and never runs out of spare rounds, the others are found in
// the yard (Pickup.as). The HUD shows the weapon and its rounds.
//
// The weapons' own numbers live here rather than in a script of their own: each AngelScript
// behaviour is a module nothing else can read, so the C# game's Arsenal, Aim and Sounds are the
// helpers of whoever needs them. A shot addresses what it struck by entity, sending that entity's
// root a "Damage" message, and whatever is hurt reports "Hit" for the marker; a pickup gives a
// weapon by sending "GiveWeapon".
const int kPistol = 0;
const int kSMG = 1;
const int kShotgun = 2;
const int kKinds = 3;

const string kPistolShot = "787126f6-64fe-484d-8d4f-52187d609988";
const string kSmgShot = "f3da1a8d-bc6e-4e1d-be9b-e64d1571f8ac";
const string kShotgunShot = "77bb8dc6-918d-4815-8fc4-2fa0442c7a5f";
const string kReload = "f8553767-06bd-468c-9774-92c3ae743c3b";
const string kWeaponSwitch = "c894b1f7-71fc-4d33-b05e-ce624dba38b9";

// What a weapon fires, how fast, how much it holds and how long it takes to reload.
class WeaponStats
{
    string name;           // as the gun's model under the hand is named
    string caption;        // as the HUD shows it, in capitals like its other captions
    float roundsPerSecond; // held down, it fires this often
    float damage;          // a pellet's (a single shot is one pellet)
    int pellets;           // pellets a shot spreads
    float spreadDegrees;   // the widest a pellet strays from the aim
    int magazine;          // rounds before a reload
    int carried;           // spare rounds when picked up; -1: never runs out
    float reloadSeconds;
    float kick;            // how far the gun kicks back, metres
    string sound;          // a shot's
    float volume;          // and how loud

    WeaponStats(const string &in theName, const string &in theCaption, float rate, float theDamage,
                int thePellets, float spread, int theMagazine, int theCarried, float reload,
                float theKick, const string &in theSound, float theVolume)
    {
        name = theName;
        caption = theCaption;
        roundsPerSecond = rate;
        damage = theDamage;
        pellets = thePellets;
        spreadDegrees = spread;
        magazine = theMagazine;
        carried = theCarried;
        reloadSeconds = reload;
        kick = theKick;
        sound = theSound;
        volume = theVolume;
    }
}

// One weapon as the player carries it.
class Carried
{
    bool has = false;
    int inMagazine = 0;
    int spare = 0; // -1: never runs out
}

Quaternion yawOf(float degrees)
{
    return Quaternion::FromAxisAngle(Float3(0.0f, 1.0f, 0.0f), Math::DegreesToRadians(degrees));
}

Quaternion pitchOf(float degrees)
{
    return Quaternion::FromAxisAngle(Float3(1.0f, 0.0f, 0.0f), Math::DegreesToRadians(degrees));
}

// A shot's pitch, varied a little so a burst does not drone.
float shotPitch()
{
    return 0.94f + 0.12f * Random::value();
}

// What a collider belongs to: a behaviour sits on the prefab's root, the collider on a child of it.
Entity rootOf(Entity entity)
{
    Entity at = entity;
    while (at.isValid() && at.parent().isValid())
    {
        at = at.parent();
    }
    return at;
}

class Weapon : EntityBehavior
{
    private Entity self;
    private Entity m_eye;
    private Entity m_gun;
    private array<Entity> m_models;
    private array<Carried@> m_carried;
    private array<WeaponStats@> m_arsenal;
    private LightComponent@ m_flash;
    private Float3 m_gunRest;
    private int m_current = kPistol;
    private float m_cooldown = 0.0f;
    private float m_flashLeft = 0.0f;
    private float m_kick = 0.0f;
    private float m_reloading = -1.0f;    // seconds left of a reload; negative: not reloading
    private bool m_waitForRelease = true; // the click that started play (or took the pointer) fires nothing

    [80.0, "How far a shot reaches, metres"] float range;
    [6.0, "How hard a shot pushes a loose body"] float push;

    Weapon(Entity entity) { self = entity; }

    private WeaponStats@ stats() { return m_arsenal[m_current]; }
    private Carried@ current() { return m_carried[m_current]; }

    void onStart()
    {
        m_arsenal.insertLast(WeaponStats("Pistol", "PISTOL", 4.0f, 25.0f, 1, 0.4f, 12, -1, 1.0f, 0.06f,
                                        kPistolShot, 0.7f));
        m_arsenal.insertLast(WeaponStats("SMG", "SMG", 11.0f, 14.0f, 1, 2.2f, 30, 150, 1.5f, 0.035f,
                                        kSmgShot, 0.5f));
        m_arsenal.insertLast(WeaponStats("Shotgun", "SHOTGUN", 1.3f, 13.0f, 8, 6.0f, 6, 30, 2.0f, 0.12f,
                                        kShotgunShot, 0.9f));
        for (int i = 0; i < kKinds; ++i)
        {
            m_carried.insertLast(Carried());
            m_models.insertLast(Entity());
        }
        m_eye = self.findChildByName("Eye");
        if (!m_eye.isValid())
        {
            Log::warn("AngelScript Weapon: the player has no Eye to shoot from");
            return;
        }
        m_gun = m_eye.findChildByName("Gun");
        if (m_gun.isValid())
        {
            m_gunRest = m_gun.position();
            for (int kind = 0; kind < kKinds; ++kind)
            {
                m_models[kind] = m_gun.findChildByName(m_arsenal[kind].name);
            }
        }
        Entity muzzle = m_eye.findChildByName("Muzzle");
        if (muzzle.isValid())
        {
            @m_flash = LightComponent::of(muzzle);
        }
        give(kPistol);
        choose(kPistol);
    }

    // A pickup gives a weapon: a full magazine and its spare rounds the first time, more spare
    // rounds after.
    void onGiveWeapon(int kind)
    {
        give(Math::ClampInt(kind, 0, kKinds - 1));
    }

    private void give(int kind)
    {
        WeaponStats@ what = m_arsenal[kind];
        Carried@ carried = m_carried[kind];
        if (!carried.has)
        {
            carried.has = true;
            carried.inMagazine = what.magazine;
            carried.spare = what.carried;
        }
        else if (carried.spare >= 0)
        {
            carried.spare += what.carried;
        }
        if (kind == m_current)
        {
            showAmmo();
        }
    }

    void onUpdate(float dt)
    {
        m_cooldown -= dt;
        recover(dt);
        // A phone has no pointer to lock: touch fires without it.
        bool touched = Input::isDown("TouchFire");
        bool held = Input::isDown("Fire") || Input::value("Trigger") > 0.5f || touched;
        if (!m_eye.isValid() || run::timeScale() <= 0.0f || (!Input::pointerLocked() && !touched))
        {
            m_waitForRelease = true;
            return;
        }
        // A press that began behind a menu, or that took the pointer back, is not a shot.
        if (m_waitForRelease)
        {
            if (held)
            {
                return;
            }
            m_waitForRelease = false;
        }
        chooseByInput();
        if (m_reloading >= 0.0f)
        {
            m_reloading -= dt;
            if (m_reloading < 0.0f)
            {
                finishReload();
            }
            return;
        }
        if (Input::wasPressed("Reload"))
        {
            startReload();
            return;
        }
        if (!held || m_cooldown > 0.0f)
        {
            return;
        }
        if (current().inMagazine <= 0)
        {
            startReload();
            return;
        }
        m_cooldown = 1.0f / stats().roundsPerSecond;
        fire();
    }

    private void chooseByInput()
    {
        if (Input::wasPressed("Weapon1"))
        {
            choose(kPistol);
        }
        else if (Input::wasPressed("Weapon2"))
        {
            choose(kSMG);
        }
        else if (Input::wasPressed("Weapon3"))
        {
            choose(kShotgun);
        }
        else if (Input::wasPressed("NextWeapon"))
        {
            for (int step = 1; step <= kKinds; ++step)
            {
                int next = (m_current + step) % kKinds;
                if (m_carried[next].has)
                {
                    choose(next);
                    break;
                }
            }
        }
    }

    private void choose(int kind)
    {
        if (!m_carried[kind].has)
        {
            return;
        }
        if (kind != m_current)
        {
            Audio::playOneShot(Guid(kWeaponSwitch), AudioBus::Effects, 0.6f, shotPitch());
        }
        m_current = kind;
        m_reloading = -1.0f;
        m_cooldown = 0.25f; // the moment it takes to bring it up
        for (int i = 0; i < kKinds; ++i)
        {
            if (m_models[i].isValid())
            {
                m_models[i].setActive(i == kind);
            }
        }
        showAmmo();
    }

    private void startReload()
    {
        Carried@ carried = current();
        if (carried.inMagazine >= stats().magazine || carried.spare == 0)
        {
            return;
        }
        m_reloading = stats().reloadSeconds;
        Audio::playOneShot(Guid(kReload), AudioBus::Effects, 0.7f, shotPitch());
        showWeapon(stats().caption, "Reloading");
    }

    private void finishReload()
    {
        Carried@ carried = current();
        int wanted = stats().magazine - carried.inMagazine;
        int taken = carried.spare < 0 ? wanted : Math::MinInt(wanted, carried.spare);
        carried.inMagazine += taken;
        if (carried.spare >= 0)
        {
            carried.spare -= taken;
        }
        showAmmo();
    }

    private void showAmmo()
    {
        Carried@ carried = current();
        string rounds = carried.spare < 0 ? "" + carried.inMagazine
                                          : carried.inMagazine + " / " + carried.spare;
        showWeapon(stats().caption, rounds);
    }

    private void showWeapon(const string &in name, const string &in rounds)
    {
        self.scene.events.emit("WeaponName", name);
        self.scene.events.emit("WeaponRounds", rounds);
    }

    private void fire()
    {
        WeaponStats@ what = stats();
        current().inMagazine -= 1;
        Float3 from = m_eye.worldPosition();
        Quaternion aim = m_eye.worldRotation();
        for (int pellet = 0; pellet < what.pellets; ++pellet)
        {
            // A pellet strays within the spread: a random turn and tilt off the aim.
            float stray = (Random::value() * 2.0f - 1.0f) * what.spreadDegrees;
            float tilt = (Random::value() * 2.0f - 1.0f) * what.spreadDegrees;
            Quaternion way = Quaternion::Mul(aim, Quaternion::Mul(yawOf(stray), pitchOf(tilt)));
            Float3 direction = Quaternion::RotateVector(way, Float3(0.0f, 0.0f, -1.0f));
            RayCastHit hit = self.scene.physics.rayCast(from, direction, range, 0xFFFFFFFF, self);
            if (!hit.hit)
            {
                continue;
            }
            Float3 shove = Float3::MulScalar(direction, push / what.pellets);
            hit.impulse(shove.x, shove.y, shove.z);
            Entity struck = rootOf(hit.entity());
            if (struck.isValid())
            {
                Float3 at = hit.position;
                struck.send("Damage", Float4(at.x, at.y, at.z, what.damage));
            }
        }
        Audio::playOneShot(Guid(what.sound), AudioBus::Effects, what.volume, shotPitch());
        m_flashLeft = 0.05f;
        m_kick = 1.0f;
        showAmmo();
    }

    // The flash goes out and the gun eases back to rest; while reloading it dips out of sight a
    // little.
    private void recover(float dt)
    {
        m_flashLeft -= dt;
        if (m_flash !is null)
        {
            m_flash.intensity = m_flashLeft > 0.0f ? 30.0f : 0.0f;
        }
        m_kick = Math::Max(0.0f, m_kick - dt * 12.0f);
        if (!m_gun.isValid())
        {
            return;
        }
        float dip = 0.0f;
        if (m_reloading >= 0.0f)
        {
            float t = 1.0f - m_reloading / stats().reloadSeconds; // 0 to 1 through the reload
            dip = Math::Sin(t * 3.14159265f) * 0.18f;
        }
        m_gun.setPosition(m_gunRest.x, m_gunRest.y - dip, m_gunRest.z + m_kick * stats().kick);
    }
}
