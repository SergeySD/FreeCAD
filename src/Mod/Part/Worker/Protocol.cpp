// SPDX-License-Identifier: LGPL-2.1-or-later
#include "Protocol.h"

#include <algorithm>
#include <istream>
#include <set>
#include <vector>
#include <Standard_Version.hxx>

namespace OcctWorker
{
namespace
{
constexpr std::uint16_t version = 1;

template<class T>
void append(std::string& bytes, T value)
{
    for (std::size_t i = 0; i < sizeof(T); ++i) {
        bytes.push_back(static_cast<char>((value >> (8 * i)) & 0xff));
    }
}

template<class T>
T integer(std::string_view bytes, std::size_t offset)
{
    T value = 0;
    for (std::size_t i = 0; i < sizeof(T); ++i) {
        value |= static_cast<T>(static_cast<unsigned char>(bytes[offset + i])) << (8 * i);
    }
    return value;
}

void checkSizes(std::uint64_t metadata, std::uint64_t geometry)
{
    if (metadata > maxMetadata || geometry > maxGeometry) {
        throw Error(Failure::Limit, "OCCT frame exceeds size limit");
    }
}

Json parse(const std::string& bytes)
{
    // The default JSON parser silently replaces duplicate keys.
    std::vector<std::set<std::string>> keys;
    auto validate = [&](int depth, Json::parse_event_t event, Json& value) {
        require(depth <= 16);
        if (event == Json::parse_event_t::object_start) {
            keys.emplace_back();
        }
        else if (event == Json::parse_event_t::key) {
            require(keys.back().insert(value.get<std::string>()).second);
        }
        else if (event == Json::parse_event_t::object_end) {
            keys.pop_back();
        }
        return true;
    };
    require(bytes.find('\0') == std::string::npos);
    auto data = Json::parse(bytes, validate, false);
    require(data.is_object());
    if (data["build"] != FCOW_BUILD || data["occt"] != OCC_VERSION_COMPLETE) {
        throw Error(Failure::Incompatible, "OCCT worker build mismatch");
    }
    return data;
}
}  // namespace

void require(bool condition)
{
    if (!condition) {
        throw Error(Failure::Invalid, "Invalid OCCT worker message");
    }
}

void checkGeometrySize(std::size_t size)
{
    checkSizes(0, size);
}

std::string encode(const Frame& frame, Kind kind)
{
    checkSizes(0, frame.geometry.size());
    require(frame.metadata.is_object());
    LimitedBuffer buffer(maxMetadata);
    std::ostream out(&buffer);
    out.exceptions(std::ios::badbit | std::ios::failbit);
    out << R"({"build":)" << Json(FCOW_BUILD) << R"(,"occt":)" << Json(OCC_VERSION_COMPLETE);
    for (const auto& [key, value] : frame.metadata.items()) {
        if (key != "build" && key != "occt") {
            checkSizes(key.size(), 0);
            out << ',' << Json(key) << ':' << value;
        }
    }
    out << '}';
    const auto& json = buffer.bytes;
    std::string bytes = "FCOW";
    bytes.reserve(headerSize + json.size() + frame.geometry.size());
    append(bytes, version);
    append(bytes, static_cast<std::uint16_t>(kind));
    append(bytes, frame.id);
    append(bytes, static_cast<std::uint32_t>(json.size()));
    append(bytes, static_cast<std::uint64_t>(frame.geometry.size()));
    bytes += json;
    bytes += frame.geometry;
    return bytes;
}

std::size_t frameSize(std::string_view header, Kind kind)
{
    require(header.size() >= headerSize && header.substr(0, 4) == "FCOW");
    if (integer<std::uint16_t>(header, 4) != version) {
        throw Error(Failure::Incompatible, "Unknown OCCT worker protocol");
    }
    require(integer<std::uint16_t>(header, 6) == static_cast<std::uint16_t>(kind));
    const auto json = integer<std::uint32_t>(header, 16);
    const auto geometry = integer<std::uint64_t>(header, 20);
    checkSizes(json, geometry);
    return headerSize + json + geometry;
}

void ReplyReader::append(std::string_view chunk)
{
    const auto take = [&](std::string& target, std::size_t size) {
        const auto count = std::min(size - target.size(), chunk.size());
        if (count) {
            target.append(chunk.data(), count);
            chunk.remove_prefix(count);
        }
    };
    if (header.size() < headerSize) {
        take(header, headerSize);
        if (header.size() < headerSize) {
            return;
        }
        const auto size = frameSize(header, Kind::Reply);
        require(integer<std::uint64_t>(header, 8) == expectedId);
        metadataSize = integer<std::uint32_t>(header, 16);
        geometrySize = size - headerSize - metadataSize;
    }

    require(!marker);
    const auto metadataRead = decoded.is_null() ? metadata.size() : metadataSize;
    const auto remaining = metadataSize + geometrySize - metadataRead - geometry.size();
    if (persistent && chunk.size() == remaining + 1) {
        marker = chunk.back();
        require(marker == 'R' || marker == 'D');
        chunk.remove_suffix(1);
    }
    if (chunk.size() > maxMetadata + maxGeometry - metadataRead - geometry.size()) {
        throw Error(Failure::Limit, "OCCT reply exceeds size limit");
    }
    require(chunk.size() <= remaining);
    if (decoded.is_null()) {
        take(metadata, metadataSize);
        if (metadata.size() < metadataSize) {
            return;
        }
        // Check the build and OCCT versions before allocating the body.
        decoded = parse(metadata);
        std::string().swap(metadata);
    }
    if (!chunk.empty()) {
        // Reserve once only after receiving actual geometry, never for a header alone.
        if (geometry.empty()) {
            geometry.reserve(geometrySize);
        }
        take(geometry, geometrySize);
    }
}

Frame ReplyReader::finish()
{
    require(decoded.is_object() && geometry.size() == geometrySize);
    require(!persistent || marker);
    return {expectedId, std::move(decoded), std::move(geometry)};
}

Frame read(std::istream& stream, Kind kind, std::uint64_t& id, bool persistent)
{
    char header[headerSize];
    require(bool(stream.read(header, headerSize)));
    const std::string_view bytes(header, headerSize);
    id = integer<std::uint64_t>(bytes, 8);
    const auto size = frameSize(bytes, kind);
    std::string json(integer<std::uint32_t>(bytes, 16), '\0');
    require(bool(stream.read(json.data(), json.size())));
    auto data = parse(json);
    std::string geometry(size - headerSize - json.size(), '\0');
    require(bool(stream.read(geometry.data(), geometry.size())));
    if (!persistent) {
        require(stream.peek() == std::char_traits<char>::eof() && !stream.bad());
    }
    return {id, std::move(data), std::move(geometry)};
}

Frame failure(std::uint64_t id, Failure code)
{
    if (code == Failure::History) {
        return {id, {{"status", "HISTORY_ERROR"}}, {}};
    }
    if (code == Failure::Model) {
        return {id, {{"status", "MODEL_ERROR"}, {"message", "OCCT construction failed"}}, {}};
    }
    if (code == Failure::Limit) {
        return {id, {{"status", "LIMIT_EXCEEDED"}}, {}};
    }
    const char* status = code == Failure::Incompatible ? "INCOMPATIBLE" : "INVALID_REQUEST";
    return {id, {{"status", status}}, {}};
}
}  // namespace OcctWorker
