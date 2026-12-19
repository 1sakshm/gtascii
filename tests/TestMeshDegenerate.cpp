// Degenerate and hostile mesh input: the loader must reject malformed files
// with a line number, validateMesh() must report structural problems, and the
// renderer must stay finite and in bounds whatever geometry it is given.
#include "TestHarness.h"
#include "Graphics/CharRamp.h"
#include "Graphics/Framebuffer.h"
#include "Graphics/Material.h"
#include "Graphics/Mesh.h"
#include "Graphics/ObjLoader.h"
#include "Graphics/Renderer.h"

#include <cmath>
#include <limits>
#include <stdexcept>
#include <string>

using namespace av;

namespace {

struct Lib {
    MaterialLibrary materials;
    MaterialId red;
    Lib()
    {
        Material m;
        m.name = "red";
        m.albedo = {1, 0, 0};
        red = materials.add(m);
    }
};

Camera camera()
{
    Camera cam;
    cam.position = {0, 0, 5};
    cam.target = {0, 0, 0};
    return cam;
}

// Renders `mesh` and checks every cell and every sample depth is sane.
bool rendersFinite(const Lib& lib, const Mesh& mesh, RenderStats* stats = nullptr)
{
    Renderer r(lib.materials, *findRamp("standard"));
    Framebuffer fb;
    r.beginFrame(48, 24, camera(), SceneLighting{});
    r.drawMesh(mesh, Mat4::identity());
    if (stats) *stats = r.stats();
    for (int y = 0; y < r.sampleHeight(); ++y) {
        for (int x = 0; x < r.sampleWidth(); ++x) {
            if (std::isnan(r.sampleDepth(x, y))) return false;
        }
    }
    r.resolve(fb);
    for (const Cell& c : fb.cells()) {
        if (std::isnan(c.depth)) return false;
    }
    return fb.width() == 48 && fb.height() == 24;
}

bool throwsWithLine(const char* obj, const Lib& lib)
{
    try {
        (void)parseObj(obj, lib.materials, lib.red);
    } catch (const std::runtime_error& e) {
        return std::string(e.what()).find("OBJ line") != std::string::npos;
    }
    return false;
}

} // namespace

TEST_CASE("Mesh validation: builder output is clean")
{
    Lib lib;
    Mesh m;
    MeshBuilder b(m);
    b.addBox(AABB({-1, -1, -1}, {1, 1, 1}), lib.red);
    b.addTorus({0, 0, 0}, 1.2f, 0.3f, 16, 8, lib.red);
    const MeshReport rep = validateMesh(m);
    CHECK(rep.ok());
    CHECK_EQ(rep.triangles, m.triangleCount());
    CHECK_EQ(rep.badIndices, std::size_t{0});
    CHECK_EQ(rep.unusedVertices, std::size_t{0});
    CHECK(rep.boundsCoverVertices);
}

TEST_CASE("Mesh validation: catches bad indices, count mismatches, NaN and stale bounds")
{
    Lib lib;
    Mesh m;
    MeshBuilder(m).addTriangle({0, 0, 0}, {1, 0, 0}, {0, 1, 0}, lib.red);
    CHECK(validateMesh(m).ok());

    Mesh bad = m;
    bad.indices[2] = 99;
    CHECK(!validateMesh(bad).ok());
    CHECK_EQ(validateMesh(bad).badIndices, std::size_t{1});

    Mesh mismatch = m;
    mismatch.triangleMaterials.push_back(lib.red);
    CHECK(validateMesh(mismatch).materialCountMismatch);
    CHECK(!validateMesh(mismatch).ok());

    Mesh ragged = m;
    ragged.indices.push_back(0);
    CHECK(validateMesh(ragged).indexCountNotMultipleOf3);

    Mesh nan = m;
    nan.vertices[1].position.x = std::numeric_limits<float>::quiet_NaN();
    CHECK_EQ(validateMesh(nan).nonFiniteVertices, std::size_t{1});
    CHECK(!validateMesh(nan).ok());

    Mesh stale = m;
    stale.vertices[0].position = {50, 0, 0}; // moved without computeBounds()
    CHECK(!validateMesh(stale).boundsCoverVertices);
    stale.computeBounds();
    CHECK(validateMesh(stale).boundsCoverVertices);
}

TEST_CASE("Mesh validation: zero-area triangles are counted, not errors")
{
    Lib lib;
    Mesh m;
    MeshBuilder b(m);
    b.addTriangle({0, 0, 0}, {1, 0, 0}, {2, 0, 0}, lib.red); // collinear
    b.addTriangle({1, 1, 1}, {1, 1, 1}, {1, 1, 1}, lib.red); // one point
    const MeshReport rep = validateMesh(m);
    CHECK(rep.ok());
    CHECK_EQ(rep.degenerateTriangles, std::size_t{2});
    // The flat normal of a zero-area triangle is zero, not NaN.
    for (const Vertex& v : m.vertices) CHECK(std::isfinite(v.normal.x) && std::isfinite(v.normal.y));
}

TEST_CASE("ObjLoader: malformed files are rejected with a line number")
{
    Lib lib;
    CHECK(throwsWithLine("v 0 0 0\nv 1 0 0\nv 0 1 0\nf 1 2 4\n", lib));      // index past the end
    CHECK(throwsWithLine("v 0 0 0\nv 1 0 0\nv 0 1 0\nf 0 1 2\n", lib));      // OBJ indices start at 1
    CHECK(throwsWithLine("v 0 0 0\nv 1 0 0\nv 0 1 0\nf -4 1 2\n", lib));     // negative past the start
    CHECK(throwsWithLine("v 0 0 0\nv 1 0 0\nf 1 2\n", lib));                 // fewer than 3 vertices
    CHECK(throwsWithLine("v 0 0\n", lib));                                   // short vertex
    CHECK(throwsWithLine("v 0 zero 0\n", lib));                              // not a number
    CHECK(throwsWithLine("v 0 0 0\nv 1 0 0\nv 0 1 0\nf 1 2 3//9\n", lib));   // normal index past the end
}

TEST_CASE("ObjLoader: degenerate but well-formed faces load and validate")
{
    Lib lib;
    const Mesh m = parseObj("v 0 0 0\nv 1 0 0\nv 2 0 0\nf 1 2 3\nf 1 1 1\n", lib.materials, lib.red);
    CHECK_EQ(m.triangleCount(), std::size_t{2});
    const MeshReport rep = validateMesh(m);
    CHECK(rep.ok());
    CHECK_EQ(rep.degenerateTriangles, std::size_t{2});
}

TEST_CASE("Renderer: degenerate, huge, behind-camera and NaN geometry stay finite")
{
    Lib lib;
    RenderStats st;

    Mesh flat;
    MeshBuilder(flat).addTriangle({-1, 0, 0}, {0, 0, 0}, {1, 0, 0}, lib.red);
    CHECK(rendersFinite(lib, flat, &st));
    CHECK_EQ(st.samplesWritten, std::size_t{0});

    Mesh empty;
    CHECK(rendersFinite(lib, empty, &st));
    CHECK_EQ(st.trianglesSubmitted, std::size_t{0});

    Mesh huge;
    MeshBuilder(huge).addQuad({-1e7f, -1e7f, 0}, {1e7f, -1e7f, 0}, {1e7f, 1e7f, 0}, {-1e7f, 1e7f, 0}, lib.red);
    CHECK(rendersFinite(lib, huge, &st));
    CHECK(st.samplesWritten > 0); // fills the screen after clipping

    Mesh through; // crosses the camera plane: needs near-plane clipping
    MeshBuilder(through).addTriangle({-1, -1, 10}, {1, -1, 10}, {0, 1, -10}, lib.red);
    CHECK(rendersFinite(lib, through));

    Mesh behind;
    MeshBuilder(behind).addTriangle({-1, -1, 8}, {1, -1, 8}, {0, 1, 8}, lib.red);
    CHECK(rendersFinite(lib, behind, &st));
    CHECK_EQ(st.samplesWritten, std::size_t{0});

    Mesh nan;
    MeshBuilder(nan).addTriangle({-1, -1, 0}, {1, -1, 0}, {0, 1, 0}, lib.red);
    MeshBuilder(nan).addTriangle({-1, -1, 0}, {1, -1, 0}, {0, 1, 0}, lib.red);
    nan.vertices[0].position.y = std::numeric_limits<float>::quiet_NaN();
    nan.vertices[4].position.x = std::numeric_limits<float>::infinity();
    nan.computeBounds();
    CHECK(rendersFinite(lib, nan));
}
