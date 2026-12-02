#pragma once

#include "JsonUtilities.h"
#include "ToolUtilities.h"

#include <span>
#include <string>
#include <string_view>

struct PromptFile
{
    std::string filename;
    std::string content;
};

// One entry of the conversation as the model sees it: a role, its text, and either the id of the tool call this
// message answers or the tool calls this message requests.
struct ConversationMessage
{
    std::string   role      {};
    std::string   content   {};
    std::string   toolCallId{};
    json::array_t toolCalls {};
};

// The message that carries one tool result back to the model, tied to the call by its id.
ConversationMessage MakeToolResultMessage(std::string toolCallId, std::string_view result);

// The assistant turn that requests tool calls, which must precede the results in the conversation.
ConversationMessage MakeAssistantToolCallsMessage(std::string_view content, std::span<ToolCall const> toolCalls);

// What a request needs besides the conversation: the model, its already-built tool definitions, the output cap
// and whether the response is streamed.
struct ChatPayloadOptions
{
    std::string modelName{};
    // Built once per session, so that every request of that session carries the same tool prefix.
    json        toolDefinitions{ json::array() };
    unsigned    maxTokens = 0; // 0 = send no limit
};

json BuildPromptFilesJson(std::span<PromptFile const> promptFiles);
ConversationMessage MakePromptMessage(std::string_view prompt, std::span<PromptFile const> promptFiles);

// Builds the request body: `history` followed by `transientMessages`, which are shown to the model for this
// request only and never become part of the conversation.
json BuildChatPayload(std::span<ConversationMessage const> history,
                      std::string_view transientUserMessage,
                      ChatPayloadOptions const& options);
