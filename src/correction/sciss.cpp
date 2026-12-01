/*****************************************************************************************
 * SGCT                                                                                  *
 * Simple Graphics Cluster Toolkit                                                       *
 *                                                                                       *
 * Copyright (c) 2012-2026                                                               *
 * For conditions of distribution and use, see copyright notice in LICENSE.md            *
 ****************************************************************************************/

#include <sgct/correction/sciss.h>

#include <sgct/baseviewport.h>
#include <sgct/correction/buffer.h>
#include <sgct/engine.h>
#include <sgct/error.h>
#include <sgct/format.h>
#include <sgct/glm.h>
#include <sgct/log.h>
#include <sgct/opengl.h>
#include <sgct/profiling.h>
#include <sgct/user.h>
#include <glm/gtx/euler_angles.hpp>
#include <algorithm>
#include <array>
#include <fstream>
#include <span>
#include <string_view>
#include <type_traits>
#include <vector>

#define Err(code, msg) sgct::Error(sgct::Error::Component::SCISS, code, msg)

namespace {
    struct SCISSTexturedVertex {
        float x = 0.f;
        float y = 0.f;
        float z = 0.f;
        float tx = 0.f;
        float ty = 0.f;
        float tz = 0.f;
    };

    struct SCISSViewData {
        // Rotation quaternion
        float qx = 0.f;
        float qy = 0.f;
        float qz = 0.f;
        float qw = 1.f;

        // Position of view (unused in Uniview)
        float x = 0.f;
        float y = 0.f;
        float z = 0.f;

        float fovUp = 20.f;
        float fovDown = 20.f;
        float fovLeft = 20.f;
        float fovRight = 20.f;
    };

    /**
     * Reads the binary representation of \p values from the \p file and returns whether
     * the read was successful.
     */
    template <typename T, size_t Extent>
    bool readValues(std::ifstream& file, std::span<T, Extent> values) {
        static_assert(std::is_trivially_copyable_v<T>);
        file.read(
            reinterpret_cast<char*>(values.data()),
            static_cast<std::streamsize>(values.size_bytes())
        );
        return file.good();
    }

    template <typename T>
    bool readValue(std::ifstream& file, T& value) {
        return readValues(file, std::span(&value, 1));
    }
} // namespace

namespace sgct::correction {

Buffer generateScissMesh(const std::filesystem::path& path, BaseViewport& parent) {
    ZoneScoped;

    Buffer buf;

    Log::Info(std::format("Reading SCISS mesh data from '{}'", path));

    
    std::ifstream file = std::ifstream(path, std::ifstream::binary);
    if (!file.good()) {
        throw Err(2070, std::format("Failed to open '{}'", path));
    }

    std::array<char, 3> fileID = {};
    const bool hasFileId = readValues(file, std::span(fileID));
    if (!hasFileId || std::string_view(fileID.data(), fileID.size()) != "SGC") {
        throw Err(2071, std::format("Incorrect file id in file '{}'", path));
    }

    // Read file version
    uint8_t fileVersion = 0;
    if (!readValue(file, fileVersion)) {
        throw Err(2072, std::format("Error parsing file version from file '{}'", path));
    }

    Log::Debug(std::format("SCISS file version '{}'", fileVersion));

    // Read mapping type
    unsigned int type = 0;
    if (!readValue(file, type)) {
        throw Err(2073, std::format("Error parsing type from file '{}'", path));
    }

    Log::Debug(std::format(
        "Mapping type: {} ({})", type == 0 ? "planar" : "cube", type)
    );

    // Read viewdata
    SCISSViewData viewData;
    if (!readValue(file, viewData)) {
        throw Err(2074, std::format("Error parsing view data from file '{}'", path));
    }

    const double x = static_cast<double>(viewData.qx);
    const double y = static_cast<double>(viewData.qy);
    const double z = static_cast<double>(viewData.qz);
    const double w = static_cast<double>(viewData.qw);

    // Switching the Euler angles to switch from a right-handed coordinate system to a
    // left-handed one
    const glm::dvec3 angles = glm::degrees(glm::eulerAngles(glm::dquat(w, y, x, z)));
    const double yaw = -angles.x;
    const double pitch = angles.y;
    const double roll = -angles.z;

    Log::Debug(std::format(
        "Rotation quat = [{} {} {} {}]. yaw = {}, pitch = {}, roll = {}",
        viewData.qx, viewData.qy, viewData.qz, viewData.qw, yaw, pitch, roll)
    );

    Log::Debug(std::format("Position: {} {} {}", viewData.x, viewData.y, viewData.z));

    Log::Debug(std::format(
        "FOV: (up {}) (down {}) (left {}) (right {})",
        viewData.fovUp, viewData.fovDown, viewData.fovLeft, viewData.fovRight
    ));

    // Read number of vertices
    std::array<unsigned int, 2> size = {};
    if (!readValues(file, std::span(size))) {
        throw Err(2075, std::format("Error parsing file '{}'", path));
    }

    unsigned int nVertices = 0;
    if (fileVersion == 2) {
        nVertices = size[1];
        Log::Debug(std::format("Number of vertices: {}", nVertices));
    }
    else {
        nVertices = size[0] * size[1];
        Log::Debug(std::format(
            "Number of vertices: {} ({}x{})", nVertices, size[0], size[1]
        ));
    }
    // Read vertices
    std::vector<SCISSTexturedVertex> texturedVertexList(nVertices);
    if (!readValues(file, std::span(texturedVertexList))) {
        throw Err(
            2076,
            std::format("Error parsing vertices from file '{}'", path)
        );
    }

    // Read number of indices
    unsigned int nIndices = 0;
    if (!readValue(file, nIndices)) {
        throw Err(2077, std::format("Error parsing indices from file '{}'", path));
    }
    Log::Debug(std::format("Number of indices: {}", nIndices));

    // Read faces
    if (nIndices > 0) {
        buf.indices.resize(nIndices);
        if (!readValues(file, std::span(buf.indices))) {
            throw Err(
                2078,
                std::format("Error parsing faces from file '{}'", path)
            );
        }
    }

    parent.setUserPosition(glm::vec3(viewData.x, viewData.y, viewData.z));
    parent.setViewPlaneCoordsUsingFOVs(
        viewData.fovUp,
        viewData.fovDown,
        viewData.fovLeft,
        viewData.fovRight,
        glm::quat(viewData.qw, viewData.qx, viewData.qy, viewData.qz)
    );

    Engine::instance().updateFrustums();

    buf.vertices.resize(nVertices);
    for (unsigned int i = 0; i < nVertices; i++) {
        SCISSTexturedVertex& scissVertex = texturedVertexList[i];
        scissVertex.x = std::clamp(scissVertex.x, 0.f, 1.f);
        scissVertex.y = std::clamp(scissVertex.y, 0.f, 1.f);
        scissVertex.tx = std::clamp(scissVertex.tx, 0.f, 1.f);
        scissVertex.ty = std::clamp(scissVertex.ty, 0.f, 1.f);

        const glm::vec2& s = parent.size();
        const glm::vec2& p = parent.position();

        // Convert to [-1, 1]
        Buffer::Vertex& vertex = buf.vertices[i];
        vertex.x = 2.f * (scissVertex.x * s.x + p.x) - 1.f;
        vertex.y = 2.f * ((1.f - scissVertex.y) * s.y + p.y) - 1.f;

        vertex.s = scissVertex.tx * parent.size().x + parent.position().x;
        vertex.t = scissVertex.ty * parent.size().y + parent.position().y;

        vertex.r = 1.f;
        vertex.g = 1.f;
        vertex.b = 1.f;
        vertex.a = 1.f;
    }

    if (fileVersion == 2 && size[0] == 4) {
        buf.geometryType = GL_TRIANGLES;
    }
    else {
        buf.geometryType = GL_TRIANGLE_STRIP;
    }

    return buf;
}

} // namespace sgct::correction
