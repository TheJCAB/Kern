#pragma once

#include "BuildCommand.h"
#include "FileValidation.h"
#include "JsonUtilities.h"
#include "SubagentSessions.h"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <variant>
#include <vector>



struct ToolParameterBase
{
    std::string_view name;
    std::string_view description;
};

struct StringToolParameter : ToolParameterBase
{
};

struct IntegerToolParameter : ToolParameterBase
{
    std::optional<std::int64_t> minimum{};
    std::optional<std::int64_t> maximum{};
};

struct BoolToolParameter : ToolParameterBase
{
};

struct StringArrayToolParameter : ToolParameterBase
{
};

using ToolParameter = std::variant<StringToolParameter, IntegerToolParameter, BoolToolParameter, StringArrayToolParameter>;

struct ToolDefinition;
struct ToolsRuntimeContext;

// Opens a subagent session, or resumes the live one named by `resumeSessionId`: the very same session, with the
// same conversation history and the same record, granted `maxTurns` more turns on top of the budget it already
// has. `role`, `systemPrompt` and `tools` only reach a session this call starts, because a resumed session keeps
// its own. The context is passed in explicitly so that a factory never has to capture the context that owns it,
// which would leave a dangling reference inside every session.
using CreateNewSessionFunction = std::expected<SubagentRunResult, SubagentError>(
    ToolsRuntimeContext const&      ,
    std::string_view                parentSessionId,
    std::string_view                role,
    std::string_view                systemPrompt,
    std::span<ToolDefinition const> ,
    unsigned                        maxTurns,
    std::optional<std::string_view> resumeSessionId,
    std::string_view                prompt
);

// Releases live subagent sessions and returns how many went away: the one named by `sessionId`, or every live one
// when the id is empty. Each live session holds a conversation that never shrinks, so releasing is the only way
// to give that memory back before the main session ends.
using ReleaseSubagentSessionsFunction = std::size_t(std::string_view sessionId);

// Lists the ids of the subagent sessions that are still live, so that a caller can terminate the ones that are no
// longer referenced.
using LiveSubagentSessionIdsFunction = std::vector<std::string>(std::string_view parentSessionId);

// Erases finished tool calls and the results that answered them from the conversation of the session that owns this
// context, and reports in JSON what went away. An id whose result is not in the conversation yet belongs to the turn in
// flight, and is reported there instead of removed; an id no message asks for is reported as unknown.
using CompactConversationFunction = json(std::span<std::string const> callIds);

// Records what a subagent session spent, so that the session that ran it can report its own figure and its whole
// tree's figure separately. Called once per successful subagent result the tool layer receives.
using RecordSubagentUsageFunction = void(AccumulatedUsage const& usage);

struct ToolsRuntimeContext
{
    std::function<CreateNewSessionFunction>        createNewSession{};
    std::function<ReleaseSubagentSessionsFunction> releaseSubagentSessions{};
    // Lists the ids of the live subagent sessions created by the given parent session, so that a caller can terminate
    // the ones that parent no longer references.
    std::function<LiveSubagentSessionIdsFunction>  liveSubagentSessionIds{};
    // Binds the session to itself, so that a tool can reach the history it is running in without the creator of the
    // context having to wire anything: main and every subagent session bind their own.
    std::function<CompactConversationFunction>     compactConversation{};
    // Binds the session to itself, so that a subagent's spend lands on the session that ran it.
    std::function<RecordSubagentUsageFunction>     recordSubagentUsage{};
    ValidatedFileSystem                            fs{};

    // The build the workspace owners declared, if any. Tools that are only available when a
    // workspace declares a build must test this member before using it.
    std::optional<BuildCommands>                   buildCommands{};

    // Bare directory names that the search tools ignore below their root_dir, never at it.
    std::vector<std::string>                       ignoredDirectories{};

    // The turn of the calling session that the current tool calls belong to, set by the session before it runs a
    // turn's tools. It is what lets a subagent tool refuse two resumes of one subagent session in the same turn.
    unsigned                                       turnEpoch = 0;

    // Where this run writes its session transcripts, so that a tool can search them. Empty means the
    // default log directory beside the executable.
    std::filesystem::path                          sessionDirectory{};
};

// At runtime, running a tool is done by calling a function with this signature.
// - `arguments` is a JSON object sent by the model.
// - `ToolsRuntimeContext` provides data that it can use for its operation.
// - Returns a content string to send back to the model as response.
//   This can either be data for the model
//   or an error message if the parameters are found to be incorrect.
// It may throw an exception if the tool fails even though the call was correctly formed.
using ToolCallable = json(json const& arguments, ToolsRuntimeContext const&, std::string_view const parentSessionId);

// Whether a tool exists in the workspace a session runs in; asked once, when that session builds its definitions.
using ToolAvailability = bool(ToolsRuntimeContext const&);

// A tool argument was present but unusable; tools report this as errorCode "invalid_argument".
struct ToolArgumentError : std::runtime_error
{
    using std::runtime_error::runtime_error;
};

// Reads the optional 'exclude' argument: a JSON array of bare directory names.
// A missing or null argument yields an empty vector. A non-array value, a non-string entry,
// or an entry containing '/' or '\\' or equal to "." or ".." throws ToolArgumentError naming the entry.
std::vector<std::string> ParseExcludeArgument(json const& arguments);

struct ToolDefinition
{
    std::string_view               name;
    std::string_view               description;
    std::span<ToolParameter const> requiredParameters{};
    std::span<ToolParameter const> optionalParameters{};
    ToolCallable&                  callTool;
    // Standing policy about this tool's place in the workflow, appended to the system prompt when the tool
    // is active; call mechanics belong in description instead, and an empty value contributes nothing.
    std::string_view               promptFragment{};
    // Empty means the tool is always available.
    ToolAvailability* isAvailable = {};
};

struct ToolCall
{
    std::string id;
    std::string name;
    json        arguments;

    [[nodiscard]] friend bool operator==(ToolCall const& a, ToolCall const& b)
    {
        if (!a.id.empty() && !b.id.empty())
        {
            return a.id == b.id;
        }
        return a.name == b.name && a.arguments == b.arguments;
    }
};

struct ToolCallDelta
{
    std::size_t index;
    std::string id;
    std::string name;
    std::string arguments;
};

// The tool definitions of a request payload, without the tools this workspace does not have.
json BuildPayloadToolDefinitions(std::span<ToolDefinition const> tools, ToolsRuntimeContext const& context);

// Joins the prompt fragment of every tool that has one, in tool order, so the session prompt can be
// assembled once when the session starts. Returns an empty string when no tool has a fragment.
std::string BuildToolPromptFragments(std::span<ToolDefinition const> tools);

std::vector<ToolCall> ParseToolCalls(json::array_t const& toolCalls);

std::vector<ToolCallDelta> ParseToolCallsDelta(json::array_t const& toolCalls);

std::string CallTool(std::string_view const name, json const& arguments, ToolsRuntimeContext const&, std::string_view const parentSessionId, std::span<ToolDefinition const>);

std::optional<std::string> ParseToolCall(std::string_view text, ToolsRuntimeContext const&, std::string_view const parentSessionId, std::span<ToolDefinition const>);

// Read the error a tool reported, if it reported one: a failed call is a JSON object with an "error" member,
// and every other result is a normal one.
std::optional<std::string> ToolResultError(std::string const& result);

// Return the single user-facing line describing a call and its arguments, without the status column, such as
// "read_file_chunk(end_line=55, path=src/NetworkUtilities.cpp, start_line=14)". Long argument lists are cut
// at `argumentLimit` characters.
std::string DescribeToolCall(std::string_view name, json const& arguments, std::size_t argumentLimit = 100);

// Return the single user-facing line describing what a call produced, without the status column: the value
// itself when it is short, its size when it is not, and the message alone when the call failed.
std::string DescribeToolResult(std::string_view name, std::string const& result, std::size_t previewLimit = 80);