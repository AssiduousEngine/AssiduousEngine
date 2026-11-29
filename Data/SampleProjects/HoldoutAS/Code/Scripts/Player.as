// The player: first-person look and movement on a character controller. Look turns the body (yaw)
// and tilts the eye, its child (pitch); movement steers the body's velocity toward where the stick
// or the keys point, quick on the ground and loose in the air, with a jump that forgives a late
// press and a step off a ledge. It acts only while a run is being played, which the game says by
// letting time run: behind a menu (the title, pause, the end of a run) the yard is held still and
// the pointer is free, and the player then reads nothing.
//
// Its health is the game's to show, so every change goes out as "PlayerHealth", the health and the
// most it can be; a blow also reports "PlayerHurt" for the red edges, and at none the run is over.
// A shot or a punch reaches it as a "Damage" message, a health pack as "Heal".
const string kHurt = "637f8f7d-b578-410b-8f91-35aa57cee988";

Quaternion yaw(float degrees)
{
    return Quaternion::FromAxisAngle(Float3(0.0f, 1.0f, 0.0f), Math::DegreesToRadians(degrees));
}

Quaternion pitch(float degrees)
{
    return Quaternion::FromAxisAngle(Float3(1.0f, 0.0f, 0.0f), Math::DegreesToRadians(degrees));
}

// The yaw, in degrees, of a rotation about +Y.
float yawOf(const Quaternion &in q)
{
    return Math::RadiansToDegrees(2.0f * Math::Atan2(q.y, q.w));
}

// `current` moved toward `target` by at most `step`.
float approach(float current, float target, float step)
{
    if (current < target)
    {
        return Math::Min(current + step, target);
    }
    return Math::Max(current - step, target);
}

class Player : EntityBehavior
{
    private Entity self;
    private Entity m_eye;
    private CharacterComponent@ m_body;
    private float m_yaw = 0.0f;
    private float m_pitch = 0.0f;
    private float m_velocityX = 0.0f;
    private float m_velocityZ = 0.0f;
    private float m_sinceGrounded = 1000.0f;
    private float m_sinceJumpPressed = 1000.0f;

    [100.0, "Health at the start"] float health;
    [100.0, "The most health the player can have"] float maxHealth;
    [4.5, "Walking speed, metres a second"] float walkSpeed;
    [7.5, "Sprinting speed, metres a second"] float sprintSpeed;
    [45.0, "How quickly the body reaches its speed on the ground, metres a second each second"] float acceleration;
    [10.0, "How quickly it steers in the air"] float airAcceleration;
    [5.2, "Take-off speed of a jump, metres a second"] float jumpSpeed;
    [0.12, "Mouse look, degrees a pixel"] float mouseDegrees;
    [160.0, "Stick look at full tilt, degrees a second"] float stickDegrees;

    Player(Entity entity) { self = entity; }

    void onStart()
    {
        @m_body = CharacterComponent::of(self);
        m_eye = self.findChildByName("Eye");
        m_yaw = yawOf(self.rotation());
        showHealth();
    }

    private bool alive() { return health > 0.0f; }

    private void showHealth()
    {
        self.scene.events.emit("PlayerHealth", Float4(health, maxHealth, 0.0f, 0.0f));
    }

    // Heals by `amount`, up to the most; nothing happens when there is nothing to heal.
    void onHeal(float amount)
    {
        if (!alive() || health >= maxHealth)
        {
            return;
        }
        health = Math::Min(maxHealth, health + amount);
        showHealth();
    }

    void onDamage(Float4 blow)
    {
        if (!alive())
        {
            return;
        }
        health = Math::Max(0.0f, health - blow.w);
        Audio::playOneShot(Guid(kHurt), AudioBus::Effects, 0.8f, 0.94f + 0.12f * Random::value());
        Input::rumble(0.6f, 0.3f, 0.2f);
        showHealth();
        self.scene.events.emit("PlayerHurt", health);
    }

    void onUpdate(float dt)
    {
        if (m_body is null || dt <= 0.0f)
        {
            return;
        }
        // Behind the game's menus the player does nothing; the game holds the pointer then.
        if (run::timeScale() <= 0.0f || !alive())
        {
            m_body.move(0.0f, 0.0f);
            return;
        }
        look(dt);
        move(dt);
    }

    private void look(float dt)
    {
        Float2 mouse = Input::value2D("Look");
        Float2 drag = Input::value2D("TouchLook"); // a drag on a touch screen, in the mouse's units
        Float2 stick = Input::value2D("LookStick");
        m_yaw -= (mouse.x + drag.x) * mouseDegrees + stick.x * stickDegrees * dt;
        m_pitch -= (mouse.y + drag.y) * mouseDegrees - stick.y * stickDegrees * dt;
        m_pitch = Math::Clamp(m_pitch, -85.0f, 85.0f);
        self.setRotation(yaw(m_yaw));
        if (m_eye.isValid())
        {
            m_eye.setRotation(pitch(m_pitch));
        }
    }

    private void move(float dt)
    {
        bool grounded = m_body.grounded();
        m_sinceGrounded = grounded ? 0.0f : m_sinceGrounded + dt;
        m_sinceJumpPressed = Input::wasPressed("Jump") ? 0.0f : m_sinceJumpPressed + dt;

        // The stick's forward is the way the body faces; right is a quarter turn clockwise.
        Float2 stick = Input::value2D("Move");
        float speed = Input::isDown("Sprint") && stick.y > 0.3f ? sprintSpeed : walkSpeed;
        float radians = Math::DegreesToRadians(m_yaw);
        float forwardX = -Math::Sin(radians);
        float forwardZ = -Math::Cos(radians);
        float rightX = -forwardZ;
        float rightZ = forwardX;
        float wantedX = (forwardX * stick.y + rightX * stick.x) * speed;
        float wantedZ = (forwardZ * stick.y + rightZ * stick.x) * speed;
        float rate = (grounded ? acceleration : airAcceleration) * dt;
        m_velocityX = approach(m_velocityX, wantedX, rate);
        m_velocityZ = approach(m_velocityZ, wantedZ, rate);
        m_body.move(m_velocityX, m_velocityZ);

        // Jump: a press a moment before landing counts, and so does one just after a ledge.
        if (m_sinceJumpPressed <= 0.15f && m_sinceGrounded <= 0.12f)
        {
            m_body.jump(jumpSpeed);
            m_sinceJumpPressed = 1000.0f;
            m_sinceGrounded = 1000.0f;
        }
    }
}
