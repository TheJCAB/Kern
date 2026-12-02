#pragma once

#include <ToolUtilities.h>

#include "subagent.h"

#include "glob.h"
#include "grep.h"
#include "read_file_chunk.h"
#include "edit_file_lines.h"
#include "write_file.h"
#include "delete_file.h"
#include "note.h"

#include <iterator>
#include <string>
#include <string_view>
#include <vector>

namespace Tools::implement
{

// The tools that the implementer may always use. `build` is added on top of this list only
// when the workspace declares a build, which `Spec` asks for below; this tool is never handed
// to the orchestrator or to any other subagent.
constexpr ToolDefinition Tools[] =
{
    read_file_chunk,
    edit_file_lines,
    write_file,
    delete_file,
    note,
};

// The role, as pure data: the only thing this header adds to the generic subagent tool.
inline constexpr subagent::SubagentSpec Spec
{
    .name                 = "implement",
    .description          = "Delegate an implementation task. "
                            "This tool may only perform reads and writes to files that you specifically mention. "
                            "The task can be high level or more mechanical. "
                            "For instance 'Refactor the body of the inner loop in function A of file F into its own function B', "
                            "'Rename the A member of class B from file F to C, including references in files G, H and I', "
                            "'Turn the global variable A into a parameter passed to all functions that need it transitively. Files: F, G, H', "
                            "etc...",
    .promptFragment       = "An implement subagent can edit the files it is given but cannot search the workspace: it has no glob, grep "
                            "or browse, so name every file and path that the change touches and state the exact intended change instead "
                            "of a direction to explore. It can run the workspace build, so it reports whether the change compiles rather "
                            "than leaving that to you. One delegation should carry one coherent change, and the same change is finished "
                            "by resuming its session, not by delegating the remainder again.",
    .systemPromptFileName = "ImplementSystemPrompt.txt",
    .tools                = Tools,
    .offersBuildTool      = true,
};

using Tool = subagent::SubagentTool<Spec>;

// The role supplies data only: everything below is derived from `Spec`.
constexpr ToolDefinition Definition = Tool::Definition;
constexpr auto RequiredParameters = Tool::RequiredParameters;
constexpr auto OptionalParameters = Tool::OptionalParameters;

}
// namespace Tools::implement
