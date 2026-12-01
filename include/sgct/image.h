/*****************************************************************************************
 * SGCT                                                                                  *
 * Simple Graphics Cluster Toolkit                                                       *
 *                                                                                       *
 * Copyright (c) 2012-2026                                                               *
 * For conditions of distribution and use, see copyright notice in LICENSE.md            *
 ****************************************************************************************/

#ifndef __SGCT__IMAGE__H__
#define __SGCT__IMAGE__H__

#include <sgct/sgctexports.h>

#include <sgct/glm.h>
#include <filesystem>
#include <memory>

namespace sgct {

class SGCT_EXPORT Image {
public:
    Image() = default;
    Image(const Image&) = delete;
    Image& operator=(const Image&) = delete;
    Image(Image&& rhs) noexcept;
    Image& operator=(Image&& rhs) noexcept;
    ~Image();

    void allocateOrResizeData();
    void load(const std::filesystem::path& filename);
    void load(unsigned char* data, int length);

    /**
     * Save the buffer to file. Type is automatically set by filename suffix.
     */
    void save(const std::filesystem::path& filename);

    unsigned char* data();
    const unsigned char* data() const;
    int channels() const;
    int bytesPerChannel() const;
    glm::ivec2 size() const;

    void setSize(glm::ivec2 size);
    void setChannels(int channels);
    void setBytesPerChannel(int bpc);

private:
    // The data is allocated either by stb_image or with `std::malloc`, and both have to
    // be released with `stbi_image_free`
    struct DataDeleter {
        void operator()(unsigned char* data) const noexcept;
    };

    void freeData();

    int _nChannels = 0;
    glm::ivec2 _size = glm::ivec2(0, 0);
    unsigned int _dataSize = 0;
    int _bytesPerChannel = 1;
    std::unique_ptr<unsigned char[], DataDeleter> _data;
};

} // namespace sgct

#endif // __SGCT__IMAGE__H__
