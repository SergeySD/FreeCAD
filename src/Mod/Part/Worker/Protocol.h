// SPDX-License-Identifier: LGPL-2.1-or-later
#pragma once

#include <cstdint>
#include <streambuf>
#include <stdexcept>
#include <string>
#include <string_view>
#include <nlohmann/json.hpp>

namespace OcctWorker
{
using Json = nlohmann::json;
constexpr unsigned maxRequests = 1000;
constexpr std::size_t headerSize = 28;
// The history needs about an eighth of the geometry. Only tests change these values.
inline std::size_t maxMetadata = 512ULL * 1024 * 1024;
inline std::size_t maxGeometry = 4096ULL * 1024 * 1024;

enum class Kind : std::uint16_t { Request = 1, Reply = 2 };
enum class Failure { Invalid, Incompatible, Model, History, Limit, Launch, Crash, Timeout, Cancelled };

struct Error: std::runtime_error
{
    Failure code;
    Error(Failure code, const char* message)
        : std::runtime_error(message), code(code)
    {}
};

// A modelling failure that keeps the type name of the OCCT exception.
struct ModelError: Error
{
    std::string type;
    // The texts for the user from before the failure.
    std::string warnings;
    std::string errors;
    ModelError(std::string type, const std::string& message)
        : Error(Failure::Model, message.c_str()), type(std::move(type))
    {}
};

// Stop producers before the next write crosses the wire limit.
class LimitedBuffer final: public std::streambuf
{
public:
    explicit LimitedBuffer(std::size_t limit): limit(limit) {}
    std::string bytes;

private:
    std::size_t limit;
    std::streamsize xsputn(const char* data, std::streamsize count) override
    {
        if (std::size_t(count) > limit - bytes.size()) {
            throw Error(Failure::Limit, "OCCT frame exceeds size limit");
        }
        bytes.append(data, count);
        return count;
    }

    int_type overflow(int_type value) override
    {
        if (!traits_type::eq_int_type(value, traits_type::eof())) {
            const char byte = traits_type::to_char_type(value);
            xsputn(&byte, 1);
        }
        return traits_type::not_eof(value);
    }
};

struct Frame
{
    std::uint64_t id;
    Json metadata;
    std::string geometry;
};

// Incremental reply decoder. Accept the header before retaining any payload.
class ReplyReader
{
public:
    explicit ReplyReader(std::uint64_t id, bool persistent = false)
        : expectedId(id), persistent(persistent) {}
    bool reusable() const { return marker == 'R'; }
    void append(std::string_view chunk);
    Frame finish();

private:
    std::uint64_t expectedId;
    bool persistent;
    char marker = 0;
    std::string header;
    std::string metadata;
    Json decoded;
    std::string geometry;
    std::size_t metadataSize = 0;
    std::size_t geometrySize = 0;
};

void require(bool condition);
void checkGeometrySize(std::size_t size);
std::string encode(const Frame& frame, Kind kind);
std::size_t frameSize(std::string_view header, Kind kind);
Frame read(std::istream& stream, Kind kind, std::uint64_t& id, bool persistent = false);
Frame failure(std::uint64_t id, Failure code);
}  // namespace OcctWorker
