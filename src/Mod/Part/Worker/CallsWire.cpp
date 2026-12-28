// SPDX-License-Identifier: LGPL-2.1-or-later
#include "CallsWire.h"
#include "Geometry.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <Standard_Failure.hxx>

namespace OcctWorker
{
using Part::Occt::Arg;
using Part::Occt::Triple;

namespace
{
constexpr std::size_t maxMessage = 1024;
// Bound the nodes of the message before it exists. The encoder checks the exact size.
std::size_t maxValues()
{
    return maxMetadata / 8;
}

Json number(double value)
{
    return std::isfinite(value) ? Json(value) : Json(std::to_string(value));
}

double number(const Json& value)
{
    // JSON has no text for these, and an error value of OCCT can be one of them.
    return value.is_string() ? std::stod(value.get<std::string>()) : value.get<double>();
}

std::string message(std::string text)
{
    text.resize(std::min(text.size(), maxMessage));
    // The text can contain a file name in any encoding, but JSON needs UTF-8.
    std::replace_if(text.begin(), text.end(), [](unsigned char c) { return c >= 0x80; }, '?');
    return text;
}

Json encodeArg(const Arg& arg, Shapes& shapes)
{
    if (const auto* shape = std::get_if<TopoDS_Shape>(&arg)) {
        shapes.push_back(*shape);
        return Json {{"shape", shapes.size() - 1}};
    }
    if (const auto* value = std::get_if<double>(&arg)) {
        return Json {{"number", number(*value)}};
    }
    if (const auto* triple = std::get_if<Triple>(&arg)) {
        return Json {number((*triple)[0]), number((*triple)[1]), number((*triple)[2])};
    }
    if (const auto* text = std::get_if<std::string>(&arg)) {
        // A file name can have any encoding, but JSON text needs UTF-8.
        return Json {{"text", std::vector<unsigned char>(text->begin(), text->end())}};
    }
    if (const auto* flag = std::get_if<bool>(&arg)) {
        return *flag;
    }
    return std::get<int>(arg);
}

Arg decodeArg(const Json& value, const Shapes& shapes)
{
    if (value.is_boolean()) {
        return value.get<bool>();
    }
    if (value.is_number_integer()) {
        return value.get<int>();
    }
    if (value.is_array()) {
        require(value.size() == 3);
        return Triple {number(value[0]), number(value[1]), number(value[2])};
    }
    if (value.contains("number")) {
        return number(value.at("number"));
    }
    if (value.contains("text")) {
        const auto bytes = value.at("text").get<std::vector<unsigned char>>();
        return std::string(bytes.begin(), bytes.end());
    }
    const auto index = value.at("shape").get<std::size_t>();
    require(index < shapes.size());
    return shapes[index];
}
}  // namespace

Json encodeCalls(const std::string& algorithm, const Part::Occt::Calls& calls, Shapes& shapes)
{
    Json list = Json::array();
    std::size_t count = 0;
    for (const auto& [name, args] : calls) {
        count += args.size() + 1;
        if (count > maxValues()) {
            throw Error(Failure::Limit, "OCCT metadata exceeds size limit");
        }
        Json values = Json::array();
        for (const auto& arg : args) {
            values.push_back(encodeArg(arg, shapes));
        }
        list.push_back({name, std::move(values)});
    }
    return {{"operation", "calls"}, {"algorithm", algorithm}, {"calls", std::move(list)}};
}

Shapes runCalls(const Json& data, const Shapes& shapes, Json& reply, std::string& document)
try {
    Part::Occt::Calls calls;
    for (const auto& call : data.at("calls")) {
        auto& [name, args] = calls.emplace_back();
        name = call.at(0).get<std::string>();
        for (const auto& value : call.at(1)) {
            args.push_back(decodeArg(value, shapes));
        }
    }
    require(!calls.empty());
    auto result = Part::Occt::replay(data.at("algorithm").get<std::string>(), calls, document);
    if (result.error) {
        try {
            std::rethrow_exception(result.error);
        }
        catch (const Standard_Failure& error) {
            reply["exception"] = modelFailure(0, error).metadata.at("exception");
            reply["error"] = message(error.what());
        }
    }
    for (auto& [gravity, text] : result.messages) {
        reply["messages"].push_back({gravity, message(std::move(text))});
    }
    if (result.counts.size() > maxValues()) {
        throw Error(Failure::Limit, "OCCT metadata exceeds size limit");
    }
    reply["counts"] = result.counts;
    auto& numbers = reply["numbers"] = Json::array();
    for (double value : result.numbers) {
        numbers.push_back(number(value));
    }
    document = std::move(result.document);
    return std::move(result.shapes);
}
catch (const std::logic_error&) {  // std::map::at, std::vector::at, std::stod
    throw Error(Failure::Invalid, "Malformed OCCT calls");
}
catch (const std::bad_variant_access&) {
    throw Error(Failure::Invalid, "Malformed OCCT calls");
}

Part::Occt::Reply decodeCalls(const Json& data, Shapes shapes)
{
    Part::Occt::Reply reply;
    reply.shapes = std::move(shapes);
    reply.counts = data.at("counts").get<std::vector<int>>();
    for (const auto& value : data.at("numbers")) {
        reply.numbers.push_back(number(value));
    }
    if (data.contains("messages")) {
        reply.messages = data.at("messages").get<std::vector<std::pair<int, std::string>>>();
    }
    if (data.contains("error")) {
        const auto text = data.at("error").get<std::string>();
        require(text.size() <= maxMessage && reply.shapes.empty());
        try {
            rethrow(ModelError(data.at("exception").get<std::string>(), text));
        }
        catch (const Standard_Failure&) {
            reply.error = std::current_exception();
        }
    }
    return reply;
}
}  // namespace OcctWorker
