#pragma once

#include <JsonUtilities.h>
#include <ToolUtilities.h>

#include <string>
#include <string_view>
#include <vector>

// The one tool that edits the conversation it is part of: it drops the calls it is given, and the results that answered
// them, from the history of the session in which it runs. The pair leaves together, because an endpoint rejects an
// assistant tool call with no answer and an answer to a call no message requests. The session binds the eraser into the
// context, so nothing here holds state of its own.
inline json CompactTool(json const& arguments, ToolsRuntimeContext const& context, std::string_view /* parentSessionId */)
{
    if (!context.compactConversation)
    {
        return { { "error", "this session cannot compact its own conversation" }, { "errorCode", "not_available" } };
    }

    if (!arguments.contains("callIds") || !arguments.at("callIds").is_array())
    {
        return { { "error", "callIds is required: the JSON array of tool call ids to remove" },
                 { "errorCode", "invalid_argument" } };
    }

    std::vector<std::string> callIds;
    for (json const& entry : arguments.at("callIds"))
    {
        if (!entry.is_string())
        {
            return { { "error", "callIds must hold strings only: each entry is one tool call id" },
                     { "errorCode", "invalid_argument" } };
        }
        callIds.push_back(entry.get<std::string>());
    }

    if (callIds.empty())
    {
        return { { "error", "callIds is empty: name at least one tool call id to remove" },
                 { "errorCode", "invalid_argument" } };
    }

    return context.compactConversation(callIds);
}

constexpr ToolParameter CompactToolParameters[] =
{
    StringArrayToolParameter{ "callIds", "The ids of the tool calls to remove, exactly as they appear in the id of an "
                                         "assistant tool_calls entry and in the tool_call_id of the result that "
                                         "answered it. Each id removes that call and its whole result. An id whose "
                                         "result is not in the conversation yet still belongs to the turn in flight "
                                         "and is refused." },
};

constexpr ToolDefinition compact
{
    .name               = "compact",
    .description        = "Remove tool calls that are finished with, together with the results that answered them, "
                          "from this conversation, to give back the context they occupy. Removal is permanent and "
                          "cannot be undone: whatever a removed result told you is gone from the history, so keep the "
                          "fact in a note, or read it again first. Reports how much went away. The removed token figure "
                          "is an estimate derived from the character count and the ratio this session measured, not a "
                          "counted value. Every tool result's "
                          "content begins with a [tool_call_id: ...] header naming the call that produced it, and "
                          "those ids are the ones this tool takes, copied verbatim.",
    .requiredParameters = CompactToolParameters,
    .callTool           = CompactTool,
    .promptFragment     = "Compaction is the one edit to your own context that costs only what you choose to forget: "
                          "it erases the calls whose work is finished, and their results, from the conversation for "
                          "good. Compact in batches once a line of work ends, never the turn in flight, and only "
                          "calls whose facts are no longer relevant or already live somewhere durable: a note, a later reading of the same "
                          "region, the last build. Every removal rewrites the prompt prefix and so invalidates the "
                          "cached prefix, which is why it is amortised over the turns that follow rather than paid "
                          "between every turn. Keep any call a later step still reasons about, and never remove one "
                          "to hide a mistake: the transcript outside the conversation keeps the record.",
};
