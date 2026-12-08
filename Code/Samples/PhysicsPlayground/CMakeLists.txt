# PhysicsPlayground - physics consumer proof: crates/trigger/sweeper/raycast shove on the physics
# plugin with its Jolt backend, drawn via the physics debug wireframes.
add_executable(PhysicsPlayground main.cpp)

target_link_libraries(PhysicsPlayground PRIVATE
    Foundation::Core
    Foundation::Runtime
    Foundation::Runtime.Client
    Foundation::Shell.SDL3 Foundation::Runtime.Desktop
    Foundation::Graphics
    Foundation::Graphics.Gpu
    Engine::DefaultApp
    Foundation::Scene
    Engine::Scene
    Engine::Render
    Foundation::Physics Plugins::PhysicsJolt.Foundation # Jolt's cook, for the ramp and the boulder
    Foundation::GUI Foundation::GUI.Resources Engine::GUI # the HUD canvas, the nameplate billboard, the kiosk panel
    Foundation::Policy)
util_copy_sdl3_dll(PhysicsPlayground)

# Physics, its Jolt backend and Dear ImGui, which the app loads as plugins (their parts linked, and
# the registry listing them).
util_link_plugins(PhysicsPlayground ROLE player PLUGINS physics_jolt physics imgui)
