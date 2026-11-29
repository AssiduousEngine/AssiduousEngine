// An enemy. A brawler runs the navigation mesh to the player and punches once in reach. A gunner
// (`gunner`) keeps its distance instead: it closes in until it stands between `keepNear` and
// `keepFar` of the player with a clear line to it, then stops and fires slow shots the player can
// dodge or hide from (Projectile.as). Either flinches when hit and falls when its health is gone,
// then is removed. Its model is one of the kit's characters (`model`: the enemy, or the hazmat suit
// for the heavy one), which carries every hand weapon; it shows only `weapon`, or none.
//
// Later waves are tougher. The C# game read that from a static on its game script; a module of its
// own cannot, so a freshly spawned enemy asks for it ("AskDifficulty", with itself) and the game
// answers that one enemy ("Difficulty"). It reports its own fall as "EnemyDown", and is hurt by a
// "Damage" message naming where the blow landed and how much it does.
const int kRunClip = 0;
const int kIdleClip = 1;
const int kPunchClip = 2;
const int kHitClip = 3;
const int kDeathClip = 4;
const int kShootClip = 5;
const int kRunGunClip = 6;

const string kShotPrefab = "dc30b130-746b-4e82-a4ed-b123c9382a84";
const string kEnemyDownSound = "08e236cf-c0c4-4c4e-bfb3-5fb1c62fa7a3";
const string kEnemyShotSound = "b08d2258-f08f-4dec-80e9-e3f5713a4a34";

// The weapons the kit's characters hold, one mesh each under the right hand.
const string kHandWeapons = "|AK|GrenadeLauncher|Knife_1|Knife_2|Pistol|Revolver|Revolver_Small|"
                            "RocketLauncher|ShortCannon|Shotgun|Shovel|SMG|Sniper|Sniper_2|";

bool isHandWeapon(const string &in name)
{
    return kHandWeapons.findFirst("|" + name + "|") >= 0;
}

// Each model's clips: its own rig, so its own ids. Run, Idle, Punch, HitReact, Death, Idle_Shoot,
// Run_Gun, in that order.
array<string> clipsFor(int model)
{
    array<string> clips;
    if (model == 0)
    {
        clips.insertLast("f8ca32fe-c4ac-4d11-892e-849aa2da1b9b");
        clips.insertLast("edaee62a-b056-456c-afc6-47c3111f696c");
        clips.insertLast("b713c054-a81b-4714-8f68-6ee4a0ddccf4");
        clips.insertLast("90c52f71-830f-4b54-9302-ad58402559a6");
        clips.insertLast("3d4400e9-4f85-45b2-befb-9269d0ceb89e");
        clips.insertLast("7dbd3b00-31a7-4856-9ec6-f618a4947ff6");
        clips.insertLast("4c6a1c0d-4413-4178-9a3a-027a9d1c2fc9");
        return clips;
    }
    clips.insertLast("44198774-e5a5-45e6-99b5-7189281ceeff");
    clips.insertLast("83ba3f01-1d4e-40bf-b814-1afd1f76a122");
    clips.insertLast("45d7f944-1393-4bae-bb62-054bb9eb1467");
    clips.insertLast("019388f7-9c48-4061-932f-c3c960624dc8");
    clips.insertLast("54b8f59d-6b25-47cf-adfc-63c390844176");
    clips.insertLast("fc13d2dd-65a8-4016-b7a7-e97d9da607c5");
    clips.insertLast("9381b99a-6405-4e89-b9b3-110e6e518268");
    return clips;
}

Quaternion yawOf(float degrees)
{
    return Quaternion::FromAxisAngle(Float3(0.0f, 1.0f, 0.0f), Math::DegreesToRadians(degrees));
}

Quaternion pitchOf(float degrees)
{
    return Quaternion::FromAxisAngle(Float3(1.0f, 0.0f, 0.0f), Math::DegreesToRadians(degrees));
}

// The rotation that faces along `way` (turned about +Y, then tilted up or down).
Quaternion facing(const Float3 &in way)
{
    float flat = Math::Sqrt(way.x * way.x + way.z * way.z);
    float turn = Math::RadiansToDegrees(Math::Atan2(-way.x, -way.z));
    float tilt = Math::RadiansToDegrees(Math::Atan2(way.y, flat));
    return Quaternion::Mul(yawOf(turn), pitchOf(tilt));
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

// The entity whose skeletal animation drives the model: the first one under the root that has it.
Entity findAnimated(Entity entity)
{
    if (SkeletalAnimationComponent::of(entity) !is null)
    {
        return entity;
    }
    for (Entity child = entity.firstChild(); child.isValid(); child = child.nextSibling())
    {
        Entity found = findAnimated(child);
        if (found.isValid())
        {
            return found;
        }
    }
    return Entity();
}

class Enemy : EntityBehavior
{
    private Entity self;
    private Entity m_player;
    private Entity m_animated;
    private Entity m_gun;
    private NavAgentComponent@ m_agent;
    private array<string> m_clips;
    private int m_clip = -1;
    private bool m_scaled = false;
    private float m_attackCooldown = 0.0f;
    private float m_punchLands = -1.0f;
    private float m_deadFor = -1.0f;
    private float m_deathLength = 0.0f;
    private float m_repath = 0.0f;
    private Float3 m_pathEnd;

    [0, "The model's clips: 0 the enemy, 1 the hazmat suit"] int model;
    [, "The hand weapon it shows, by its mesh's name; empty for none"] string weapon;
    [false, "Keeps its distance and shoots, rather than punching"] bool gunner;
    [60.0, "Health at the start"] float health;
    [3.6, "Running speed, metres a second"] float speed;
    [1.5, "How close it gets to punch, metres"] float reach;
    [12.0, "Damage a punch does"] float punchDamage;
    [1.3, "Seconds between punches, or between a gunner's shots"] float punchInterval;
    [8.0, "A gunner comes no nearer than this, metres"] float keepNear;
    [14.0, "A gunner closes in when further than this, metres"] float keepFar;

    Enemy(Entity entity) { self = entity; }

    private bool dead() { return m_deadFor >= 0.0f; }

    void onStart()
    {
        model = Math::ClampInt(model, 0, 1);
        m_clips = clipsFor(model);
        @m_agent = NavAgentComponent::of(self);
        m_animated = findAnimated(self);
        m_player = self.scene.find("Player");
        showWeapon(self);
        play(kIdleClip);
        // Later waves come faster and take more hits: the game answers this one enemy.
        self.scene.events.emit("AskDifficulty", self);
    }

    void onDifficulty(float difficulty)
    {
        if (m_scaled)
        {
            return;
        }
        m_scaled = true;
        health *= difficulty;
        speed *= Math::Min(1.5f, difficulty);
    }

    void onUpdate(float dt)
    {
        if (dead())
        {
            // The fall plays once and its last pose holds, then the body goes.
            float before = m_deadFor;
            m_deadFor += dt;
            if (before < m_deathLength - 0.05f && m_deadFor >= m_deathLength - 0.05f && m_animated.isValid())
            {
                self.scene.animation.pause(m_animated);
            }
            if (m_deadFor > m_deathLength + 3.0f)
            {
                self.destroy();
            }
            return;
        }
        m_attackCooldown -= dt;
        if (!m_player.isValid() || m_agent is null)
        {
            return;
        }
        Float3 here = self.worldPosition();
        Float3 target = m_player.worldPosition();
        float dx = target.x - here.x;
        float dz = target.z - here.z;
        float distance = Math::Sqrt(dx * dx + dz * dz);
        if (gunner)
        {
            updateGunner(dt, here, target, dx, dz, distance);
        }
        else
        {
            updateBrawler(dt, here, target, dx, dz, distance);
        }
    }

    private void updateBrawler(float dt, const Float3 &in here, const Float3 &in target, float dx, float dz,
                               float distance)
    {
        if (m_punchLands >= 0.0f)
        {
            // The punch connects partway through its swing, if the player is still in reach.
            m_punchLands -= dt;
            if (m_punchLands < 0.0f && distance <= reach + 0.4f)
            {
                m_player.send("Damage", Float4(target.x, target.y, target.z, punchDamage));
            }
            face(dx, dz);
            return;
        }
        if (distance > reach)
        {
            chase(dt, here, target, reach * 0.8f);
            play(kRunClip);
            return;
        }
        halt(dx, dz);
        play(kIdleClip);
        if (m_attackCooldown <= 0.0f)
        {
            m_attackCooldown = punchInterval;
            m_punchLands = 0.35f;
            oneShot(kPunchClip);
        }
    }

    private void updateGunner(float dt, const Float3 &in here, const Float3 &in target, float dx, float dz,
                              float distance)
    {
        bool seen = canSee(here, target);
        if (distance > keepFar || (!seen && distance > 3.0f))
        {
            // Too far, or no clear line: closer, gun in hand.
            chase(dt, here, target, keepNear);
            play(kRunGunClip);
            return;
        }
        halt(dx, dz);
        play(kShootClip);
        if (distance < keepNear * 0.6f)
        {
            return; // too close to shoot well: it waits for the player to come apart
        }
        if (m_attackCooldown <= 0.0f)
        {
            m_attackCooldown = punchInterval;
            shoot(target);
        }
    }

    // A shot from the gun's muzzle (its hand when it shows none) at the player's chest.
    private void shoot(const Float3 &in target)
    {
        Float3 from = self.worldPosition();
        if (m_gun.isValid())
        {
            from = m_gun.worldPosition();
        }
        else
        {
            from.y += 1.3f;
        }
        Float3 way = Float3(target.x - from.x, target.y + 0.3f - from.y, target.z - from.z);
        Guid shot(kShotPrefab);
        if (!shot.IsNil())
        {
            self.scene.prefabs.spawn(shot, from, facing(way));
        }
        Audio::playOneShot3D(Guid(kEnemyShotSound), from);
    }

    // A path toward the player twice a second, or sooner when the player has moved off the last
    // one's end, stopping `arrive` short of it.
    private void chase(float dt, const Float3 &in here, const Float3 &in target, float arrive)
    {
        m_repath -= dt;
        float mx = target.x - m_pathEnd.x;
        float mz = target.z - m_pathEnd.z;
        if (m_repath <= 0.0f || mx * mx + mz * mz > 1.0f)
        {
            // The goal on the ground: the player's position is its body's middle, 0.9 m up, and a
            // goal that high finds no path.
            m_agent.navigateAt(target.x, here.y, target.z, speed, arrive);
            m_pathEnd = target;
            m_repath = 0.5f;
        }
        float vx = m_agent.velocityX();
        float vz = m_agent.velocityZ();
        if (vx * vx + vz * vz > 0.04f)
        {
            face(vx, vz);
        }
    }

    private void halt(float dx, float dz)
    {
        m_agent.stop();
        m_repath = 0.0f;
        face(dx, dz);
    }

    // Whether nothing solid stands between its eyes and the player's.
    private bool canSee(const Float3 &in here, const Float3 &in target)
    {
        Float3 eye = Float3(here.x, here.y + 1.5f, here.z);
        Float3 to = Float3(target.x - eye.x, target.y + 0.6f - eye.y, target.z - eye.z);
        float length = Float3::Length(to);
        if (length < 0.01f)
        {
            return true;
        }
        RayCastHit hit = self.scene.physics.rayCast(eye, Float3::DivScalar(to, length), length, 0xFFFFFFFF,
                                                    self.findChildByName("Body"));
        if (!hit.hit)
        {
            return true;
        }
        // Its own body aside, what the ray found is the player only if it belongs to the player.
        return Entity::Equals(rootOf(hit.entity()), m_player);
    }

    void onDamage(Float4 blow)
    {
        if (dead())
        {
            return;
        }
        health -= blow.w;
        self.scene.events.emit("Hit", 1);
        if (health > 0.0f)
        {
            oneShot(kHitClip);
            return;
        }
        // Down: it stops, falls, and no longer counts as a target.
        m_deadFor = 0.0f;
        if (m_agent !is null)
        {
            m_agent.stop();
        }
        Entity body = self.findChildByName("Body");
        if (body.isValid())
        {
            RigidBodyComponent::removeFrom(body);
        }
        Audio::playOneShot3D(Guid(kEnemyDownSound), self.worldPosition());
        if (m_animated.isValid())
        {
            Guid death(m_clips[kDeathClip]);
            self.scene.animation.stopOneShot(m_animated);
            self.scene.animation.setClip(m_animated, death, 0.1f);
            m_deathLength = self.scene.animation.clipLength(death);
        }
        self.scene.events.emit("EnemyDown", 1);
    }

    // Faces along (x, z): the model looks down -Z, as the camera does.
    private void face(float x, float z)
    {
        if (x * x + z * z > 0.0001f)
        {
            self.setRotation(yawOf(Math::RadiansToDegrees(Math::Atan2(-x, -z))));
        }
    }

    private void play(int clip)
    {
        if (clip == m_clip || !m_animated.isValid())
        {
            return;
        }
        m_clip = clip;
        self.scene.animation.setClip(m_animated, Guid(m_clips[clip]), 0.2f);
    }

    private void oneShot(int clip)
    {
        if (m_animated.isValid())
        {
            self.scene.animation.playOneShot(m_animated, Guid(m_clips[clip]));
        }
    }

    // Shows the weapon it carries and hides the rest; remembers the shown one as its muzzle.
    private void showWeapon(Entity entity)
    {
        for (Entity child = entity.firstChild(); child.isValid(); child = child.nextSibling())
        {
            string name = child.name();
            MeshComponent@ mesh = MeshComponent::of(child);
            if (mesh !is null && isHandWeapon(name))
            {
                bool shown = name == weapon;
                mesh.visible = shown;
                if (shown)
                {
                    m_gun = child;
                }
            }
            showWeapon(child);
        }
    }
}
