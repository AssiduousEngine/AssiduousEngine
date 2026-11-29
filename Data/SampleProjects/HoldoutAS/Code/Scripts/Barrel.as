// An exploding barrel: a few hits set it off. It blows apart, hurting everything near it, the more
// the nearer, other barrels included, so a row can go off together; its light flashes, pads rumble,
// and what is left is the kit's spilled barrel. Its children: Body (the collider shots hit), Model
// (the barrel), Spilled (shown once it has gone) and Flash (its light).
//
// The C# version read a registry of everything that could be hurt. Here the blast asks physics what
// its bodies are (overlapSphere) and sends each one's entity a "Damage" message, with the player
// added by name: a character controller is not a physics body, so a sphere never finds it.
const string kExplosion = "9dec6feb-c35d-4590-890d-207492460e0f";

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

class Barrel : EntityBehavior
{
    private Entity self;
    private Entity m_model;
    private Entity m_spilled;
    private Entity m_body;
    private LightComponent@ m_flash;
    private float m_flashLeft = 0.0f;
    private bool m_gone = false;

    [30.0, "Damage it takes to go off"] float health;
    [4.5, "How far the blast reaches, metres"] float radius;
    [90.0, "Damage at the middle of the blast, falling to none at its edge"] float blastDamage;

    Barrel(Entity entity) { self = entity; }

    void onStart()
    {
        m_model = self.findChildByName("Model");
        m_spilled = self.findChildByName("Spilled");
        m_body = self.findChildByName("Body");
        Entity flash = self.findChildByName("Flash");
        if (flash.isValid())
        {
            @m_flash = LightComponent::of(flash);
        }
        if (m_spilled.isValid())
        {
            m_spilled.setActive(false);
        }
    }

    void onDamage(Float4 blow)
    {
        if (m_gone)
        {
            return;
        }
        health -= blow.w;
        self.scene.events.emit("Hit", 1);
        if (health <= 0.0f)
        {
            explode();
        }
    }

    private void explode()
    {
        m_gone = true;
        if (m_model.isValid())
        {
            m_model.setActive(false);
        }
        if (m_spilled.isValid())
        {
            m_spilled.setActive(true);
        }
        if (m_body.isValid())
        {
            RigidBodyComponent::removeFrom(m_body);
        }
        m_flashLeft = 0.25f;
        Input::rumble(0.9f, 0.6f, 0.4f);

        // Everything near, hurt by how near: the middle of the barrel, half a metre up.
        Float3 centre = self.worldPosition();
        centre.y += 0.5f;
        Audio::playOneShot3D(Guid(kExplosion), centre);
        array<Entity> struck;
        array<Entity>@ near = self.scene.physics.overlapSphere(centre, radius);
        if (near !is null)
        {
            for (uint i = 0; i < near.length(); ++i)
            {
                hurt(rootOf(near[i]), centre, struck);
            }
        }
        hurt(self.scene.find("Player"), centre, struck);
    }

    // One blow on `entity`, unless it is this barrel or has been struck by this blast already: a
    // sphere reports an enemy's collider and its own body alike, and both walk up to one root.
    private void hurt(Entity entity, const Float3 &in centre, array<Entity> &inout struck)
    {
        if (!entity.isValid() || Entity::Equals(entity, self))
        {
            return;
        }
        for (uint i = 0; i < struck.length(); ++i)
        {
            if (Entity::Equals(struck[i], entity))
            {
                return;
            }
        }
        struck.insertLast(entity);
        float distance = Float3::Distance(entity.worldPosition(), centre);
        float share = 1.0f - Math::Clamp(distance / radius, 0.0f, 1.0f);
        entity.send("Damage", Float4(centre.x, centre.y, centre.z, blastDamage * share));
    }

    void onUpdate(float dt)
    {
        if (m_flashLeft <= 0.0f || m_flash is null)
        {
            return;
        }
        m_flashLeft -= dt;
        m_flash.intensity = m_flashLeft > 0.0f ? 120.0f * (m_flashLeft / 0.25f) : 0.0f;
    }
}
