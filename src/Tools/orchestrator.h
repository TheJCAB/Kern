#pragma once

#include <ToolUtilities.h>

#include "subagent.h"

#include "compact.h"
#include "delete_file.h"
#include "historian.h"
#include "implement.h"
#include "lua.h"
#include "note.h"
#include "read_file_chunk.h"
#include "research.h"

#include <string_view>

namespace Tools::orchestrator
{

// The tools a sub-orchestrator conducts one portion of a task with: exactly the tools of the root session without the
// orchestrator tool itself, which is what keeps the division of a task one level deep instead of a tower.
constexpr ToolDefinition Tools[] =
{
    ::Tools::research::Definition,
    ::Tools::implement::Definition,
    ::Tools::historian::Definition,
    read_file_chunk,
    note,
    compact,
    delete_file,
    luaReadOnly,
};

// The role, as pure data: the only thing this header adds to the generic subagent tool.
inline constexpr subagent::SubagentSpec Spec
{
    .name                 = "orchestrator",
    .description          = "Delegate one portion of a divided task to an orchestrator subagent. "
                            "This subagent plans its portion and delegates the mechanical work inside it to its own `research`, `implement` and `historian` subagents, so it is the right delegate for a task whose parts each need their own plan rather than one line of work. "
                            "It cannot divide its portion any further, and it has no way to compile or run the workspace build itself.",
    .promptFragment       = "The `orchestrator` tool is how a task becomes several lines of work instead of one. "
                            "Divide when the task splits into portions that each need their own plan and their own chain of delegations: a survey of several subsystems, or a change that must be understood area by area before anything is touched. "
                            "Give every portion its own prompt naming the exact paths and the exact intended change, because sub-orchestrators cannot see this conversation or each other. "
                            "A portion a single `research` or `implement` call would cover needs no orchestrator, and a sub-orchestrator cannot divide its own portion again, so a task whose real division is deeper than one level is one to divide once, into portions that each fit one plan. "
                            "Every subagent anywhere in the tree counts against the same cap of 8 live sessions, so a sub-orchestrator's own subagents spend the budget you see from here: keep the number of portions small, grant turns against what each portion actually needs, and release a portion's `sessionId` as soon as no follow-up is possible. "
                            "Recombine what the portions report yourself, because only you hold the whole task.",
    .systemPromptFileName = "OrchestratorSystemPrompt.txt",
    .tools                = Tools,
};

using Tool = subagent::SubagentTool<Spec>;

// The role supplies data only: everything below is derived from `Spec`.
constexpr ToolDefinition Definition = Tool::Definition;
constexpr auto RequiredParameters = Tool::RequiredParameters;
constexpr auto OptionalParameters = Tool::OptionalParameters;

// The whole tool list of the root session: the orchestrator tool itself, plus the tools it hands to a
// sub-orchestrator, so that the list a task is divided with and the list a portion is conducted with cannot drift
// apart. `::Tools::` is qualified because the array above hides the enclosing namespace inside this one.
constexpr ToolDefinition RootTools[] =
{
    Definition,
    ::Tools::research::Definition,
    ::Tools::implement::Definition,
    ::Tools::historian::Definition,
    read_file_chunk,
    note,
    compact,
    delete_file,
    luaReadOnly,
};

} // namespace Tools::orchestrator
