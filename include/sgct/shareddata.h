/*****************************************************************************************
 * SGCT                                                                                  *
 * Simple Graphics Cluster Toolkit                                                       *
 *                                                                                       *
 * Copyright (c) 2012-2027                                                               *
 * For conditions of distribution and use, see copyright notice in LICENSE.md            *
 ****************************************************************************************/

#ifndef __SGCT__SHAREDDATA__H__
#define __SGCT__SHAREDDATA__H__

#include <sgct/sgctexports.h>

#include <sgct/network.h>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

namespace sgct {

/**
 * This class shares application data between nodes in a cluster where the server encodes
 * and transmits the data and the clients receives and decode the data.
 */
class SGCT_EXPORT SharedData {
public:
    static SharedData& instance();
    static void destroy();

    void setEncodeFunction(std::function<std::vector<std::byte>()> function);
    void setDecodeFunction(std::function<void(const std::vector<std::byte>&)> function);

    /**
     * This fuction is called internally by SGCT and shouldn't be used by the user.
     */
    void encode();

    /**
     * Stores received data until the next #decodeReceivedData call. This function is
     * called internally by SGCT and shouldn't be used by the user.
     */
    void storeReceivedData(std::span<const std::byte> receivedData);

    /**
     * Decodes all stored data in the order it was received. This function is called
     * internally by SGCT and shouldn't be used by the user.
     */
    void decodeReceivedData();

    /**
     * The message that is sent to the clients, consisting of the header and the data that
     * was returned by the encode function. This function is called internally by SGCT
     * and shouldn't be used by the user.
     */
    std::span<std::byte> dataBlock();
    int dataSize();
    int bufferSize();

private:
    SharedData();

    std::function<std::vector<std::byte>()> _encodeFn;
    std::function<void(const std::vector<std::byte>&)> _decodeFn;

    static SharedData* _instance;
    std::vector<std::byte> _dataBlock;
    std::array<std::byte, Network::HeaderSize> _headerSpace;

    std::mutex _receivedDataMutex;
    std::vector<std::vector<std::byte>> _receivedData;
    /// The data that is being decoded by #decodeReceivedData
    std::vector<std::vector<std::byte>> _decodingData;
    /// Buffers of previously decoded data, which are reused for newly received data
    std::vector<std::vector<std::byte>> _unusedBuffers;
};

namespace detail {

/**
 * Throws an error if \p buffer does not have \p size more bytes at the position \p pos.
 */
SGCT_EXPORT void requireBytes(const std::vector<std::byte>& buffer, unsigned int pos,
    size_t size);

} // namespace detail

// All deserialize functions throw an sgct::Error if the buffer ends before the value does,
// for example when the server was built with a different order of values

// The values are copied byte by byte, which is only possible for trivially copyable
// types. A `static_assert` is used instead of a constraint, as the overloads for strings
// below are explicit specializations of these templates

template <typename T>
void serializeObject(std::vector<std::byte>& buffer, T value) {
    static_assert(std::is_trivially_copyable_v<T>, "Type has to be trivially copyable");

    const std::span<const std::byte> bytes = std::as_bytes(std::span(&value, 1));
    buffer.insert(buffer.end(), bytes.begin(), bytes.end());
}

template <typename T>
void serializeObject(std::vector<std::byte>& buffer, const std::vector<T>& value) {
    static_assert(std::is_trivially_copyable_v<T>, "Type has to be trivially copyable");

    serializeObject(buffer, static_cast<uint32_t>(value.size()));

    const std::span<const std::byte> bytes = std::as_bytes(std::span(value));
    buffer.insert(buffer.end(), bytes.begin(), bytes.end());
}

template <>
SGCT_EXPORT void serializeObject(std::vector<std::byte>& buffer, std::string_view value);

SGCT_EXPORT void serializeObject(std::vector<std::byte>& buffer,
    const std::string& value);
SGCT_EXPORT void serializeObject(std::vector<std::byte>& buffer,
    const std::wstring& value);

template <typename T>
void deserializeObject(const std::vector<std::byte>& buffer, unsigned int& pos,
                       T& value)
{
    static_assert(std::is_trivially_copyable_v<T>, "Type has to be trivially copyable");

    detail::requireBytes(buffer, pos, sizeof(T));

    // The value might not be correctly aligned in the buffer, so we can't dereference it
    std::memcpy(&value, buffer.data() + pos, sizeof(T));
    pos += sizeof(T);
}

template <typename T>
void deserializeObject(const std::vector<std::byte>& buffer, unsigned int& pos,
                       std::vector<T>& value)
{
    static_assert(std::is_trivially_copyable_v<T>, "Type has to be trivially copyable");

    value.clear();

    uint32_t size;
    deserializeObject<uint32_t>(buffer, pos, size);

    if (size == 0) {
        return;
    }

    // Checked before the memory is allocated, as the size can be any number in invalid data
    detail::requireBytes(buffer, pos, size * sizeof(T));

    value.resize(size);
    std::memcpy(value.data(), buffer.data() + pos, size * sizeof(T));
    pos += size * sizeof(T);
}

template <>
SGCT_EXPORT void deserializeObject(const std::vector<std::byte>& buffer, unsigned int& pos,
    std::string& value);

template <>
SGCT_EXPORT void deserializeObject(const std::vector<std::byte>& buffer, unsigned int& pos,
    std::wstring& value);

} // namespace sgct

#endif // __SGCT__SHAREDDATA__H__
