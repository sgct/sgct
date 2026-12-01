/*****************************************************************************************
 * SGCT                                                                                  *
 * Simple Graphics Cluster Toolkit                                                       *
 *                                                                                       *
 * Copyright (c) 2012-2026                                                               *
 * For conditions of distribution and use, see copyright notice in LICENSE.md            *
 ****************************************************************************************/

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "testhelpers.h"
#include "testviewport.h"
#include <sgct/correction/buffer.h>
#include <sgct/correction/scalable.h>
#include <sgct/opengl.h>
#include <array>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// Meshes that specify a field of view (PERSPECTIVE_LEFT, ...) update the frustums
// through the Engine, which cannot be created in these tests. That code path is covered
// by the image test in visualtests/correction/scalable instead

using namespace sgct;
using namespace sgct::correction;
using Catch::Matchers::WithinAbs;

namespace {
    constexpr Error::Component Comp = Error::Component::Scalable;

    constexpr std::string_view Header =
        "OPENMESH Version 1.1\n"
        "VERTICES 5\n"
        "FACES 4\n"
        "NATIVEXRES 100\n"
        "NATIVEYRES 100\n";

    // Corners of the mesh plus one vertex in the inside. The columns are x, y,
    // intensity, s, and t
    constexpr std::string_view Vertices =
        "0 0 64 1 1\n"
        "100 0 255 1 0\n"
        "100 100 255 0 0\n"
        "0 100 255 0 1\n"
        "60 40 255 0.5 0.5\n";

    constexpr std::string_view Faces =
        "[ 0 1 4 ]\n"
        "[ 1 2 4 ]\n"
        "[ 2 3 4 ]\n"
        "[ 3 0 4 ]\n";

    const std::vector<unsigned int> ExpectedIndices = {
        0, 1, 4,  1, 2, 4,  2, 3, 4,  3, 0, 4
    };

    std::string mesh(std::string_view extraHeader = "") {
        return std::string(Header) + std::string(extraHeader) + std::string(Vertices) +
            std::string(Faces);
    }

    Buffer loadMesh(std::string_view content, BaseViewport& viewport) {
        const test::TempFile file = test::TempFile("mesh.ol", content);
        return generateScalableMesh(file.path(), viewport);
    }

    void checkScalableError(std::string_view content, int code) {
        test::TestViewport vp;
        const test::TempFile file = test::TempFile("mesh.ol", content);
        test::checkError(
            [&]() { generateScalableMesh(file.path(), vp.viewport()); },
            Comp,
            code
        );
    }

    // Checks the vertices of a mesh loaded with the default viewport and orthographic
    // values
    void checkDefaultMesh(const Buffer& buf) {
        CHECK(buf.geometryType == GL_TRIANGLES);
        CHECK(buf.indices == ExpectedIndices);

        REQUIRE(buf.vertices.size() == 5);
        // The texture coordinates are swapped and flipped by the loader
        constexpr std::array<float, 5> ExpectedX = { -1.f, 1.f, 1.f, -1.f, 0.2f };
        constexpr std::array<float, 5> ExpectedY = { -1.f, -1.f, 1.f, 1.f, -0.2f };
        constexpr std::array<float, 5> ExpectedS = { 0.f, 1.f, 1.f, 0.f, 0.5f };
        constexpr std::array<float, 5> ExpectedT = { 0.f, 0.f, 1.f, 1.f, 0.5f };
        constexpr std::array<float, 5> ExpectedColor = {
            64.f / 255.f, 1.f, 1.f, 1.f, 1.f
        };
        for (size_t i = 0; i < buf.vertices.size(); i++) {
            CAPTURE(i);
            const Buffer::Vertex& v = buf.vertices[i];
            CHECK_THAT(v.x, WithinAbs(ExpectedX[i], 1e-6));
            CHECK_THAT(v.y, WithinAbs(ExpectedY[i], 1e-6));
            CHECK_THAT(v.s, WithinAbs(ExpectedS[i], 1e-6));
            CHECK_THAT(v.t, WithinAbs(ExpectedT[i], 1e-6));
            CHECK_THAT(v.r, WithinAbs(ExpectedColor[i], 1e-6));
            CHECK_THAT(v.g, WithinAbs(ExpectedColor[i], 1e-6));
            CHECK_THAT(v.b, WithinAbs(ExpectedColor[i], 1e-6));
            CHECK(v.a == 1.f);
        }
    }
} // namespace

TEST_CASE("Scalable: Missing file", "[correction][scalable]") {
    test::TestViewport vp;
    test::checkError(
        [&]() { generateScalableMesh("does-not-exist.ol", vp.viewport()); },
        Comp,
        2060
    );
}

TEST_CASE("Scalable: Mesh", "[correction][scalable]") {
    test::TestViewport vp;
    const Buffer buf = loadMesh(mesh(), vp.viewport());
    checkDefaultMesh(buf);
}

TEST_CASE("Scalable: Windows line endings", "[correction][scalable]") {
    std::string content;
    for (const char c : mesh()) {
        if (c == '\n') {
            content += '\r';
        }
        content += c;
    }

    test::TestViewport vp;
    const Buffer buf = loadMesh(content, vp.viewport());
    checkDefaultMesh(buf);
}

TEST_CASE("Scalable: Ignored keys", "[correction][scalable]") {
    // These keys are either only logged or not supported. They must not change the mesh
    constexpr std::string_view Ignored =
        "MAPPING NORMALIZED\n"
        "SAMPLING LINEAR\n"
        "PROJECTION PERSPECTIVE\n"
        "SUBVERSION 5\n"
        "GAMMA 2.2\n"
        "DO_NO_WARP 0\n"
        "USE_SPHERE_SAMPLE_COORDINATE_SYSTEM 0\n"
        "FRUSTUM_EULER_ANGLES 0\n"
        "FRUSTUM_EULER_YAW 10\n"
        "FRUSTUM_EULER_PITCH 20\n"
        "FRUSTUM_EULER_ROLL 30\n"
        "PERSPECTIVE_YAW 10\n"
        "PERSPECTIVE_PITCH 20\n"
        "PERSPECTIVE_ROLL 30\n"
        "LABEL Some label\n"
        "APPLY_MASK 0\n"
        "APPLY_BLACK_LEVEL 0\n"
        "APPLY_COLOR 0\n"
        "UNKNOWN_KEY 1\n";

    test::TestViewport vp;
    const Buffer buf = loadMesh(mesh(Ignored), vp.viewport());
    checkDefaultMesh(buf);
}

TEST_CASE("Scalable: Unexpected values only warn", "[correction][scalable]") {
    constexpr std::string_view Unexpected =
        "MAPPING OTHER\n"
        "SAMPLING NEAREST\n"
        "PROJECTION ORTHOGRAPHIC\n"
        "SUBVERSION 4\n"
        "GAMMA 1.8\n"
        "USE_SPHERE_SAMPLE_COORDINATE_SYSTEM 1\n"
        "FRUSTUM_EULER_ANGLES 1\n"
        "APPLY_MASK 1\n"
        "APPLY_BLACK_LEVEL 1\n"
        "APPLY_COLOR 1\n";

    test::TestViewport vp;
    const std::string content =
        "OPENMESH Version 1.0\n" + mesh(Unexpected).substr(Header.find('\n') + 1);
    const Buffer buf = loadMesh(content, vp.viewport());
    checkDefaultMesh(buf);
}

TEST_CASE("Scalable: Additional vertex columns are ignored", "[correction][scalable]") {
    constexpr std::string_view Content =
        "VERTICES 3\n"
        "FACES 1\n"
        "NATIVEXRES 100\n"
        "NATIVEYRES 100\n"
        "0 0 255 1 1 7 8\n"
        "100 0 255 1 0 7 8\n"
        "100 100 255 0 0 7 8\n"
        "[ 0 1 2 ]\n";

    test::TestViewport vp;
    const Buffer buf = loadMesh(Content, vp.viewport());
    CHECK(buf.indices == std::vector<unsigned int>{ 0, 1, 2 });
    REQUIRE(buf.vertices.size() == 3);
    CHECK_THAT(buf.vertices[2].x, WithinAbs(1.f, 1e-6));
    CHECK_THAT(buf.vertices[2].y, WithinAbs(1.f, 1e-6));
    CHECK_THAT(buf.vertices[2].s, WithinAbs(1.f, 1e-6));
    CHECK_THAT(buf.vertices[2].t, WithinAbs(1.f, 1e-6));
}

TEST_CASE("Scalable: Native resolution", "[correction][scalable]") {
    // Vertex positions are relative to the native resolution
    constexpr std::string_view Content =
        "VERTICES 3\n"
        "FACES 1\n"
        "NATIVEXRES 200\n"
        "NATIVEYRES 400\n"
        "0 0 255 0 0\n"
        "100 100 255 0 0\n"
        "200 400 255 0 0\n"
        "[ 0 1 2 ]\n";

    test::TestViewport vp;
    const Buffer buf = loadMesh(Content, vp.viewport());
    REQUIRE(buf.vertices.size() == 3);
    CHECK_THAT(buf.vertices[0].x, WithinAbs(-1.f, 1e-6));
    CHECK_THAT(buf.vertices[0].y, WithinAbs(-1.f, 1e-6));
    CHECK_THAT(buf.vertices[1].x, WithinAbs(0.f, 1e-6));
    CHECK_THAT(buf.vertices[1].y, WithinAbs(-0.5f, 1e-6));
    CHECK_THAT(buf.vertices[2].x, WithinAbs(1.f, 1e-6));
    CHECK_THAT(buf.vertices[2].y, WithinAbs(1.f, 1e-6));
}

TEST_CASE("Scalable: Orthographic values", "[correction][scalable]") {
    // With these values the vertex positions are not changed by the normalization
    constexpr std::string_view Ortho =
        "ORTHO_LEFT -1\n"
        "ORTHO_RIGHT 1\n"
        "ORTHO_BOTTOM -1\n"
        "ORTHO_TOP 1\n";

    test::TestViewport vp;
    const Buffer buf = loadMesh(mesh(Ortho), vp.viewport());
    REQUIRE(buf.vertices.size() == 5);
    CHECK_THAT(buf.vertices[0].x, WithinAbs(0.f, 1e-6));
    CHECK_THAT(buf.vertices[0].y, WithinAbs(0.f, 1e-6));
    CHECK_THAT(buf.vertices[2].x, WithinAbs(1.f, 1e-6));
    CHECK_THAT(buf.vertices[2].y, WithinAbs(1.f, 1e-6));
    CHECK_THAT(buf.vertices[4].x, WithinAbs(0.6f, 1e-6));
    CHECK_THAT(buf.vertices[4].y, WithinAbs(0.4f, 1e-6));
}

TEST_CASE("Scalable: Viewport position and size", "[correction][scalable]") {
    test::TestViewport vp;
    vp.viewport().setPosition(glm::vec2(0.5f, 0.25f));
    vp.viewport().setSize(glm::vec2(0.5f, 0.5f));
    const Buffer buf = loadMesh(mesh(), vp.viewport());

    REQUIRE(buf.vertices.size() == 5);
    CHECK_THAT(buf.vertices[0].x, WithinAbs(0.f, 1e-6));
    CHECK_THAT(buf.vertices[0].y, WithinAbs(-0.5f, 1e-6));
    CHECK_THAT(buf.vertices[0].s, WithinAbs(0.5f, 1e-6));
    CHECK_THAT(buf.vertices[0].t, WithinAbs(0.25f, 1e-6));

    CHECK_THAT(buf.vertices[4].x, WithinAbs(0.6f, 1e-6));
    CHECK_THAT(buf.vertices[4].y, WithinAbs(-0.1f, 1e-6));
    CHECK_THAT(buf.vertices[4].s, WithinAbs(0.75f, 1e-6));
    CHECK_THAT(buf.vertices[4].t, WithinAbs(0.5f, 1e-6));
}

TEST_CASE("Scalable: Perspective offset", "[correction][scalable]") {
    constexpr std::string_view Offset =
        "PERSPECTIVE_XOFFSET 1\n"
        "PERSPECTIVE_YOFFSET 2\n"
        "PERSPECTIVE_ZOFFSET 3\n";

    test::TestViewport vp;
    const ProjectionPlane before = vp.viewport().projectionPlane();
    const Buffer buf = loadMesh(mesh(Offset), vp.viewport());
    checkDefaultMesh(buf);

    const ProjectionPlane& after = vp.viewport().projectionPlane();
    const glm::vec3 offset = glm::vec3(1.f, 2.f, 3.f);
    CHECK(after.coordinateLowerLeft() == before.coordinateLowerLeft() + offset);
    CHECK(after.coordinateUpperLeft() == before.coordinateUpperLeft() + offset);
    CHECK(after.coordinateUpperRight() == before.coordinateUpperRight() + offset);
}

TEST_CASE("Scalable: Without perspective offset", "[correction][scalable]") {
    test::TestViewport vp;
    const ProjectionPlane before = vp.viewport().projectionPlane();
    loadMesh(mesh(), vp.viewport());

    const ProjectionPlane& after = vp.viewport().projectionPlane();
    CHECK(after.coordinateLowerLeft() == before.coordinateLowerLeft());
    CHECK(after.coordinateUpperLeft() == before.coordinateUpperLeft());
    CHECK(after.coordinateUpperRight() == before.coordinateUpperRight());
}

TEST_CASE("Scalable: Too few vertices", "[correction][scalable]") {
    std::string content = mesh();
    content.replace(content.find("VERTICES 5"), 10, "VERTICES 6");
    checkScalableError(content, 2061);
}

TEST_CASE("Scalable: Too many vertices", "[correction][scalable]") {
    std::string content = mesh();
    content.replace(content.find("VERTICES 5"), 10, "VERTICES 4");
    checkScalableError(content, 2061);
}

TEST_CASE("Scalable: Too few faces", "[correction][scalable]") {
    std::string content = mesh();
    content.replace(content.find("FACES 4"), 7, "FACES 5");
    checkScalableError(content, 2061);
}

TEST_CASE("Scalable: Missing counts", "[correction][scalable]") {
    const std::string content = std::string(Vertices) + std::string(Faces);
    checkScalableError(content, 2061);
}

TEST_CASE("Scalable: Illegal face", "[correction][scalable]") {
    const std::string Content = GENERATE(
        std::string("[ 0 1 4\n"),
        std::string("[ 0 1\n"),
        std::string("[ 0\n")
    );
    CAPTURE(Content);
    checkScalableError(std::string(Header) + std::string(Vertices) + Content, 2035);
}

TEST_CASE("Scalable: Illegal vertex", "[correction][scalable]") {
    const std::string Content = GENERATE(
        std::string("0 0 255 1\n"),
        std::string("0 0 255\n"),
        std::string("0 0\n")
    );
    CAPTURE(Content);
    checkScalableError(std::string(Header) + Content + std::string(Faces), 2036);
}

TEST_CASE("Scalable: Invalid number", "[correction][scalable]") {
    // Each pair replaces one line of the default mesh
    const auto [from, to] = GENERATE(
        std::pair("VERTICES 5", "VERTICES abc"),
        std::pair("VERTICES 5", "VERTICES 5x"),
        std::pair("VERTICES 5", "VERTICES"),
        std::pair("FACES 4", "FACES 99999999999"),
        std::pair("NATIVEXRES 100", "NATIVEXRES 100.5"),
        std::pair("60 40 255 0.5 0.5", "60 40 2x5 0.5 0.5"),
        std::pair("60 40 255 0.5 0.5", "60 40 255 0.5 0.5.5"),
        std::pair("60 40 255 0.5 0.5", "60 4o 255 0.5 0.5"),
        std::pair("[ 3 0 4 ]", "[ 3 x 4 ]"),
        std::pair("[ 3 0 4 ]", "[ 3 -1 4 ]")
    );
    CAPTURE(from, to);
    std::string content = mesh();
    content.replace(content.find(from), std::string_view(from).size(), to);
    checkScalableError(content, 2062);
}

TEST_CASE("Scalable: Additional values after a number", "[correction][scalable]") {
    checkScalableError(mesh("ORTHO_LEFT 0 1\n"), 2062);
}

TEST_CASE("Scalable: Key starting with a digit", "[correction][scalable]") {
    // The key is unknown and must not be read as the first value of a vertex
    test::TestViewport vp;
    const Buffer buf = loadMesh(mesh("3D_MODE 1\n"), vp.viewport());
    checkDefaultMesh(buf);
}
