// A practice target: flashes red when shot, and counts its hits in the log.
//
// What can be hurt takes a "Damage" message, a Float4 of where the blow landed and how much it
// does. The C# game called an IDamageable through a registry, which one assembly made possible;
// each AngelScript behaviour is a module of its own, so a shot addresses what it struck by entity
// (Weapon.as walks up from the collider it hit), and whatever was hurt reports "Hit" itself, for
// the marker round the crosshair.
void tintTree(Entity entity, Color colour)
{
    MeshComponent@ mesh = MeshComponent::of(entity);
    if (mesh !is null)
    {
        mesh.color = colour;
    }
    for (Entity child = entity.firstChild(); child.isValid(); child = child.nextSibling())
    {
        tintTree(child, colour);
    }
}

Color rgba(float r, float g, float b, float a)
{
    Color colour;
    colour.r = r;
    colour.g = g;
    colour.b = b;
    colour.a = a;
    return colour;
}

class Target : EntityBehavior
{
    private Entity self;
    private Entity m_model;
    private float m_flash = 0.0f;
    private int m_hits = 0;

    Target(Entity entity) { self = entity; }

    void onStart()
    {
        m_model = self.firstChild();
    }

    void onDamage(Float4 blow)
    {
        m_hits += 1;
        m_flash = 0.15f;
        self.scene.events.emit("Hit", 1);
        Log::info("AngelScript Target: " + self.name() + " hit " + m_hits + " times");
    }

    void onUpdate(float dt)
    {
        if (m_flash <= 0.0f)
        {
            return;
        }
        m_flash -= dt;
        // Every mesh of the target's model, tinted: red while it flashes, its own colour after.
        Color colour = m_flash > 0.0f ? rgba(1.0f, 0.25f, 0.2f, 1.0f) : rgba(1.0f, 1.0f, 1.0f, 1.0f);
        for (Entity child = m_model; child.isValid(); child = child.nextSibling())
        {
            tintTree(child, colour);
        }
    }
}
