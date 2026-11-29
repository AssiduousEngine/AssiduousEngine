// Something lying in the yard, turning slowly: a weapon, which walked over gives the player the
// weapon (or more rounds for it), or a health pack (`heal`), which heals the player when they are
// hurt. Taken, it comes back after `respawnSeconds`.
//
// A health pack waits for a player who needs it. The C# version asked the player's behaviour
// outright (Heal returned false at full health); here it keeps what the player last reported on
// the "PlayerHealth" event, so a pack taken in the same frame the player reaches full health is
// the one difference from the C# game.
const string kPickupWeapon = "2da5685f-9aec-4939-8c7d-4de94265879d";
const string kPickupHealth = "af07c18d-a391-4706-b903-7d4d5d4dd51c";

Quaternion yaw(float degrees)
{
    return Quaternion::FromAxisAngle(Float3(0.0f, 1.0f, 0.0f), Math::DegreesToRadians(degrees));
}

class Pickup : EntityBehavior
{
    private Entity self;
    private Entity m_player;
    private Float3 m_home;
    private float m_time = 0.0f;
    private float m_gone = -1.0f;
    private float m_playerHealth = 0.0f;
    private float m_playerMost = 0.0f;

    [1, "The weapon it gives: 0 pistol, 1 SMG, 2 shotgun"] int weapon;
    [0.0, "Health it gives instead of a weapon; 0 for a weapon"] float heal;
    [1.4, "How near the player must come, metres"] float reach;
    [25.0, "Seconds before it is back once taken"] float respawnSeconds;

    Pickup(Entity entity) { self = entity; }

    void onStart()
    {
        m_home = self.position();
        m_player = self.scene.find("Player");
    }

    void onPlayerHealth(Float4 health)
    {
        m_playerHealth = health.x;
        m_playerMost = health.y;
    }

    void onUpdate(float dt)
    {
        m_time += dt;
        if (m_gone >= 0.0f)
        {
            m_gone += dt;
            if (m_gone >= respawnSeconds)
            {
                m_gone = -1.0f;
                show(true);
            }
            return;
        }
        self.setRotation(yaw(m_time * 90.0f));
        self.setPosition(m_home.x, m_home.y + 0.1f + 0.08f * Math::Sin(m_time * 2.5f), m_home.z);
        // Only while a run is being played: the game holds the yard still behind its menus.
        if (!m_player.isValid() || run::timeScale() <= 0.0f)
        {
            return;
        }
        Float3 at = m_player.worldPosition();
        Float3 here = self.worldPosition();
        float dx = at.x - here.x;
        float dz = at.z - here.z;
        if (dx * dx + dz * dz > reach * reach)
        {
            return;
        }
        if (heal > 0.0f)
        {
            if (m_playerMost <= 0.0f || m_playerHealth >= m_playerMost)
            {
                return;
            }
            m_player.send("Heal", heal);
            Audio::playOneShot(Guid(kPickupHealth), AudioBus::Effects, 0.8f);
        }
        else
        {
            m_player.send("GiveWeapon", Math::ClampInt(weapon, 0, 2));
            Audio::playOneShot(Guid(kPickupWeapon), AudioBus::Effects, 0.8f);
        }
        m_gone = 0.0f;
        show(false);
    }

    private void show(bool shown)
    {
        for (Entity child = self.firstChild(); child.isValid(); child = child.nextSibling())
        {
            child.setActive(shown);
        }
    }
}
