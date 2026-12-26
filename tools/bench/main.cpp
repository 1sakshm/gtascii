// gtascii-bench: measurements for the technical note (docs/TECHNICAL_NOTE.md).
//
//   gtascii-bench render   frame time against triangle count, at three terminal sizes
//   gtascii-bench net      bytes per player per second against the number of players
//   gtascii-bench all      both (default)
//
// Output is JSON on stdout, so it can be plotted or pasted into the note.
// Every number comes from the real engine: the same Renderer, AnsiPresenter,
// ServerWorld and protocol encoders the game uses.
#include "Core/FileUtil.h"
#include "Graphics/AnsiPresenter.h"
#include "Graphics/CharRamp.h"
#include "Graphics/Framebuffer.h"
#include "Graphics/Material.h"
#include "Graphics/Mesh.h"
#include "Graphics/Renderer.h"
#include "GameTypes.h"
#include "Protocol.h"
#include "ServerWorld.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>

using namespace av;
using Clock = std::chrono::steady_clock;

namespace {

double msSince(Clock::time_point t0)
{
    return std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
}

double median(std::vector<double> v)
{
    std::sort(v.begin(), v.end());
    return v.empty() ? 0.0 : v[v.size() / 2];
}

// A 6 x 6 grid of spheres that fills the view. Sphere detail sets the triangle count.
void benchRender(const std::filesystem::path& root)
{
    MaterialLibrary materials;
    materials.loadFile(root / "assets/materials/materials.json");
    const char* mats[6] = {"demo_red", "demo_green", "demo_blue", "demo_yellow", "demo_magenta", "demo_cyan"};
    Mesh floor;
    MeshBuilder(floor).addBox(AABB({-12, -0.2f, -12}, {12, 0, 12}), materials.require("demo_floor"));

    struct Size { int cols, rows; };
    const Size sizes[3] = {{120, 36}, {160, 48}, {240, 67}};
    const int details[6] = {4, 8, 16, 32, 64, 110}; // rings; segments = 2 * rings

    std::printf("  \"render\": [\n");
    bool first = true;
    for (const Size sz : sizes) {
        for (const int rings : details) {
            Mesh sphere;
            MeshBuilder(sphere).addEllipsoid({0, 0, 0}, {0.9f, 0.9f, 0.9f}, rings, rings * 2, materials.require("demo_white"));
            std::vector<Mesh> balls(6, sphere);
            for (int m = 0; m < 6; ++m) {
                Mesh& b = balls[static_cast<std::size_t>(m)];
                for (auto& mt : b.triangleMaterials) mt = materials.require(mats[m]);
            }
            Renderer renderer(materials, *findRamp("standard"));
            AnsiPresenter presenter;
            Framebuffer fb;
            std::vector<double> drawMs, resolveMs, encodeMs, bytes;
            std::size_t tris = 0, rasterized = 0;
            const int warm = 10, frames = 90;
            for (int f = 0; f < warm + frames; ++f) {
                const float t = static_cast<float>(f) / 60.0f;
                Camera cam;
                cam.target = {0, 1.0f, 0};
                cam.position = {std::sin(t * 0.5f) * 3.0f, 7.5f, 11.0f};
                SceneLighting light = SceneLighting::timeOfDay(17.5f);
                light.time = t;
                const auto t0 = Clock::now();
                renderer.beginFrame(sz.cols, sz.rows, cam, light);
                renderer.drawMesh(floor, Mat4::identity());
                for (int i = 0; i < 36; ++i) {
                    const Vec3 p{(i % 6 - 2.5f) * 2.0f, 1.0f, (i / 6 - 2.5f) * 2.0f};
                    renderer.drawMesh(balls[static_cast<std::size_t>(i % 6)],
                                      Mat4::translation(p) * Mat4::rotationAxis({0, 1, 0}, t + static_cast<float>(i)));
                }
                const double d = msSince(t0);
                const auto t1 = Clock::now();
                renderer.resolve(fb);
                const double r = msSince(t1);
                const auto t2 = Clock::now();
                const std::string& out = presenter.encode(fb);
                const double e = msSince(t2);
                if (f >= warm) {
                    drawMs.push_back(d);
                    resolveMs.push_back(r);
                    encodeMs.push_back(e);
                    bytes.push_back(static_cast<double>(out.size()));
                    tris = renderer.stats().trianglesSubmitted;
                    rasterized = renderer.stats().trianglesRasterized;
                }
            }
            std::printf("%s    {\"cols\": %d, \"rows\": %d, \"triangles\": %zu, \"rasterized\": %zu, \"drawMs\": %.3f, "
                        "\"resolveMs\": %.3f, \"encodeMs\": %.3f, \"frameMs\": %.3f, \"bytesPerFrame\": %.0f}",
                        first ? "" : ",\n", sz.cols, sz.rows, tris, rasterized, median(drawMs), median(resolveMs),
                        median(encodeMs), median(drawMs) + median(resolveMs) + median(encodeMs), median(bytes));
            std::fflush(stdout);
            first = false;
        }
    }
    std::printf("\n  ]");
}

// Players run in circles through the real simulation (with traffic and pedestrians).
// Every 1/snapshotRate s each player gets the snapshot the server would send.
void benchNet(const std::filesystem::path& root)
{
    const int counts[5] = {1, 2, 4, 8, 16};
    std::printf("  \"net\": [\n");
    bool first = true;
    for (const int n : counts) {
        server::ServerConfig config;
        config.maxPlayers = 32;
        config.dayLengthMinutes = 0.0f;
        config.savePath = (std::filesystem::temp_directory_path() / "gtascii_bench_net.json").string();
        std::filesystem::remove(config.savePath);
        server::ServerWorld world(config, root);
        std::vector<Entity> players;
        for (int i = 0; i < n; ++i) {
            std::string error;
            const Entity p = world.joinPlayer("Bench" + std::to_string(i), "", static_cast<std::uint32_t>(i),
                                              static_cast<std::uint32_t>(i + 1), error);
            if (p == kNullEntity) {
                std::fprintf(stderr, "join failed: %s\n", error.c_str());
                return;
            }
            players.push_back(p);
        }
        const float dt = 1.0f / static_cast<float>(config.tickRate);
        const int ticks = config.tickRate * 20; // 20 simulated seconds
        double snapTimer = 0.0;
        std::size_t snapBytes = 0, snapCount = 0, maxSnap = 0, entities = 0;
        std::uint32_t seq = 0;
        std::vector<proto::InputFrame> window;
        std::size_t inputBytes = 0, inputPackets = 0;
        for (int t = 0; t < ticks; ++t) {
            const float time = static_cast<float>(t) * dt;
            // inputs: the client sends one packet per 1/60 s input step, carrying the last 4 frames
            for (int k = 0; k < 2; ++k) {
                for (std::size_t i = 0; i < players.size(); ++i) {
                    proto::InputFrame f;
                    f.seq = ++seq;
                    const float a = time * 0.6f + static_cast<float>(i);
                    f.moveX = static_cast<std::int8_t>(std::lround(std::cos(a) * 127.0f));
                    f.moveZ = static_cast<std::int8_t>(std::lround(std::sin(a) * 127.0f));
                    f.buttons = proto::Buttons::Run;
                    world.queueInput(players[i], {f});
                    if (i == 0) {
                        window.push_back(f);
                        if (window.size() > 4) window.erase(window.begin());
                        inputBytes += proto::encodeInputs(1u, window).size();
                        ++inputPackets;
                    }
                }
            }
            world.tick(dt);
            (void)world.takeEvents();
            snapTimer += dt;
            if (snapTimer >= 1.0 / config.snapshotRate - 1e-6) {
                snapTimer -= 1.0 / config.snapshotRate;
                if (t < config.tickRate * 2) continue; // let the world fill in first
                for (const Entity p : players) {
                    const proto::Snapshot s = world.buildSnapshot(p);
                    const std::size_t b = proto::encodeSnapshot(1u, s).size();
                    snapBytes += b;
                    maxSnap = std::max(maxSnap, b);
                    entities += s.entities.size();
                    ++snapCount;
                }
            }
        }
        const double avgSnap = static_cast<double>(snapBytes) / static_cast<double>(snapCount);
        const double avgInput = static_cast<double>(inputBytes) / static_cast<double>(inputPackets);
        const double udpIp = 28.0; // IPv4 + UDP headers per datagram
        const double down = (avgSnap + udpIp) * config.snapshotRate;
        const double up = (avgInput + udpIp) * 60.0;
        std::printf("%s    {\"players\": %d, \"avgSnapshotBytes\": %.1f, \"maxSnapshotBytes\": %zu, \"entitiesPerSnapshot\": %.1f, "
                    "\"downBytesPerSec\": %.0f, \"downKbps\": %.1f, \"inputPacketBytes\": %.1f, \"upBytesPerSec\": %.0f, "
                    "\"upKbps\": %.1f, \"serverUpKbpsTotal\": %.1f}",
                    first ? "" : ",\n", n, avgSnap, maxSnap, static_cast<double>(entities) / static_cast<double>(snapCount), down,
                    down * 8.0 / 1000.0, avgInput, up, up * 8.0 / 1000.0, down * 8.0 / 1000.0 * n);
        std::fflush(stdout);
        first = false;
        std::filesystem::remove(config.savePath);
    }
    std::printf("\n  ]");
}

} // namespace

int main(int argc, char** argv)
{
    const std::string what = argc > 1 ? argv[1] : "all";
    const auto root = findDataRoot(argv[0], "assets/materials/materials.json");
    if (!root) {
        std::fprintf(stderr, "error: cannot find assets/\n");
        return 1;
    }
    std::printf("{\n");
    if (what == "render" || what == "all") benchRender(*root);
    if (what == "all") std::printf(",\n");
    if (what == "net" || what == "all") benchNet(*root);
    std::printf("\n}\n");
    return 0;
}
