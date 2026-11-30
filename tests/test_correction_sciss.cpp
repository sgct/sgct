/*****************************************************************************************
 * SGCT                                                                                  *
 * Simple Graphics Cluster Toolkit                                                       *
 *                                                                                       *
 * Copyright (c) 2012-2026                                                               *
 * For conditions of distribution and use, see copyright notice in LICENSE.md            *
 ****************************************************************************************/

#include <catch2/catch_test_macros.hpp>

#include "testhelpers.h"
#include "testviewport.h"
#include <sgct/correction/buffer.h>
#include <sgct/correction/sciss.h>
#include <array>
#include <bit>
#include <cstdint>
#include <string>
#include <string_view>

// A successfully loaded SCISS mesh updates the frustums through the Engine, which cannot
// be created in these tests. These tests therefore only cover the parsing errors, which
// are all detected before that point. Loading a valid mesh is covered by the image test
// in visualtests/correction/sciss instead

using namespace sgct;
using namespace sgct::correction;

namespace {
    constexpr Error::Component Comp = Error::Component::SCISS;

    // Number of floats in the view data block (quaternion, position, field of view)
    constexpr int NViewDataValues = 11;
    // Number of floats in a single vertex (position and texture coordinates)
    constexpr int NVertexValues = 6;

    /**
     * Builds the binary content of a SCISS file section by section. Each function appends
     * the next section of the file, so the content can be cut off after any section.
     */
    class ScissFile {
    public:
        ScissFile& id(std::string_view value = "SGC") {
            _content += value;
            return *this;
        }

        ScissFile& version(uint8_t value) {
            return append(value);
        }

        ScissFile& type(uint32_t value) {
            return append(value);
        }

        ScissFile& viewData(int nValues = NViewDataValues) {
            for (int i = 0; i < nValues; i++) {
                append(0.f);
            }
            return *this;
        }

        ScissFile& size(uint32_t x, uint32_t y) {
            append(x);
            return append(y);
        }

        ScissFile& vertices(int nVertices) {
            for (int i = 0; i < nVertices * NVertexValues; i++) {
                append(0.5f);
            }
            return *this;
        }

        ScissFile& nIndices(uint32_t value) {
            return append(value);
        }

        ScissFile& indices(int count) {
            for (int i = 0; i < count; i++) {
                append(static_cast<uint32_t>(i));
            }
            return *this;
        }

        template <typename T>
        ScissFile& append(T value) {
            const auto bytes = std::bit_cast<std::array<char, sizeof(T)>>(value);
            _content.append(bytes.data(), bytes.size());
            return *this;
        }

        const std::string& content() const {
            return _content;
        }

    private:
        std::string _content;
    };

    void checkScissError(const ScissFile& file, int code) {
        test::TestViewport vp;
        const test::TempFile f = test::TempFile("mesh.sgc", file.content());
        test::checkError(
            [&]() { generateScissMesh(f.path(), vp.viewport()); },
            Comp,
            code
        );
    }
} // namespace

TEST_CASE("SCISS: Missing file", "[correction][sciss]") {
    test::TestViewport vp;
    test::checkError(
        [&]() { generateScissMesh("does-not-exist.sgc", vp.viewport()); },
        Comp,
        2070
    );
}

TEST_CASE("SCISS: Incorrect file id", "[correction][sciss]") {
    checkScissError(ScissFile(), 2071);
    checkScissError(ScissFile().id("SG"), 2071);
    checkScissError(ScissFile().id("SGX").version(2), 2071);
    checkScissError(ScissFile().id("sgc").version(2), 2071);
}

TEST_CASE("SCISS: Missing version", "[correction][sciss]") {
    checkScissError(ScissFile().id(), 2072);
}

TEST_CASE("SCISS: Missing type", "[correction][sciss]") {
    checkScissError(ScissFile().id().version(2), 2073);
    checkScissError(ScissFile().id().version(2).append<uint16_t>(0), 2073);
}

TEST_CASE("SCISS: Missing view data", "[correction][sciss]") {
    checkScissError(ScissFile().id().version(2).type(0), 2074);
    checkScissError(ScissFile().id().version(2).type(0).viewData(5), 2074);
    checkScissError(
        ScissFile().id().version(2).type(0).viewData(NViewDataValues - 1),
        2074
    );
}

TEST_CASE("SCISS: Missing size", "[correction][sciss]") {
    checkScissError(ScissFile().id().version(2).type(0).viewData(), 2075);
    checkScissError(
        ScissFile().id().version(2).type(0).viewData().append<uint32_t>(4),
        2075
    );
}

TEST_CASE("SCISS: Missing vertices", "[correction][sciss]") {
    SECTION("Version 2") {
        // For version 2 the second value of the size is the number of vertices
        const ScissFile base = ScissFile().id().version(2).type(0).viewData().size(4, 3);
        checkScissError(ScissFile(base), 2076);
        checkScissError(ScissFile(base).vertices(2), 2076);
        checkScissError(ScissFile(base).vertices(2).append(0.f), 2076);
    }

    SECTION("Version 1") {
        // For other versions the number of vertices is the product of both size values
        const ScissFile base = ScissFile().id().version(1).type(0).viewData().size(2, 3);
        checkScissError(ScissFile(base).vertices(3), 2076);
        checkScissError(ScissFile(base).vertices(5), 2076);
    }
}

TEST_CASE("SCISS: Missing number of indices", "[correction][sciss]") {
    SECTION("Version 2") {
        const ScissFile file =
            ScissFile().id().version(2).type(0).viewData().size(4, 3).vertices(3);
        checkScissError(file, 2077);
    }

    SECTION("Version 1") {
        const ScissFile file =
            ScissFile().id().version(1).type(0).viewData().size(2, 3).vertices(6);
        checkScissError(file, 2077);
    }
}

TEST_CASE("SCISS: Missing indices", "[correction][sciss]") {
    const ScissFile base =
        ScissFile().id().version(2).type(0).viewData().size(4, 3).vertices(3);
    checkScissError(ScissFile(base).nIndices(3), 2078);
    checkScissError(ScissFile(base).nIndices(3).indices(2), 2078);
}
