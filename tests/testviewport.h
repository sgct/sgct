/*****************************************************************************************
 * SGCT                                                                                  *
 * Simple Graphics Cluster Toolkit                                                       *
 *                                                                                       *
 * Copyright (c) 2012-2026                                                               *
 * For conditions of distribution and use, see copyright notice in LICENSE.md            *
 ****************************************************************************************/

#ifndef __SGCT__TESTVIEWPORT__H__
#define __SGCT__TESTVIEWPORT__H__

#include <sgct/baseviewport.h>
#include <sgct/clustermanager.h>
#include <sgct/config.h>
#include <sgct/glm.h>
#include <sgct/window.h>

namespace sgct::test {

/**
 * Provides a BaseViewport for functions that require one, such as the correction mesh
 * loaders. The viewport needs a parent Window and the default user of the
 * ClusterManager, so this object creates a ClusterManager without any nodes and a Window
 * that is never opened. Neither requires an OpenGL context. The ClusterManager is
 * destroyed when the object goes out of scope, so only one object can exist at a time.
 */
class TestViewport {
public:
    TestViewport()
        : _cluster(createCluster())
        , _window(createWindow())
        , _viewport(_window)
    {}

    ~TestViewport() {
        ClusterManager::destroy();
    }

    TestViewport(const TestViewport&) = delete;
    TestViewport& operator=(const TestViewport&) = delete;

    BaseViewport& viewport() {
        return _viewport;
    }

private:
    // Exists only so that the ClusterManager is created before the Window and Viewport
    struct ClusterGuard {};

    static ClusterGuard createCluster() {
        config::Cluster cluster;
        cluster.users.emplace_back();
        ClusterManager::create(cluster, 0);
        return ClusterGuard();
    }

    static config::Window createWindow() {
        // An explicit size prevents the Window from querying the monitors through GLFW
        config::Window window;
        window.size = glm::ivec2(640, 480);
        return window;
    }

    ClusterGuard _cluster;
    Window _window;
    BaseViewport _viewport;
};

} // namespace sgct::test

#endif // __SGCT__TESTVIEWPORT__H__
