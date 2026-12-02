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

// The role, as pure data: the only thing this header adds to the generic subagent tool.
inline constexpr subagent::SubagentSpec Spec
{
    .name                 = "historian",
    .description          = "Delegate a question about the state of the working directory or the history of the current HEAD "
                            "to a historian subagent. "
                            "The subagent is read-only, so it can never modify the repository or any file. "
                            "It answers with a digested report rather than with raw command output.",
    .promptFragment       = "Reach for `historian` whenever the state of the repository or the history of HEAD matters, "
                            "such as what is uncommitted, what the recent commits did, or which files a change touched, "
                            "instead of guessing from the files you read yourself.",
    .systemPromptFileName = "HistorianSystemPrompt.txt",
    .tools                = Tools,
};

using Tool = subagent::SubagentTool<Spec>;

// The role supplies data only: everything below is derived from `Spec`.
constexpr ToolDefinition Definition = Tool::Definition;
constexpr auto RequiredParameters = Tool::RequiredParameters;
constexpr auto OptionalParameters = Tool::OptionalParameters;

}
// namespace Tools::historian
