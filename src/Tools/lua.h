#pragma once

#include <JsonUtilities.h>
#include <LuaRuntime.h>
#include <ToolUtilities.h>
#include <chrono>
#include <format>
#include <optional>
#include <string>
#include <string_view>

// What a script may touch: `None` exposes no `file` table, `Read` grants `file.read`/`file.exists`, and `ReadWrite`
// grants those plus `file.write`/`file.append`. It is a property of the definition the session holds, never of a
// tool list parsed at call time.
enum class LuaFileCapability { None, Read, ReadWrite };

// The script is the only required input and every limit is fixed policy inside RunLuaScript, so the model cannot
// widen the sandbox by naming a path, an executable or a heap size; the one thing it may narrow is the wall-clock
// deadline, through `timeoutMs`, and only within the fixed range LuaMinTimeout..LuaMaxTimeout.
template <LuaFileCapability Capability>
inline json LuaTool(json const& arguments, ToolsRuntimeContext const& context, std::string_view /* parentSessionId */)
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

    LuaRunOptions options;
    if (auto const found = arguments.find("timeoutMs"); found != arguments.end() && !found->is_null())
    {
        auto const invalid = [](std::int64_t const minimum, std::int64_t const maximum)
        {
            return json{ { "error", std::format("`timeoutMs` must be an integer between {} and {}", minimum, maximum) },
                         { "errorCode", "invalid_argument" },
                         { "status", "invalid_argument" },
                         { "ok", false } };
        };
        auto const minimum = LuaMinTimeout.count();
        auto const maximum = LuaMaxTimeout.count();

        if (!found->is_number_integer())
        {
            return invalid(minimum, maximum);
        }
        std::int64_t const timeoutMs = found->get<std::int64_t>();
        if (timeoutMs < minimum || timeoutMs > maximum)
        {
            return invalid(minimum, maximum);
        }
        options.timeout = std::chrono::milliseconds{ timeoutMs };
    }

    // The capability is fixed by the variant the session holds, so a script can reach exactly the files the agent
    // that runs it was granted, and the None instantiation exposes no `file` table at all.
    options.files.read  = Capability != LuaFileCapability::None;
    options.files.write = Capability == LuaFileCapability::ReadWrite;
    // Copied in, because the worker may outlive the context it was handed.
    options.files.fs = context.fs;

    // RunLuaScript already answers with the tool-shaped object, whose `error` member marks a failed call.
    return RunLuaScript(code, options);
}

constexpr ToolParameter LuaToolParameters[] =
{
    StringToolParameter{ "code", "The Lua 5.5 script to run. It must return its answer with an explicit `return` statement; a returned string, number, boolean or table comes back as JSON." },
};

constexpr ToolParameter LuaToolOptionalParameters[] =
{
    IntegerToolParameter{ { "timeoutMs", "Wall-clock limit in milliseconds (1-60000, default 5000)" }, std::optional<std::int64_t>{ 1 }, std::optional<std::int64_t>{ 60'000 } },
};

constexpr std::string_view LuaToolDescription =
    "Run a Lua 5.5 script in a fresh, sandboxed state per call, so nothing persists between "
    "calls and every call must be self-contained. The globals `base`, `table`, `string`, "
    "`math`, `utf8` and `coroutine` exist, plus a `json` table with `json.encode` and "
    "`json.decode`; `os`, `io`, `require`, `load`, `debug`, `package` and `arg` do not "
    "exist, so a script can never run processes or reach the network, and every input it "
    "needs must be a literal in the code. A `file` table with `file.read`, `file.exists`, "
    "`file.write` and `file.append` is available because this agent holds both read and write "
    "tools. Every path goes through Kern's own filesystem guardrails, "
    "so a path outside the workspace is refused with `nil, message` rather than throwing. "
    "`print(...)` goes to the separate `output` field, while the answer itself must be "
    "`return`ed to arrive in `result`: a table whose keys are exactly the consecutive "
    "integers 1..n comes back as a JSON array, any other table as a JSON object with string "
    "keys, and `json.encode`/`json.decode` round-trip a value exactly. The limits are "
    "20000 characters of script, 2,000,000 Lua instructions, 32 MiB of heap, 8000 "
    "characters of captured output and one fresh state per call; the call also has a "
    "wall-clock limit, 5000 ms unless `timeoutMs` (1..60000) asks for another, after which "
    "it fails as `timeout`. Lua patterns are not a general-purpose regex: there is no "
    "alternation and no lazy quantifier, stacked quantifiers such as a repeated `a*` "
    "backtrack exponentially with no cost guard, so keep patterns short and never build one "
    "from untrusted or generated input. Use it for arithmetic, algorithms and transforming "
    "data. It is not a way to inspect the workspace.";

constexpr std::string_view LuaToolReadOnlyDescription =
    "Run a Lua 5.5 script in a fresh, sandboxed state per call, so nothing persists between "
    "calls and every call must be self-contained. The globals `base`, `table`, `string`, "
    "`math`, `utf8` and `coroutine` exist, plus a `json` table with `json.encode` and "
    "`json.decode`; `os`, `io`, `require`, `load`, `debug`, `package` and `arg` do not "
    "exist, so a script can never run processes or reach the network, and every input it "
    "needs must be a literal in the code. A `file` table with `file.read` and `file.exists` "
    "is available because this agent holds read tools, while `file.write` and `file.append` "
    "do not exist at all because it holds no write tool. Every path goes through Kern's own "
    "filesystem guardrails, so a path outside the workspace is refused with `nil, message` "
    "rather than throwing. "
    "`print(...)` goes to the separate `output` field, while the answer itself must be "
    "`return`ed to arrive in `result`: a table whose keys are exactly the consecutive "
    "integers 1..n comes back as a JSON array, any other table as a JSON object with string "
    "keys, and `json.encode`/`json.decode` round-trip a value exactly. The limits are "
    "20000 characters of script, 2,000,000 Lua instructions, 32 MiB of heap, 8000 "
    "characters of captured output and one fresh state per call; the call also has a "
    "wall-clock limit, 5000 ms unless `timeoutMs` (1..60000) asks for another, after which "
    "it fails as `timeout`. Lua patterns are not a general-purpose regex: there is no "
    "alternation and no lazy quantifier, stacked quantifiers such as a repeated `a*` "
    "backtrack exponentially with no cost guard, so keep patterns short and never build one "
    "from untrusted or generated input. Use it for arithmetic, algorithms and transforming "
    "data. It is not a way to inspect the workspace.";

constexpr std::string_view LuaToolPromptFragment =
    "Lua is for computation: arithmetic, algorithms and transforming data the agent already holds. "
    "`file.read`/`file.exists` and `file.write`/`file.append` are available because this agent already holds both read "
    "and write tools, and every path passes the same guardrails those tools use. There is no way to list a "
    "directory or to search one, so Lua never substitutes for `grep`, `glob`, `git` or `read_file_chunk` when "
    "the question is which files exist or what the workspace contains; a workspace fact must be obtained with "
    "those tools and passed into the script as a literal instead.";

constexpr std::string_view LuaToolReadOnlyPromptFragment =
    "Lua is for computation: arithmetic, algorithms and transforming data the agent already holds. "
    "`file.read`/`file.exists` are available because this agent already holds read tools, while `file.write` and "
    "`file.append` do not exist at all because it holds no write tool, and every path passes the same guardrails "
    "those tools use. There is no way to list a "
    "directory or to search one, so Lua never substitutes for `grep`, `glob`, `git` or `read_file_chunk` when "
    "the question is which files exist or what the workspace contains; a workspace fact must be obtained with "
    "those tools and passed into the script as a literal instead.";

// The variant a session is granted fixes what a script may touch. Both variants carry the same name, so the model
// sees one tool and an existing lookup by name keeps working, while the session's own tool list decides which of the
// two definitions it holds.
constexpr ToolDefinition lua =
{
    .name               = "lua",
    .description        = LuaToolDescription,
    .requiredParameters = LuaToolParameters,
    .optionalParameters = LuaToolOptionalParameters,
    .callTool           = LuaTool<LuaFileCapability::ReadWrite>,
    .promptFragment     = LuaToolPromptFragment,
};

constexpr ToolDefinition luaReadOnly =
{
    .name               = "lua",
    .description        = LuaToolReadOnlyDescription,
    .requiredParameters = LuaToolParameters,
    .optionalParameters = LuaToolOptionalParameters,
    .callTool           = LuaTool<LuaFileCapability::Read>,
    .promptFragment     = LuaToolReadOnlyPromptFragment,
};
