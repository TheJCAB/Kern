#include "ToolUtilities.h"

#include "StringUtilities.h"

#include <format>
#include <iostream>
#include <optional>
#include <ranges>
#include <stdexcept>

namespace {
    template<class... Ts> struct overloaded : Ts... { using Ts::operator()...; }; // (1)
    template<class... Ts> overloaded(Ts...) -> overloaded<Ts...>;  

    // Escapes only what would break the console line, and deliberately not the quotes: escaping them is exactly
    // what made the old output unreadable.
    std::string CollapseToLine(std::string const& text)
    {
        std::string copy = text;
        ReplaceNewlinesIn(copy, "\\n");
        ReplaceIn(copy, "\t", "\\t");
        return copy;
    }

    // Cuts the text at the limit without ever splitting a UTF-8 character, and marks that it was cut.
    std::string Truncated(std::string const& text, std::size_t limit)
    {
        if (text.size() <= limit)
        {
            return text;
        }

        std::size_t cut = limit;
        while (cut > 0 && (static_cast<unsigned char>(text[cut]) & 0xC0) == 0x80)
        {
            --cut;
        }
        if (cut == 0)
        {
            return text.substr(0, limit) + "...";
        }
        return text.substr(0, cut) + "...";
    }
}

std::optional<std::string> ToolResultError(std::string const& result)
{
    json const parsed = json::parse(result, nullptr, false);
    if (!parsed.is_object())
    {
        return std::nullopt;
    }

    auto const it = parsed.find("error");
    if (it == parsed.end())
    {
        return std::nullopt;
    }

    return it->is_string() ? it->get<std::string>() : it->dump();
}

std::string DescribeToolCall(std::string_view name, json const& arguments, std::size_t argumentLimit)
{
    if (arguments.is_discarded())
    {
        return std::format("{}(arguments could not be read)", name);
    }

    if (!arguments.is_object())
    {
        return std::format("{}({})", name, Truncated(CollapseToLine(arguments.dump()), argumentLimit));
    }

    if (arguments.empty())
    {
        return std::format("{}()", name);
    }

    std::string rendered;
    for (auto const& [key, value] : arguments.items())
    {
        if (!rendered.empty())
        {
            rendered += ", ";
        }
        rendered += std::format("{}={}", key, value.is_string() ? CollapseToLine(value.get<std::string>()) : value.dump());
    }
    return std::format("{}({})", name, Truncated(rendered, argumentLimit));
}

std::string DescribeToolResult(std::string_view name, std::string const& result, std::size_t previewLimit)
{
    if (std::optional<std::string> const error = ToolResultError(result))
    {
        return std::format("{}: {}", name, Truncated(CollapseToLine(*error), previewLimit));
    }

    std::string  preview;
    json const parsed = json::parse(result, nullptr, false);
    if (parsed.is_string())
    {
        preview = CollapseToLine(parsed.get<std::string>());
    }
    else if (parsed.is_discarded())
    {
        preview = CollapseToLine(result);
    }
    else
    {
        preview = parsed.dump();
    }

    if (preview.empty())
    {
        return std::format("{} -> (no output)", name);
    }
    if (preview.size() > previewLimit)
    {
        return std::format("{} -> {} [{} bytes]", name, Truncated(preview, previewLimit), result.size());
    }
    return std::format("{} -> {}", name, preview);
}

std::vector<std::string> ParseExcludeArgument(json const& arguments)
{
    auto const it = arguments.find("exclude");
    if (it == arguments.end() || it->is_null())
    {
        return {};
    }

    if (!it->is_array())
    {
        throw ToolArgumentError("parameter 'exclude' must be an array of directory names");
    }

    std::vector<std::string> exclude;
    exclude.reserve(it->size());

    for (std::size_t index = 0; index < it->size(); ++index)
    {
        json const& element = (*it)[index];
        if (!element.is_string())
        {
            throw ToolArgumentError("parameter 'exclude' entry at index " + std::to_string(index) + " must be a string");
        }

        std::string const name = element.get<std::string>();
        if (name.empty())
        {
            throw ToolArgumentError("parameter 'exclude' contains an empty directory name");
        }
        if (name.find('/') != std::string::npos || name.find('\\') != std::string::npos)
        {
            throw ToolArgumentError("parameter 'exclude' entry '" + name + "' contains a path separator; each entry must be a bare directory name");
        }
        if (name == "." || name == "..")
        {
            throw ToolArgumentError("parameter 'exclude' entry '" + name + "' is not a directory name");
        }

        exclude.push_back(name);
    }

    return exclude;
}

json BuildPayloadToolDefinitions(std::span<ToolDefinition const> const tools, ToolsRuntimeContext const& context)
{
    auto result = json::array();
    for (auto&& toolDef : tools)
    {
        if (toolDef.isAvailable != nullptr && !toolDef.isAvailable(context))
        {
            continue;
        }
        json toolJson = {
            { "name"       , toolDef.name        },
            { "description", toolDef.description },
        };

        // Always emit "parameters", even for tools without any: some providers (e.g. Cerebras)
        // reject a function definition that lacks it.
        {
            json parametersJson = {
                { "type"      , "object" },
                { "properties", json::object() },
                { "required"  , json::array()  },
            };

            auto& properties = parametersJson["properties"];
            auto& required   = parametersJson["required"];

            auto const addParameter = [&](ToolParameter const& param, bool const isRequired)
            {
                auto const addParameterBase =
                    [&](ToolParameterBase const& parameter, std::string_view const type) -> json&
                    {
                        if (isRequired) required.push_back(std::string(parameter.name));
                        return properties[parameter.name] = {
                            { "type"       , type                  },
                            { "description", parameter.description },
                        };
                    };

                std::visit(
                    overloaded{
                        [&](StringToolParameter const& parameter)
                        {
                            addParameterBase(parameter, "string");
                        },
                        [&](IntegerToolParameter const& parameter)
                        {
                            json& parameterJson = addParameterBase(parameter, "number");
                            if (parameter.minimum.has_value())
                            {
                                parameterJson["minimum"] = *parameter.minimum;
                            }
                            if (parameter.maximum.has_value())
                            {
                                parameterJson["maximum"] = *parameter.maximum;
                            }
                        },
                        [&](BoolToolParameter const& parameter)
                        {
                            addParameterBase(parameter, "boolean");
                        },
                        [&](StringArrayToolParameter const& parameter)
                        {
                            json& parameterJson = addParameterBase(parameter, "array");
                            parameterJson["items"] = { { "type", "string" } };
                        },
                    },
                    param
                );
            };

            for (auto&& param : toolDef.requiredParameters)
            {
                addParameter(param, true);
            }

            for (auto&& param : toolDef.optionalParameters)
            {
                addParameter(param, false);
            }

            if (required.empty())
            {
                parametersJson.erase("required");
            }

            toolJson["parameters"] = std::move(parametersJson);
        }

        result.push_back(
            json::object({
                { "type"    , "function" },
                { "function", std::move(toolJson) },
            })
        );
    }
    return result;
}

std::optional<ToolCall> ParseToolCall(json const& toolCall)
{
    // See if we got an old-school textual tool call.
    auto functionName = toolCall.value<std::string>("tool", {});
    if (!functionName.empty())
    {
        return ToolCall{
            .id        = {},
            .name      = std::move(functionName),
            .arguments = toolCall,
        };
    }

    // Note: ollama doesn't include the "type".
    if (toolCall.value<std::string>("type", "function") != "function" || !toolCall.contains("function"))
    {
        // Not a function.
        return {};
    }
    auto const function = GetOrDefault(toolCall, "function", json::object());
    functionName   = function.value<std::string>("name", {});
    if (functionName.empty())
    {
        return {};
    }

    auto const argumentsIt = function.find("arguments");
    json const argumentsObject =
        argumentsIt == function.end() ? json::object() :
        argumentsIt->is_object()      ? *argumentsIt :
        argumentsIt->is_string()      ? json::parse(argumentsIt->get_ref<std::string const&>(), nullptr, 0) :
                                        json::object();
    return ToolCall{
        .id        = toolCall.value<std::string>("id", {}),
        .name      = std::move(functionName),
        .arguments = argumentsObject,
    };
}

std::optional<ToolCallDelta> ParseToolCallDelta(json const& toolCall)
{
    // Note: ollama doesn't include the "type".
    if (GetOrDefault(toolCall, "type", "function") != "function")
    {
        // Not a function.
        return {};
    }
    auto function = toolCall.value("function", json::object());
    return ToolCallDelta{
        .index     = GetOrDefault(toolCall, "index"    , size_t{}),
        .id        = GetOrDefault(toolCall, "id"       , ""),
        .name      = GetOrDefault(function, "name"     , ""),
        .arguments = GetOrDefault(function, "arguments", ""),
    };
}

std::vector<ToolCall> ParseToolCalls(json::array_t const& toolCalls)
{
    std::vector<ToolCall> result;
    for (auto& jsonToolCall : toolCalls)
    {
        if (auto toolCall = ParseToolCall(jsonToolCall))
        {
            result.push_back(std::move(*toolCall));
        }
    }
    return result;
}

std::vector<ToolCallDelta> ParseToolCallsDelta(json::array_t const& toolCalls)
{
    std::vector<ToolCallDelta> result;
    for (auto& jsonToolCall : toolCalls)
    {
        if (auto toolCall = ParseToolCallDelta(jsonToolCall))
        {
            result.push_back(std::move(*toolCall));
        }
    }
    return result;
}

std::string BuildToolPromptFragments(std::span<ToolDefinition const> tools)
{
    std::string fragments;

    for (ToolDefinition const& tool : tools)
    {
        if (tool.promptFragment.empty())
        {
            continue;
        }

        // The prompt it is appended to already ends with a newline, so a leading newline makes the blank
        // line between paragraphs and a trailing one lets whatever comes next start on its own line.
        fragments += '\n';
        fragments.append(tool.promptFragment);
        fragments += '\n';
    }

    return fragments;
}
std::string CallTool(std::string_view const name, json const& arguments, ToolsRuntimeContext const& context, std::string_view const parentSessionId, std::span<ToolDefinition const> const tools)
{
    auto const it = std::ranges::find_if(tools, [&](auto& toolDef){ return toolDef.name == name; });
    if (it == tools.end())
    {
        std::string const message = name.empty() ? "the tool call named no tool" : std::format("unknown tool '{}'", name);
        return json{ { "error", message } }.dump();
    }

    auto& toolDef = *it;

    try
    {
        return toolDef.callTool(arguments, context, parentSessionId).dump();
    }
    catch (std::exception const e)
    {
        return json{ { "error", e.what() } }.dump();
    }
}

std::optional<std::string> ParseToolCall(std::string_view const text, ToolsRuntimeContext const& context, std::string_view const parentSessionId, std::span<ToolDefinition const> const tools)
{
    json const jsonToolCall = json::parse(text.begin(), text.end(), nullptr, false);
    if (!jsonToolCall.is_object())
    {
        return {};
    }
    
    if (auto toolCall = ParseToolCall(jsonToolCall))
    {
        return CallTool(toolCall->name, std::move(toolCall->arguments), context, parentSessionId, tools);
    }

    return {};
}
