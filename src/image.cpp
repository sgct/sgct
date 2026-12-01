/*****************************************************************************************
 * SGCT                                                                                  *
 * Simple Graphics Cluster Toolkit                                                       *
 *                                                                                       *
 * Copyright (c) 2012-2026                                                               *
 * For conditions of distribution and use, see copyright notice in LICENSE.md            *
 ****************************************************************************************/

#include <sgct/image.h>

#include <sgct/engine.h>
#include <sgct/error.h>
#include <sgct/format.h>
#include <sgct/log.h>
#include "defer.h"
#include <png.h>
#include <zlib.h>
#include <algorithm>
#include <chrono>
#include <csetjmp>
#include <cstdlib>
#include <fstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <stb_image.h>
#include <stb_image_write.h>

#ifdef WIN32
#pragma warning(disable : 4611)
#endif // WIN32

#define Err(code, msg) Error(Error::Component::Image, code, msg)

namespace {
    // Called by libpng to write the compressed data into the file stream
    void PNGCBAPI writePngData(png_structp png, png_bytep data, size_t length) {
        std::ofstream& file = *static_cast<std::ofstream*>(png_get_io_ptr(png));
        file.write(
            reinterpret_cast<const char*>(data),
            static_cast<std::streamsize>(length)
        );
        if (!file.good()) {
            // Returns to the `setjmp` in Image::save
            png_error(png, "Failed to write PNG data");
        }
    }

    void PNGCBAPI flushPngData(png_structp png) {
        static_cast<std::ofstream*>(png_get_io_ptr(png))->flush();
    }
} // namespace

namespace sgct {

void Image::DataDeleter::operator()(unsigned char* data) const noexcept {
    stbi_image_free(data);
}

Image::Image(Image&& rhs) noexcept
    : _nChannels(std::exchange(rhs._nChannels, 0))
    , _size(std::exchange(rhs._size, glm::ivec2(0, 0)))
    , _dataSize(std::exchange(rhs._dataSize, 0))
    , _bytesPerChannel(std::exchange(rhs._bytesPerChannel, 1))
    , _data(std::move(rhs._data))
{}

Image& Image::operator=(Image&& rhs) noexcept {
    if (this != &rhs) {
        _nChannels = std::exchange(rhs._nChannels, 0);
        _size = std::exchange(rhs._size, glm::ivec2(0, 0));
        _dataSize = std::exchange(rhs._dataSize, 0);
        _bytesPerChannel = std::exchange(rhs._bytesPerChannel, 1);
        _data = std::move(rhs._data);
    }
    return *this;
}

Image::~Image() = default;

void Image::freeData() {
    _data = nullptr;
    _dataSize = 0;
}

void Image::load(const std::filesystem::path& filename) {
    if (filename.empty()) {
        throw Err(9000, "Cannot load empty filepath");
    }

    freeData();
    std::string name = filename.string();

    stbi_set_flip_vertically_on_load_thread(1);
    _data.reset(stbi_load(name.c_str(), &_size.x, &_size.y, &_nChannels, 0));
    stbi_set_flip_vertically_on_load_thread(0);
    
    if (_data == nullptr) {
        throw Err(
            9001, std::format("Could not open file '{}' for loading image", name));
    }
    _bytesPerChannel = 1;
    _dataSize = _size.x * _size.y * _nChannels * _bytesPerChannel;

    // Convert BGR to RGB
    if (_nChannels >= 3) {
        for (size_t i = 0; i < _dataSize; i += _nChannels) {
            std::swap(_data[i], _data[i + 2]);
        }
    }
}

void Image::load(unsigned char* data, int length) {
    freeData();

    stbi_set_flip_vertically_on_load_thread(1);
    _data.reset(
        stbi_load_from_memory(data, length, &_size.x, &_size.y, &_nChannels, 0)
    );
    stbi_set_flip_vertically_on_load_thread(0);

    if (_data == nullptr) {
        throw Err(9003, "Could not load image from memory");
    }
    _bytesPerChannel = 1;
    _dataSize = _size.x * _size.y * _nChannels * _bytesPerChannel;

    // Convert BGR to RGB
    if (_nChannels >= 3) {
        for (size_t i = 0; i < _dataSize; i += _nChannels) {
            std::swap(_data[i], _data[i + 2]);
        }
    }
}

void Image::save(const std::filesystem::path& filename) {
    if (filename.empty()) {
        throw Err(9002, "Filename not set for saving image");
    }

    // We use libPNG instead of stb as libPNG is faster and we care about how fast PNGs
    // are written to disk in production
    if (_data == nullptr) {
        throw Err(9006, "Missing image data to save PNG");
    }

    if (_bytesPerChannel > 2) {
        throw Err(9007, std::format("Cannot save {} bit", _bytesPerChannel * 8));
    }

    const double t0 = time();

    std::ofstream file = std::ofstream(filename, std::ios::binary);
    if (!file.good()) {
        throw Err(9008, std::format("Cannot create PNG file '{}'", filename));
    }

    png_structp png =
        png_create_write_struct(PNG_LIBPNG_VER_STRING, nullptr, nullptr, nullptr);
    if (!png) {
        throw Err(9009, "Failed to create PNG struct");
    }
    png_infop info = nullptr;
    // Everything that is destroyed when leaving this function has to be created before
    // the `setjmp` below, as an error in libpng jumps back to it
    defer { png_destroy_write_struct(&png, &info); };

    // Compression levels 1-9.
    //   -1 = Default compression
    //    0 = No compression
    //    1 = Best speed
    //    9 = Best compression
    // The images are written while rendering, for example when capturing every frame, so
    // the time it takes to write an image is more important than the size of the file.
    // Level 3 is as fast as level 1 for rendered images, but creates slightly smaller
    // files, while level 6 and above take more than twice as long
    png_set_compression_level(png, 3);
    png_set_filter(png, 0, PNG_FILTER_NONE);
    png_set_compression_mem_level(png, 8);
    png_set_compression_strategy(png, Z_DEFAULT_STRATEGY);
    png_set_compression_window_bits(png, 15);
    png_set_compression_method(png, 8);
    png_set_compression_buffer_size(png, 8192);

    info = png_create_info_struct(png);
    if (!info) {
        throw Err(9010, "Failed to create PNG info struct");
    }

    const int colorType = [](int channels) {
        switch (channels) {
            case 1: return PNG_COLOR_TYPE_GRAY;
            case 2: return PNG_COLOR_TYPE_GRAY_ALPHA;
            case 3: return PNG_COLOR_TYPE_RGB;
            case 4: return PNG_COLOR_TYPE_RGB_ALPHA;
            default: throw std::logic_error("Unhandled case label");
        }
    }(_nChannels);

    // The image is stored bottom-up, but PNG expects the rows top-down
    std::vector<png_bytep> rowPtrs(_size.y);
    const size_t rowSize = static_cast<size_t>(_size.x) * _nChannels * _bytesPerChannel;
    for (int y = 0; y < _size.y; y++) {
        const size_t idx = static_cast<size_t>(_size.y) - 1 - static_cast<size_t>(y);
        rowPtrs[idx] = &_data[y * rowSize];
    }

    if (setjmp(png_jmpbuf(png))) {
        throw Err(9011, std::format("Failed to write PNG file '{}'", filename));
    }

    png_set_write_fn(png, &file, writePngData, flushPngData);

    // write header
    png_set_IHDR(
        png,
        info,
        _size.x,
        _size.y,
        _bytesPerChannel * 8,
        colorType,
        PNG_INTERLACE_NONE,
        PNG_COMPRESSION_TYPE_BASE,
        PNG_FILTER_TYPE_BASE
    );

    if (colorType == PNG_COLOR_TYPE_RGB || colorType == PNG_COLOR_TYPE_RGB_ALPHA) {
        png_set_bgr(png);
    }
    png_write_info(png, info);

    // Swap big-endian to little endian
    if (_bytesPerChannel == 2) {
        png_set_swap(png);
    }

    png_write_image(png, rowPtrs.data());
    png_write_end(png, nullptr);

    file.close();
    if (file.fail()) {
        throw Err(9011, std::format("Failed to write PNG file '{}'", filename));
    }

    const double t = (time() - t0) * 1000.0;
    Log::Debug(std::format("'{}' was saved successfully ({:.2f} ms)", filename, t));
}

unsigned char* Image::data() {
    return _data.get();
}

const unsigned char* Image::data() const {
    return _data.get();
}

int Image::channels() const {
    return _nChannels;
}

int Image::bytesPerChannel() const {
    return _bytesPerChannel;
}

glm::ivec2 Image::size() const {
    return _size;
}

void Image::setSize(glm::ivec2 size) {
    _size = size;
}

void Image::setChannels(int channels) {
    _nChannels = channels;
}

void Image::setBytesPerChannel(int bpc) {
    _bytesPerChannel = bpc;
}

void Image::allocateOrResizeData() {
    const double t0 = time();

    const unsigned int dataSize = _nChannels * _size.x * _size.y * _bytesPerChannel;
    if (dataSize == 0) {
        throw Err(
            9012,
            std::format(
                "Invalid image size {}x{} {} channels",
                _size.x, _size.y, _nChannels
            )
        );
    }

    if (_data && _dataSize != dataSize) {
        // Reallocate if needed
        freeData();
    }

    if (!_data) {
        _data.reset(static_cast<unsigned char*>(std::malloc(dataSize)));
        if (!_data) {
            throw Err(9004, std::format("Failed to allocate {} bytes", dataSize));
        }
        _dataSize = dataSize;

        Log::Debug(std::format(
            "Allocated {} bytes for image data ({:.2f} ms)",
            _dataSize, (time() - t0) * 1000.0
        ));
    }
}

} // namespace sgct
