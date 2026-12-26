// SPDX-License-Identifier: LGPL-2.1-or-later
#pragma once

#include <cstdint>
#include <iosfwd>
#include <stdexcept>
#include <string>
#include <string_view>
#include <nlohmann/json.hpp>

namespace OcctWorker
{
using Json = nlohmann::json;
constexpr std::size_t headerSize = 28;
constexpr std::size_t maxMetadata = 8 * 1024 * 1024;
constexpr std::size_t maxGeometry = 256 * 1024 * 1024;

enum class Kind : std::uint16_t { Request = 1, Reply = 2 };
enum class Failure { Invalid, Incompatible, Model, Limit, Launch, Crash, Timeout, Cancelled };

struct Error: std::runtime_error
{
    Failure code;
    Error(Failure code, const char* message)
        : std::runtime_error(message), code(code)
    {}
};

struct Frame
{
    std::uint64_t id;
    Json metadata;
    std::string geometry;
};

void require(bool condition);
std::string encode(const Frame& frame, Kind kind);
std::size_t frameSize(std::string_view header, Kind kind);
Frame read(std::istream& stream, Kind kind, std::uint64_t& id);
Frame failure(std::uint64_t id, Failure code);
}  // namespace OcctWorker
