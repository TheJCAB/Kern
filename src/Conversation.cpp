#include "Conversation.h"

#include <algorithm>
#include <cstddef>
#include <format>
#include <utility>
namespace
{
    // The string member `key` of `object`, or an empty string when it is absent or not a string; nothing here may throw.
    std::string ReadStringMember(json const& object, char const* const key)
    {
        auto const value = object.find(key);
        if (value == object.end() || !value->is_string())
        {
            return {};
        }
        return value->get<std::string>();
    }

    // True when `toolCall` is a call to the note tool whose arguments carry the id `noteId`. The arguments travel as JSON
    // text rather than as an object, so they are parsed here, and text that is not a JSON object simply does not match.
    bool IsNoteCallFor(json const& toolCall, std::string_view const noteId)
    {
        if (!toolCall.is_object())
        {
            return false;
        }

        auto const function = toolCall.find("function");
        if (function == toolCall.end() || !function->is_object() || ReadStringMember(*function, "name") != "note")
        {
            return false;
        }

        auto const arguments = function->find("arguments");
        if (arguments == function->end() || !arguments->is_string())
        {
            return false;
        }

        json const parsed = json::parse(arguments->get<std::string>(), nullptr, false);
        if (!parsed.is_object())
        {
            return false;
        }
        return ReadStringMember(parsed, "id") == noteId;
    }
}  // namespace

// The call id is named in the content as well as in the envelope field: the envelope field is never rendered as text,
// so without this header the model cannot read back the id of the call a result answers, and the compact tool needs
// ids it can copy verbatim.
ConversationMessage MakeToolResultMessage(std::string toolCallId, std::string_view result)
{
    std::string content = std::format("[tool_call_id: {}]\n{}", toolCallId, result);

    return ConversationMessage{
        .role       = "tool",
        .content    = std::move(content),
        .toolCallId = std::move(toolCallId),
    };
}

ConversationMessage MakeAssistantToolCallsMessage(std::string_view content, std::span<ToolCall const> toolCalls)
{
    json::array_t toolCallsJson{};
    toolCallsJson.reserve(toolCalls.size());

    // The arguments go out as JSON text, the shape an OpenAI-style endpoint expects, not as an object.
    for (auto const& toolCall : toolCalls)
    {
        toolCallsJson.push_back(json{
            { "id"      , toolCall.id   },
            { "type"    , "function"    },
            { "function", json{
                { "name"     , toolCall.name },
                { "arguments", toolCall.arguments.is_discarded() ? json::object().dump() : toolCall.arguments.dump() },
            } },
        });
    }

    return ConversationMessage{
        .role      = "assistant",
        .content   = std::string(content),
        .toolCalls = std::move(toolCallsJson),
    };
}
// A note is retired by a later call that names its id rather than by any state of the tool itself, so this is the one
// rule both the live session and a replay apply to make the retired note leave the conversation.
bool RetireNote(std::vector<ConversationMessage>& history, std::string_view const noteId)
{
    if (noteId.empty())
    {
        return false;
    }

    for (std::size_t messageIndex = 0; messageIndex < history.size(); ++messageIndex)
    {
        ConversationMessage& message = history[messageIndex];
        if (message.role != "assistant" || message.toolCalls.empty())
        {
            continue;
        }

        auto const matching = std::ranges::find_if(message.toolCalls,
                                                   [noteId](json const& toolCall) { return IsNoteCallFor(toolCall, noteId); });
        if (matching == message.toolCalls.end())
        {
            continue;
        }

        std::string const removedCallId = matching->value("id", std::string{});
        message.toolCalls.erase(matching);

        // An assistant message that asked only for the retired note and said nothing of its own is an empty husk now.
        if (message.toolCalls.empty() && message.content.empty())
        {
            history.erase(history.begin() + static_cast<std::ptrdiff_t>(messageIndex));
        }

        if (!removedCallId.empty())
        {
            std::erase_if(history,
                          [&removedCallId](ConversationMessage const& result)
                          { return result.role == "tool" && result.toolCallId == removedCallId; });
        }
        return true;
    }

    return false;
}

json BuildChatPayload(std::span<ConversationMessage const> const history,
                      std::string_view const transientUserMessage,
                      ChatPayloadOptions const& options)
{
    json::array_t messages{};

    auto appendMessage = [&](ConversationMessage const& message)
    {
        json messageJson = {
            { "role"   , message.role    },
            { "content", message.content },
        };

        if (!message.toolCallId.empty())
        {
            messageJson["tool_call_id"] = message.toolCallId;
        }

        if (!message.toolCalls.empty())
        {
            messageJson["tool_calls"] = message.toolCalls;
        }

        messages.push_back(std::move(messageJson));
    };

    for (auto const& message : history)
    {
        appendMessage(message);
    }
    if (!transientUserMessage.empty())
    {
        appendMessage({ .role = "user", .content = std::string(transientUserMessage) });
    }

    // The decoding parameters are deliberately hard-coded: temperature, top_p and n are left at their defaults.
    // TODO: ask services that support it for a final usage-only chunk via "stream_options": { "include_usage": true },
    // which is the documented way to receive the token counts the REPL now reports. It is deliberately not sent yet:
    // stream_options is an OpenAI extension, so a service that rejects unknown fields would fail every request, trading
    // a single diagnostic line for a total outage. Enabling it therefore has to be an opt-in per endpoint (a field on
    // the endpoint descriptor, carried through as an option of this payload builder) rather than an unconditional member
    // of every payload. Until then usage is reported only when a service volunteers it, which Runware already does in its
    // streamed chunks.
    json result{
        { "tools", options.toolDefinitions },
        { "stream", true },
        //{ "temperature", 0.7 },
        //{ "top_p", 1.0 },
        //{ "n", 1 },
        { "messages", std::move(messages) },
    };
    if (!options.modelName.empty())
    {
        result["model"] = options.modelName;
    }
    if (options.maxTokens != 0)
    {
        result["max_tokens"] = options.maxTokens;
    }
    return result;
}

json BuildPromptFilesJson(std::span<PromptFile const> promptFiles)
{
    json::array_t result;
    result.reserve(promptFiles.size());
    for (PromptFile const& promptFile : promptFiles)
    {
        result.push_back(json{
            { "filename", promptFile.filename },
            { "content", promptFile.content },
        });
    }
    return result;
}

ConversationMessage MakePromptMessage(std::string_view prompt, std::span<PromptFile const> promptFiles)
{
    std::string content{ prompt };
    if (!promptFiles.empty())
    {
        content += "\n\nPrompt files:\n";
        content += BuildPromptFilesJson(promptFiles).dump(2);
    }
    return ConversationMessage{
        .role = "user",
        .content = std::move(content),
    };
}
