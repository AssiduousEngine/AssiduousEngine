// A gunner's shot: a glowing round that flies straight along the way it was spawned facing, slow
// enough to dodge. It hurts the player when it passes within `radius` of the body's middle, and ends
// there, on anything solid in its path, or after `lifetime` seconds.
Float3 forwardOf(const Quaternion &in q)
{
    return Quaternion::RotateVector(q, Float3(0.0f, 0.0f, -1.0f));
}

class Projectile : EntityBehavior
{
    private Entity self;
    private Entity m_player;
    private float m_age = 0.0f;

    [14.0, "Metres a second"] float speed;
    [10.0, "Damage when it hits the player"] float damage;
    [0.6, "How near the player's middle counts as a hit, metres"] float radius;
    [3.0, "Seconds before it is gone"] float lifetime;

    Projectile(Entity entity) { self = entity; }

    // The player is the entity of that name in the yard: the C# game kept it in a static the
    // moment the player's behaviour started, which a module of its own cannot read.
    void onStart()
    {
        m_player = self.scene.find("Player");
    }

    void onUpdate(float dt)
    {
        m_age += dt;
        if (m_age > lifetime)
        {
            self.destroy();
            return;
        }
        Float3 here = self.worldPosition();
        Float3 way = forwardOf(self.worldRotation());
        float step = speed * dt;
        Float3 next = Float3::Add(here, Float3::MulScalar(way, step));

        // The player: the closest point of this step to the body's middle.
        if (m_player.isValid())
        {
            Float3 body = m_player.worldPosition();
            Float3 toBody = Float3::Sub(body, here);
            float along = Math::Clamp(Float3::Dot(toBody, way), 0.0f, step);
            Float3 nearest = Float3::Add(here, Float3::MulScalar(way, along));
            if (Float3::Distance(nearest, body) < radius)
            {
                m_player.send("Damage", Float4(nearest.x, nearest.y, nearest.z, damage));
                self.destroy();
                return;
            }
        }

        // Anything solid in the way ends it (the player's body is not a physics body here).
        RayCastHit hit = self.scene.physics.rayCast(here, way, step, 0xFFFFFFFF, self);
        if (hit.hit)
        {
            self.destroy();
            return;
        }
        self.setPosition(next);
    }
}
