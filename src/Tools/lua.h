#pragma once

#include <JsonUtilities.h>
#include <LuaRuntime.h>
#include <ToolUtilities.h>

#include <string>
#include <string_view>

// The script is the only input: every limit and every library is fixed policy inside RunLuaScript, so the model
// cannot widen the sandbox by naming a path, an executable, an environment value, a timeout or a heap size.
inline json LuaTool(json const& arguments, ToolsRuntimeContext const& /* context */, std::string_view /* parentSessionId */)
{
    std::string code;
    if (auto const found = arguments.find("code"); found != arguments.end() && !found->is_null())
    {
        if (!found->is_string())
        {
            return { { "error", "`code` must be a string holding the Lua script to run" },
                     { "errorCode", "invalid_argument" },
                     { "status", "invalid_argument" },
                     { "ok", false } };
        }
        code = found->get<std::string>();
    }

    if (code.empty())
    {
        return { { "error", "`code` is required: the Lua script to run" },
                 { "errorCode", "invalid_argument" },
                 { "status", "invalid_argument" },
                 { "ok", false } };
    }

    // RunLuaScript already answers with the tool-shaped object, whose `error` member marks a failed call.
    return RunLuaScript(code);
}

constexpr ToolParameter LuaToolParameters[] =
{
    StringToolParameter{ "code", "The Lua 5.5 script to run. It must return its answer with an explicit `return` statement; a returned string, number, boolean or table comes back as JSON." },
};

constexpr ToolDefinition lua
{
    .name               = "lua",
    .description        = "Run a Lua 5.5 script in a fresh, sandboxed Lua state per call, so nothing persists between "
                          "calls and each call must be self-contained. Only the `base`, `table`, `string`, `math`, "
                          "`utf8` and `coroutine` libraries are available: there is no `io`, `os`, `package`, "
                          "`require`, `dofile`, `loadfile` or `load`, so a script can neither read nor write files, "
                          "run processes or reach the network, and every input it needs must be given as a literal "
                          "in the code. `print(...)` output is captured and returned in `output`, and the value of "
                          "the explicit `return` comes back in `result` as JSON-safe data. The script, its output, "
                          "its run time and its memory are all capped, so a script that loops forever or allocates "
                          "without bound fails as `instruction_limit` or `memory_limit` instead of hanging. Use it "
                          "for arithmetic, algorithms and transforming data the caller supplies, for example JSON "
                          "in and JSON out over `json`-shaped tables. It is not a way to inspect the workspace.",
    .requiredParameters = LuaToolParameters,
    .callTool           = LuaTool,
    .promptFragment     = "Lua is for computation only: it cannot read or write files, run processes or touch the "
                          "workspace, so it never substitutes for read_file_chunk or git. A workspace fact must be "
                          "obtained with those tools and passed into the script as a literal instead.",
};
