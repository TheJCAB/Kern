#pragma once

#include <JsonUtilities.h>
#include <RunProcess.h>
#include <ToolUtilities.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <format>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

constexpr std::chrono::seconds GitTimeout{ 30 };

constexpr std::int64_t GitLogDefaultCount = 20;
constexpr std::int64_t GitLogMaxCount     = 100;

namespace Tools::git_helpers
{

// The first line of `output` that carries anything, cut to a readable length: git says the most
// useful thing first, and a summary is never allowed to become the whole output.
inline std::string FirstNonEmptyLine(std::string_view const output)
{
    constexpr std::size_t MaxSummaryLength = 200;

    std::size_t begin = 0;
    while (begin <= output.size())
    {
        std::size_t const newline = output.find('\n', begin);
        std::size_t const end     = newline == std::string_view::npos ? output.size() : newline;
        std::string_view  line    = output.substr(begin, end - begin);

        while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t'))
        {
            line.remove_suffix(1);
        }

        std::size_t skip = 0;
        while (skip < line.size() && (line[skip] == ' ' || line[skip] == '\t'))
        {
            ++skip;
        }
        line.remove_prefix(skip);

        if (!line.empty())
        {
            std::string summary{ line.substr(0, MaxSummaryLength) };
            if (line.size() > MaxSummaryLength)
            {
                summary += " ...";
            }
            return summary;
        }

        if (newline == std::string_view::npos)
        {
            break;
        }
        begin = newline + 1;
    }

    return {};
}

// Only a plain 4-to-40 character hexadecimal commit hash is ever accepted, as `log` reports it: a
// branch name or a revision expression such as HEAD~2 could name a ref, and this tool must not.
inline bool IsHexRevision(std::string_view const revision)
{
    if (revision.size() < 4 || revision.size() > 40)
    {
        return false;
    }

    return std::ranges::all_of(revision, [](char const character)
    {
        return (character >= '0' && character <= '9') || (character >= 'a' && character <= 'f') || (character >= 'A' && character <= 'F');
    });
}

} // namespace Tools::git_helpers

inline json GitTool(json const& arguments, ToolsRuntimeContext const& /* context */, std::string_view /* parentSessionId */)
{
    std::string const  command        = GetOrDefault(arguments, "command", std::string{});
    std::int64_t const requestedCount = arguments.value("count", int64_t{ GitLogDefaultCount });
    std::string const  sha            = GetOrDefault(arguments, "sha", std::string{});
    bool const         patch          = arguments.value("patch", false);

    // Every response has the same set of keys, whatever the outcome: a caller that reads
    // the envelope never has to guess whether a missing payload means failure or emptiness.
    json response
    {
        { "ok"       , true    },
        { "status"   , "ok"    },
        { "errorCode", nullptr },
        { "summary"  , ""      },
        { "command"  , command },
        { "count"    , nullptr },
        { "exit_code", 0       },
        { "timed_out", false   },
        { "truncated", false   },
        { "output"   , ""      },
    };

    auto const fail = [&](std::string const& errorCode, std::string const& summary)
    {
        response["ok"]        = false;
        response["status"]    = "error";
        response["errorCode"] = errorCode;
        response["summary"]   = summary;
        response["count"]     = nullptr;
        response["exit_code"] = 0;
        response["timed_out"] = false;
        response["truncated"] = false;
        response["output"]    = "";
    };

    constexpr std::string_view AllowedCommands = "status, log, show, diff";

    if (command.empty())
    {
        fail("invalid_argument", std::format("parameter 'command' is required and must be one of: {}", AllowedCommands));
        return response;
    }

    // Every argv below is built inside this tool and `command` only selects a row: the sole text a
    // caller supplies is `sha`, and it reaches the command line only as the revision operand of
    // `show`, after IsHexRevision has checked it, so it can be neither an option nor a ref expression.
    std::vector<std::string> commandArguments;

    if (command == "status")
    {
        commandArguments = { "status", "--short", "--branch" };
    }
    else if (command == "log")
    {
        std::int64_t const count = std::clamp(requestedCount, std::int64_t{ 1 }, GitLogMaxCount);
        commandArguments = { "log", "--oneline", "--decorate", "-n", std::to_string(count) };
        response["count"] = count;
    }
    else if (command == "show")
    {
        if (!sha.empty() && !Tools::git_helpers::IsHexRevision(sha))
        {
            fail("invalid_argument",
                 std::format("parameter 'sha' is '{}', but only 4 to 40 hexadecimal characters of a commit hash are accepted, as `log` reports them", sha));
            return response;
        }

        std::string const revision = sha.empty() ? std::string{ "HEAD" } : sha;
        commandArguments           = { "show", "--stat", "--summary" };
        if (patch)
        {
            commandArguments.emplace_back("--patch");
            commandArguments.emplace_back("--unified=1");
        }
        commandArguments.emplace_back(revision);
    }
    else if (command == "diff")
    {
        commandArguments = { "diff", "--stat" };
        if (patch)
        {
            commandArguments.emplace_back("--patch");
            commandArguments.emplace_back("--unified=1");
        }
        commandArguments.emplace_back("HEAD");
    }
    else
    {
        fail("unsupported_command",
             std::format("parameter 'command' is '{}', but no such subcommand exists: the only allowed commands are {}",
                         command, AllowedCommands));
        return response;
    }

    try
    {
        // An empty working directory means "inherit the current directory", which is the working
        // directory under examination.
        ProcessResult const result = RunProcess("git", commandArguments, std::filesystem::path{}, GitTimeout);

        response["exit_code"] = result.exitCode;
        response["timed_out"] = result.timedOut;
        response["truncated"] = result.truncated;
        response["output"]    = result.output;

        if (result.exitCode == 0 && !result.timedOut)
        {
            response["summary"] = Tools::git_helpers::FirstNonEmptyLine(result.output);
        }
        else
        {
            response["ok"]        = false;
            response["status"]    = "error";
            response["errorCode"] = result.output.find("not a git repository") != std::string::npos ? "not_a_repository" : "git_failed";

            std::string summary = Tools::git_helpers::FirstNonEmptyLine(result.output);
            if (summary.empty())
            {
                summary = std::format("git exited with code {}", result.exitCode);
            }
            response["summary"] = summary;
        }
    }
    catch (std::exception const& e)
    {
        fail("exception", std::format("could not run git: {}", e.what()));
    }

    return response;
}

constexpr ToolParameter GitToolParameters[] =
{
    StringToolParameter{ "command", "The subcommand to run. One of 'status' (the working tree and the branch), 'log' (the HEAD "
                                    "history, one commit per line, newest first), 'show' (a commit with its file "
                                    "statistics, HEAD unless `sha` names another) and 'diff' (uncommitted changes to "
                                    "tracked files relative to HEAD). There are no other commands, and no command can "
                                    "modify the repository or its index." },
};

constexpr ToolParameter GitToolOptionalParameters[] =
{
    IntegerToolParameter{ { "count", "How many commits `log` reports. Defaults to 20, clamped to 1-100. Ignored by every other command." }, std::optional<std::int64_t>{ 1 }, std::optional<std::int64_t>{ GitLogMaxCount } },
    StringToolParameter{ "sha", "The commit `show` inspects: 4 to 40 hexadecimal characters of a commit hash, as `log` reports it. Defaults to HEAD. Ignored by every other command, and a branch name or a revision expression such as HEAD~2 is rejected." },
    BoolToolParameter{ "patch", "When true, `show` and `diff` also print the changed lines, with one line of context around each change, instead of only file statistics. Defaults to false; the output can still be truncated. Ignored by every other command." },
};

constexpr ToolDefinition git
{
    .name               = "git",
    .description        = "Run one of a small fixed set of read-only git subcommands against the working directory. "
                          "Every argv this tool runs is built inside it and `command` only selects a row, so the "
                          "repository, its index and its HEAD are never modified. The one piece of caller text that "
                          "reaches the command line is `sha`, and only as the revision operand of `show` after "
                          "IsHexRevision accepts it, so it can be neither an option nor a ref expression: `show` takes "
                          "an optional `sha`, a commit hash as `log` reports it, defaulting to HEAD, while a branch name "
                          "or a revision expression such as HEAD~2 is rejected. `show` and `diff` take an optional `patch` "
                          "flag that also prints the changed lines with one line of context instead of only file "
                          "statistics. Besides `summary`, the result reports `exit_code`, `timed_out`, "
                          "`truncated` and `output` exactly as git produced them.",
    .requiredParameters = GitToolParameters,
    .optionalParameters = GitToolOptionalParameters,
    .callTool           = GitTool,
};
