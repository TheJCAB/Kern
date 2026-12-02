#pragma once

#include <ToolUtilities.h>

#include "subagent.h"

#include "glob.h"
#include "grep.h"
#include "read_file_chunk.h"
#include "browse.h"
#include "note.h"

#include <iterator>
#include <string>
#include <string_view>
#include <vector>

namespace Tools::research
{

// The tools that the researcher may always use. `build` is added on top of this list only when
// the workspace declares a build, which `Spec` asks for below; the orchestrator never gets `build`.
constexpr ToolDefinition Tools[] =
{
    glob,
    grep,
    read_file_chunk,
    note,
    browse::browse,
};

// The role, as pure data: the only thing this header adds to the generic subagent tool.
inline constexpr subagent::SubagentSpec Spec
{
    .name                 = "research",
    .description          = "Delegate a research task to a research subagent. "
                            "This subagent may perform tasks like globbing, grepping, and reading files to gain knowledge of the workspace. "
                            "When the workspace declares a build, it may also run the fixed build command to report pre-existing build errors.",
    .promptFragment       = "A research subagent can read the workspace but never change it: ask it for facts, never for an edit. "
                            "It can glob, grep, read files and browse, so it is the right delegate for a question whose files and lines "
                            "have to be found before it can be answered, and it may run the workspace build when errors are reported "
                            "that way. Expect it to answer with the paths and lines it relied on, so that its finding can be checked "
                            "or acted on without asking again.",
    .systemPromptFileName = "ResearchSystemPrompt.txt",
    .tools                = Tools,
    .offersBuildTool      = true,
};

using Tool = subagent::SubagentTool<Spec>;

// The role supplies data only: everything below is derived from `Spec`.
constexpr ToolDefinition Definition = Tool::Definition;
constexpr auto RequiredParameters = Tool::RequiredParameters;
constexpr auto OptionalParameters = Tool::OptionalParameters;

}
// namespace Tools::research
