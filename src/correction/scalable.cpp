/*****************************************************************************************
 * SGCT                                                                                  *
 * Simple Graphics Cluster Toolkit                                                       *
 *                                                                                       *
 * Copyright (c) 2012-2026                                                               *
 * For conditions of distribution and use, see copyright notice in LICENSE.md            *
 ****************************************************************************************/

#include <sgct/correction/scalable.h>

#include <sgct/baseviewport.h>
#include <sgct/correction/buffer.h>
#include <sgct/engine.h>
#include <sgct/error.h>
#include <sgct/format.h>
#include <sgct/glm.h>
#include <sgct/log.h>
#include <sgct/opengl.h>
#include <sgct/profiling.h>
#include "parsehelper.h"
#include <fstream>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace {
    template <typename T>
    T readNumber(std::string_view value, const std::filesystem::path& path,
                 const std::string& line)
    {
        const std::optional<T> number = sgct::parseNumber<T>(value);
        if (!number.has_value()) {
            throw sgct::Error(
                sgct::Error::Component::Scalable, 2062,
                std::format(
                    "Invalid number '{}' in file '{}' in line {}", value, path, line
                )
            );
        }
        return *number;
    }

    struct Data {
        int nVertices = 0;
        int nFaces = 0;

        struct Vertex {
            float x = 0.f;
            float y = 0.f;
            int intensity = 255;
            float s = 0.f;
            float t = 0.f;
        };
        std::vector<Vertex> vertices;

        struct Face {
            unsigned int f1 = 0;
            unsigned int f2 = 0;
            unsigned int f3 = 0;
        };
        std::vector<Face> faces;

        struct {
            float left = 0.f;
            float right = 1.f;
            float top = 1.f;
            float bottom = 0.f;
        } ortho;

        struct {
            struct {
                float x = 0.f;
                float y = 0.f;
                float z = 0.f;
            } offset;
            bool hasOffset = false;

            struct {
                float pitch = 0.f;
                float yaw = 0.f;
                float roll = 0.f;
            } direction;

            struct {
                float left = 0.f;
                float right = 0.f;
                float top = 0.f;
                float bottom = 0.f;
            } fov;
            bool hasFov = false;
        } perspective;

        struct {
            bool useAngles = false;
            float yaw = 0.f;
            float pitch = 0.f;
            float roll = 0.f;
        } frustumEulerAngles;

        struct {
            int x = 0;
            int y = 0;
        } resolution;

        float gamma = 2.2f;
        bool doNotWarp = false;
        std::string label;

        bool applyMask = false;
        bool applyBlackLevel = false;
        bool applyColor = false;
    };
} // namespace

namespace sgct::correction {

Buffer generateScalableMesh(const std::filesystem::path& path, BaseViewport& parent) {
    ZoneScoped;

    Log::Info(std::format("Reading scalable mesh data from '{}'", path));

    std::ifstream file = std::ifstream(path);
    if (!file.good()) {
        throw Error(
            Error::Component::Scalable,
            2060,
            std::format("Failed to open '{}'", path)
        );
    }

    Data data;
    std::string line;
    while (std::getline(file, line)) {
        if (line.empty()) {
            continue;
        }
        else if (line.back() == '\r') {
            line.pop_back();
        }

        const std::string_view v = line;
        const size_t separator = v.find(' ');
        std::string_view first = v.substr(0, separator);
        std::string_view rest = v.substr(separator + 1);

        if (first == "OPENMESH") {
            if (rest != "Version 1.1") {
                Log::Warning(std::format(
                    "Found {} in mesh '{}' but expected Version 1.1 so the loading might "
                    "misbehave", rest, path
                ));
            }
        }
        else if (first == "VERTICES") {
            data.nVertices = readNumber<int>(rest, path, line);
            data.vertices.reserve(data.nVertices);
        }
        else if (first == "FACES") {
            data.nFaces = readNumber<int>(rest, path, line);
            data.faces.reserve(data.nFaces);
        }
        else if (first == "MAPPING") {
            if (rest != "NORMALIZED") {
                Log::Warning(std::format(
                    "Found mapping '{}' in mesh '{}' but only 'NORMALIZED' is supported",
                    rest, path
                ));
            }
        }
        else if (first == "SAMPLING") {
            if (rest != "LINEAR") {
                Log::Warning(std::format(
                    "Found sampling '{}' in mesh '{}' but only 'LINEAR' is supported",
                    rest, path
                ));
            }
        }
        else if (first == "PROJECTION") {
            if (rest != "PERSPECTIVE") {
                Log::Warning(std::format(
                    "Found projection '{}' in mesh '{}' but only 'PERSPECTIVE' is "
                    "supported", rest, path
                ));
            }
        }
        else if (first == "ORTHO_LEFT") {
            data.ortho.left = readNumber<float>(rest, path, line);
        }
        else if (first == "ORTHO_RIGHT") {
            data.ortho.right = readNumber<float>(rest, path, line);
        }
        else if (first == "ORTHO_TOP") {
            data.ortho.top = readNumber<float>(rest, path, line);
        }
        else if (first == "ORTHO_BOTTOM") {
            data.ortho.bottom = readNumber<float>(rest, path, line);
        }
        else if (first == "PERSPECTIVE_XOFFSET") {
            data.perspective.offset.x = readNumber<float>(rest, path, line);
            data.perspective.hasOffset = true;
        }
        else if (first == "PERSPECTIVE_YOFFSET") {
            data.perspective.offset.y = readNumber<float>(rest, path, line);
            data.perspective.hasOffset = true;
        }
        else if (first == "PERSPECTIVE_ZOFFSET") {
            data.perspective.offset.z = readNumber<float>(rest, path, line);
            data.perspective.hasOffset = true;
        }
        else if (first == "PERSPECTIVE_ROLL") {
            data.perspective.direction.roll = readNumber<float>(rest, path, line);
        }
        else if (first == "PERSPECTIVE_PITCH") {
            data.perspective.direction.pitch = readNumber<float>(rest, path, line);
        }
        else if (first == "PERSPECTIVE_YAW") {
            data.perspective.direction.yaw = readNumber<float>(rest, path, line);
        }
        else if (first == "PERSPECTIVE_LEFT") {
            data.perspective.fov.left = readNumber<float>(rest, path, line);
            data.perspective.hasFov = true;
        }
        else if (first == "PERSPECTIVE_RIGHT") {
            data.perspective.fov.right = readNumber<float>(rest, path, line);
            data.perspective.hasFov = true;
        }
        else if (first == "PERSPECTIVE_TOP") {
            data.perspective.fov.top = readNumber<float>(rest, path, line);
            data.perspective.hasFov = true;
        }
        else if (first == "PERSPECTIVE_BOTTOM") {
            data.perspective.fov.bottom = readNumber<float>(rest, path, line);
            data.perspective.hasFov = true;
        }
        else if (first == "NATIVEXRES") {
            data.resolution.x = readNumber<int>(rest, path, line);
        }
        else if (first == "NATIVEYRES") {
            data.resolution.y = readNumber<int>(rest, path, line);
        }
        else if (first == "SUBVERSION") {
            const int version = readNumber<int>(rest, path, line);
            if (version != 5) {
                Log::Warning(std::format(
                    "Found subversion {} in mesh '{}' but only version 5 is tested",
                    version, path
                ));
            }
        }
        else if (first == "GAMMA") {
            const float gamma = readNumber<float>(rest, path, line);
            if (gamma != data.gamma) {
                data.gamma = gamma;
                Log::Warning(std::format(
                    "Found GAMMA value of {} in mesh '{}' we do not support per-viewport "
                    "gamma values", data.gamma, path
                ));
            }
        }
        else if (first == "DO_NO_WARP") {
            data.doNotWarp = readNumber<int>(rest, path, line) != 0;
        }
        else if (first == "USE_SPHERE_SAMPLE_COORDINATE_SYSTEM") {
            const bool useSphereSampling = readNumber<int>(rest, path, line) != 0;
            if (useSphereSampling) {
                Log::Warning(std::format(
                    "Found request to use Sphere Sample Coordinate System in mesh {} "
                    "but we do not support this", path
                ));
            }
        }
        else if (first == "FRUSTUM_EULER_ANGLES") {
            data.frustumEulerAngles.useAngles = readNumber<int>(rest, path, line) != 0;
            if (data.frustumEulerAngles.useAngles) {
                Log::Warning(std::format(
                    "Enabled frustum euler angles in mesh '{}' but we do not know how "
                    "these work, yet", path
                ));
            }
        }
        else if (first == "FRUSTUM_EULER_YAW") {
            data.frustumEulerAngles.yaw = readNumber<float>(rest, path, line);
        }
        else if (first == "FRUSTUM_EULER_PITCH") {
            data.frustumEulerAngles.pitch = readNumber<float>(rest, path, line);
        }
        else if (first == "FRUSTUM_EULER_ROLL") {
            data.frustumEulerAngles.roll = readNumber<float>(rest, path, line);
        }
        else if (first == "LABEL") {
            data.label = std::string(rest);
        }
        else if (first == "APPLY_MASK") {
            data.applyMask = readNumber<int>(rest, path, line) != 0;
            if (data.applyMask) {
                Log::Warning(std::format(
                    "Mesh '{}' requested to apply a mask. Currently this is handled "
                    "outside the mesh by specifying a 'mask' attribute on the 'Viewport' "
                    "instead", path
                ));
            }
        }
        else if (first == "APPLY_BLACK_LEVEL") {
            data.applyBlackLevel = readNumber<int>(rest, path, line) != 0;
            if (data.applyBlackLevel) {
                Log::Warning(std::format(
                    "Mesh '{}' requested to apply a blacklevel image. Currently this is "
                    "handled outside the mesh by specifying a 'BlackLevelMask' attribute "
                    "on the 'Viewport' instead", path
                ));
            }
        }
        else if (first == "APPLY_COLOR") {
            data.applyColor = readNumber<int>(rest, path, line) != 0;
            if (data.applyColor) {
                Log::Warning(std::format(
                    "Mesh '{}' requested to apply an overlay image. Currently this is "
                    "handled outside the mesh by specifying an 'overlay' attribute on "
                    "the 'Viewport' instead", path
                ));
            }
        }
        else if (first == "[") {
            // Face
            size_t sep = rest.find(' ');
            if (sep == std::string_view::npos) {
                throw Error(
                    Error::Component::Scalable, 2035,
                    std::format(
                        "Illegal formatting of face in file '{}' in line {}", path, line
                    )
                );
            }
            const std::string_view f1 = rest.substr(0, sep);
            rest = rest.substr(sep + 1);

            sep = rest.find(' ');
            if (sep == std::string_view::npos) {
                throw Error(
                    Error::Component::Scalable, 2035,
                    std::format(
                        "Illegal formatting of face in file '{}' in line {}", path, line
                    )
                );
            }
            const std::string_view f2 = rest.substr(0, sep);
            rest = rest.substr(sep + 1);

            sep = rest.find(' ');
            if (sep == std::string_view::npos) {
                throw Error(
                    Error::Component::Scalable, 2035,
                    std::format(
                        "Illegal formatting of face in file '{}' in line {}", path, line
                    )
                );
            }
            const std::string_view f3 = rest.substr(0, sep);

            Data::Face f;
            f.f1 = readNumber<unsigned int>(f1, path, line);
            f.f2 = readNumber<unsigned int>(f2, path, line);
            f.f3 = readNumber<unsigned int>(f3, path, line);
            data.faces.push_back(f);
        }
        else {
            // Nothing matched previously, so it has to be a vertex or an unknown key now.
            // If the first value is a number, we have reached the vertices
            if (!parseNumber<float>(first).has_value()) {
                Log::Warning(std::format(
                    "Unknown key {} found in scalable mesh '{}'. Please report usage of "
                    "this key, preferably with an example, to the SGCT developers",
                    first, path
                ));
                continue;
            }

            const std::string_view x = first;

            size_t sep = rest.find(' ');
            if (sep == std::string_view::npos) {
                throw Error(
                    Error::Component::Scalable, 2036,
                    std::format(
                        "Illegal formatting of vertex in file '{}' in line {}", path, line
                    )
                );
            }
            const std::string_view y = rest.substr(0, sep);
            rest = rest.substr(sep + 1);

            sep = rest.find(' ');
            if (sep == std::string_view::npos) {
                throw Error(
                    Error::Component::Scalable, 2036,
                    std::format(
                        "Illegal formatting of vertex in file '{}' in line {}", path, line
                    )
                );
            }
            const std::string_view intensity = rest.substr(0, sep);
            rest = rest.substr(sep + 1);

            sep = rest.find(' ');
            if (sep == std::string_view::npos) {
                throw Error(
                    Error::Component::Scalable, 2036,
                    std::format(
                        "Illegal formatting of vertex in file '{}' in line {}", path, line
                    )
                );
            }
            const std::string_view s = rest.substr(0, sep);
            rest = rest.substr(sep + 1);
            // The texture coordinate is usually the last value in the line
            const std::string_view t = rest.substr(0, rest.find(' '));

            Data::Vertex vertex;
            vertex.x = readNumber<float>(x, path, line);
            vertex.y = readNumber<float>(y, path, line);
            vertex.intensity = readNumber<int>(intensity, path, line);
            vertex.s = readNumber<float>(s, path, line);
            vertex.t = readNumber<float>(t, path, line);
            data.vertices.push_back(vertex);
        }
    }


    if (data.perspective.hasFov) {
        // Pitch, yaw, roll:  degrees -> radians
        // If we don't have a direction, all these values will be 0 anyway
        const glm::quat q = glm::quat(glm::vec3(
            glm::radians(data.perspective.direction.pitch),
            glm::radians(data.perspective.direction.yaw),
            glm::radians(data.perspective.direction.roll)
        ));

        parent.setViewPlaneCoordsUsingFOVs(
            data.perspective.fov.top,
            data.perspective.fov.bottom,
            data.perspective.fov.left,
            data.perspective.fov.right,
            q
        );
        Engine::instance().updateFrustums();
    }
    if (data.perspective.hasOffset) {
        parent.projectionPlane().offset(
            glm::vec3(
                data.perspective.offset.x,
                data.perspective.offset.y,
                data.perspective.offset.z
            )
        );
    }
    if (data.nVertices != static_cast<int>(data.vertices.size()) ||
        data.nFaces != static_cast<int>(data.faces.size()))
    {
        throw Error(
            Error::Component::Scalable, 2061,
            std::format("Incorrect mesh data geometry in file '{}'", path)
        );
    }

    Buffer buf;
    buf.geometryType = GL_TRIANGLES;
    buf.vertices.reserve(data.vertices.size());
    for (const Data::Vertex& vertex : data.vertices) {
        Buffer::Vertex v;
        const float x =
            (vertex.x / data.resolution.x) * parent.size().x + parent.position().x;
        const float y =
            (vertex.y / data.resolution.y) * parent.size().y + parent.position().y;

        // Normalize vertices between 0 and 1
        const float x2 = (x - data.ortho.left) / (data.ortho.right - data.ortho.left);
        const float y2 = (y - data.ortho.bottom) / (data.ortho.top - data.ortho.bottom);

        // Normalize vertices to -1.0 to 1.0
        v.x = x2 * 2.f - 1.f;
        v.y = y2 * 2.f - 1.f;

        v.r = vertex.intensity / 255.f;
        v.g = vertex.intensity / 255.f;
        v.b = vertex.intensity / 255.f;
        v.a = 1.f;
        v.s = (1.f - vertex.t) * parent.size().x + parent.position().x;
        v.t = (1.f - vertex.s) * parent.size().y + parent.position().y;

        buf.vertices.push_back(v);
    }
    buf.indices.reserve(data.faces.size() * 3);
    for (const Data::Face& face : data.faces) {
        buf.indices.push_back(face.f1);
        buf.indices.push_back(face.f2);
        buf.indices.push_back(face.f3);
    }

    return buf;
}

} // namespace sgct::correction
