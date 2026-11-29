#pragma once

#include <ToolUtilities.h>

#include "subagent.h"

#include "git.h"
#include "glob.h"

#include <string>
#include <string_view>

namespace Tools::historian
{

// The historian gets exactly these two tools: it can neither edit files nor modify the repository.
constexpr ToolDefinition Tools[] =
{
    git,
    glob,
};

inline json ToolFunction(json const& arguments, ToolsRuntimeContext const& context, std::string_view const parentSessionId)
{
    return Tools::subagent::RunSubagent(context, parentSessionId, "historian", "HistorianSystemPrompt.txt", Tools, arguments);
}

constexpr ToolParameter RequiredParameters[] =
{
    StringToolParameter{ "prompt", "The **user** prompt that you provide to the subagent. It MUST state exactly which repository question to answer, "
                                   "and MUST carry every instruction and piece of context the answer needs: the subagent cannot see the "
                                   "orchestrator conversation." }
};

constexpr ToolParameter OptionalParameters[] =
{
    StringToolParameter
    {
        "sessionId",
        "Resume this live subagent session instead of starting a new one: pass the `sessionId` an earlier historian "
        "result reported. The subagent keeps its whole conversation, so send only the delta, and `turns` is granted "
        "on top of the budget it already has."
    },
    IntegerToolParameter
    {
        { "turns", "Turn budget for this call, granted on top of what a resumed session already holds. Defaults to "
                   "10; one session may never be granted more than 60 turns over its whole lifetime." },
        1, 60
    },
    BoolToolParameter
    {
        "release",
        "Release the subagent session named by `sessionId`, freeing its memory for good: it can never be resumed "
        "afterwards. Only 8 subagent sessions may be live at once, so release the ones you are done with. `prompt` "
        "is ignored when this is true."
    },
};

constexpr ToolDefinition Definition
{
    .name               = "historian",
    .description        = "Delegate a question about the state of the working directory or the history of the current HEAD "
                          "to a historian subagent. "
                          "The subagent is read-only, so it can never modify the repository or any file. "
                          "It answers with a digested report rather than with raw command output. "
                          "The result reports `ok`, `sessionId`, `status`, `errorCode`, `stoppedAtTurnLimit`, `turns_used`, "
                          "`turns_allowed` and `summary`; when it ran out of turns it still reports what it found, with "
                          "`status` \"stopped_at_turn_limit\" and `errorCode` \"too_many_turns\".",
    .requiredParameters = RequiredParameters,
    .optionalParameters = OptionalParameters,
    .callTool           = ToolFunction,
    .promptFragment     = "Reach for `historian` whenever the state of the repository or the history of HEAD matters, "
                          "such as what is uncommitted, what the recent commits did, or which files a change touched, "
                          "instead of guessing from the files you read yourself. When a historian session stops, hand "
                          "its `sessionId` back together with `turns` to continue it rather than starting a new one, "
                          "because a restart throws away everything it has already digested.",
};

}
// namespace Tools::historian
