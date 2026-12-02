#pragma once

#include <FileUtilities.h>
#include <RuntimePaths.h>
#include <SubagentSessions.h>
#include <TokenUsage.h>
#include <ToolUtilities.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <expected>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "build.h"

namespace Tools::subagent
{

// Every subagent failure reports the same keys as a run, so the orchestrator never has to special-case an error.
inline json ErrorResult(std::string_view errorCode, std::string_view summary)
{
    return json{
        { "ok"                , false     },
        { "status"            , "error"   },
        { "errorCode"         , errorCode },
        { "stoppedAtTurnLimit", false     },
        { "context_tokens"    , json{ nullptr } },
        { "context_window"    , 0u        },
        { "context_size"      , json{ nullptr } },
        { "turns_used"        , 0u        },
        { "turns_allowed"     , 0u        },
        { "summary"           , summary   },
    };
}

// Reads an optional string argument. A missing or null value means "not given", while an empty one stays present,
// so an empty `sessionId` is a clear "unknown session" error rather than a silent request to start a new subagent.
inline std::optional<std::string> OptionalStringArgument(json const& arguments, std::string_view name)
{
    std::string const key{ name };

    if (!arguments.contains(key) || arguments.at(key).is_null())
    {
        return std::nullopt;
    }

    json const& value = arguments.at(key);
    if (!value.is_string())
    {
        throw ToolArgumentError{ std::format("`{}` must be a string", name) };
    }

    return value.get<std::string>();
}

// The boolean counterpart of OptionalStringArgument, with the same "absent or null means not given" shape.
inline std::optional<bool> OptionalBoolArgument(json const& arguments, std::string_view name)
{
    std::string const key{ name };

    if (!arguments.contains(key) || arguments.at(key).is_null())
    {
        return std::nullopt;
    }

    json const& value = arguments.at(key);
    if (!value.is_boolean())
    {
        throw ToolArgumentError{ std::format("`{}` must be a boolean", name) };
    }

    return value.get<bool>();
}

// The whole definition of a subagent role, which is what a role would be as a `.md` file with frontmatter: every
// field is data, so the role itself supplies no code at all.
struct SubagentSpec
{
    std::string_view                name;                 // The role recorded in the session, and the tool's name.
    std::string_view                description;          // The role-specific opening of the tool description.
    std::string_view                promptFragment;       // Role-specific standing policy about when to use this subagent.
    std::string_view                systemPromptFileName; // The system prompt file under the runtime data directory.
    std::span<ToolDefinition const> tools;                // The tools this role may always use.
    bool                            offersBuildTool{};    // Append `build` when the workspace declares one.
};

// `ToolDefinition` only holds `std::string_view`s, so text assembled at compile time has to live in static storage:
// this is that storage, a fixed-capacity buffer together with how much of it is used.
template <std::size_t Capacity>
struct StaticText
{
    std::array<char, Capacity> characters{};
    std::size_t                length = 0;

    constexpr void Append(std::string_view const text)
    {
        for (char const character : text)
        {
            characters[length] = character;
            ++length;
        }
    }

    constexpr std::string_view View() const
    {
        return { characters.data(), length };
    }
};

// A fresh buffer holding exactly `text`, so that a join can start from a literal instead of from an empty buffer.
template <std::size_t Capacity>
constexpr StaticText<Capacity> TextOf(std::string_view const text)
{
    StaticText<Capacity> result;
    result.Append(text);

    return result;
}

// Joins a paragraph to already assembled text with a blank line in between, and leaves the text alone when the
// paragraph has nothing to say.
template <std::size_t Capacity>
constexpr StaticText<Capacity> JoinParagraphs(StaticText<Capacity> text, std::string_view const paragraph)
{
    if (paragraph.empty())
    {
        return text;
    }

    text.Append("\n\n");
    text.Append(paragraph);

    return text;
}

// The sentence counterpart of JoinParagraphs, for a run of sentences that stays one paragraph.
template <std::size_t Capacity>
constexpr StaticText<Capacity> JoinSentences(StaticText<Capacity> text, std::string_view const sentence)
{
    if (sentence.empty())
    {
        return text;
    }

    text.Append(" ");
    text.Append(sentence);

    return text;
}

// The life-cycle policy every subagent role shares, written once here instead of in each role's header.
inline constexpr std::string_view CommonPromptFragment =
    "A subagent that ran out of turns has not lost its work: hand its `sessionId` back to the same tool with "
    "`turns` to carry on in the same session, which still holds every file it read and every note it took, so "
    "send only what changed since. Restarting a stopped subagent throws that away. Each live subagent session "
    "costs memory that is never freed on its own, so at most 8 may be live: release the ones you have finished "
    "with by passing their `sessionId` together with `release`. `turns` caps how many turns a session may ever be "
    "granted over its whole lifetime and is no prediction of what it will use, so grant what the task needs "
    "rather than the maximum: a session already granted 60 turns in total refuses every further resume with "
    "`turn_cap` and must be replaced by a new one. A `complete` session can be resumed as well, and because it "
    "still holds what it has already read, resuming one is the cheapest way to ask a related follow-up question "
    "about the same files, but `release` is irreversible and acts on complete sessions too, so release only once "
    "no further question is possible. Ask one atomic question per delegation and demand a bounded report of a "
    "line or two, with no restating of the prompt and no recap of earlier findings, because a prompt that merely "
    "says please answer produces long essays that cost context without adding information.";

// The shared tail of every subagent tool description, so that a role never has to restate what a result looks like.
inline constexpr std::string_view ResultContract =
    "When the task is complete, the subagent will report the result. "
    "The result reports `ok`, `sessionId`, `status`, `errorCode`, `stoppedAtTurnLimit`, `turns_used`, "
    "`turns_allowed` and `summary`; when the subagent ran out of turns it still reports what it did, with "
    "`status` \"stopped_at_turn_limit\" and `errorCode` \"too_many_turns\", so delegate only what remains, "
    "and resume that `sessionId` with `turns` instead of starting over.";

// The tool templates below call this, and its body is at the end of the file so that the text and the parameters above read first.
inline json RunSubagent(ToolsRuntimeContext const& context, std::string_view parentSessionId, std::string_view role, std::string_view systemPromptFileName, std::span<ToolDefinition const> tools, json const& arguments);

// The shared body of every subagent tool: the role's own tool list, plus `build` when the workspace declares one.
template <SubagentSpec const& Spec>
inline json ToolFunction(json const& arguments, ToolsRuntimeContext const& context, std::string_view const parentSessionId)
{
    std::vector<ToolDefinition> tools{ Spec.tools.begin(), Spec.tools.end() };

    // `build` is offered only when the owners of the workspace have declared how to build it, and it is diagnostic
    // for a role that cannot edit files.
    if (Spec.offersBuildTool && context.buildCommands.has_value())
    {
        tools.push_back(build);
    }

    return RunSubagent(context, parentSessionId, Spec.name, Spec.systemPromptFileName, tools, arguments);
}

// One subagent tool, assembled entirely out of its role's data: the text is laid out in static storage first, because
// a ToolDefinition may only point at it, and the parameters are the same for every role.
template <SubagentSpec const& Spec>
struct SubagentTool
{
    static constexpr std::size_t PromptFragmentCapacity = CommonPromptFragment.size() + 2 + Spec.promptFragment.size();

    static constexpr StaticText<PromptFragmentCapacity> PromptFragmentText = JoinParagraphs<PromptFragmentCapacity>(
        TextOf<PromptFragmentCapacity>(CommonPromptFragment), Spec.promptFragment);

    static constexpr std::size_t DescriptionCapacity = Spec.description.size() + 1 + ResultContract.size();
    static constexpr StaticText<DescriptionCapacity> DescriptionText = JoinSentences<DescriptionCapacity>(
        TextOf<DescriptionCapacity>(Spec.description), ResultContract);

    static constexpr std::array<ToolParameter, 1> RequiredParameters
    {
        StringToolParameter{ "prompt", "The **user** prompt that you provide to the subagent. This MUST include all necessary instructions and context specific to the task." }
    };

    // The 1/60 bounds and the documented default of 10 mirror SubagentLifetimeMaxTurns and SubagentMaxTurns, which is
    // what the runtime actually enforces and grants.
    static constexpr std::array<ToolParameter, 3> OptionalParameters
    {
        StringToolParameter
        {
            "sessionId",
            "Resume this live subagent session instead of starting a new one: pass the `sessionId` an earlier "
            "subagent result reported. The subagent keeps its whole conversation, so send only the delta, and "
            "`turns` is granted on top of the budget it already has."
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

    // This one aggregate is what used to be duplicated, by hand, in every subagent role's header.
    static constexpr ToolDefinition Definition
    {
        .name               = Spec.name,
        .description        = DescriptionText.View(),
        .requiredParameters = RequiredParameters,
        .optionalParameters = OptionalParameters,
        .callTool           = ToolFunction<Spec>,
        .promptFragment     = PromptFragmentText.View(),
    };
};

// The shared body of every subagent role, which differ only in role, system-prompt file and tool list.
inline json RunSubagent(ToolsRuntimeContext const& context, std::string_view parentSessionId, std::string_view role, std::string_view systemPromptFileName, std::span<ToolDefinition const> tools, json const& arguments)
{
    try
    {
        // `release` and `sessionId` come first because releasing a finished subagent is the only way to stay
        // inside the live-session cap, and it needs no prompt at all.
        bool const                       release   = OptionalBoolArgument(arguments, "release").value_or(false);
        std::optional<std::string> const sessionId = OptionalStringArgument(arguments, "sessionId");

        if (release)
        {
            if (!sessionId)
            {
                return ErrorResult("invalid_argument",
                    "`release` needs the `sessionId` of the subagent session to release");
            }
            if (!context.releaseSubagentSessions)
            {
                return ErrorResult("invalid_argument", "this session cannot release subagent sessions");
            }

            std::size_t const released = context.releaseSubagentSessions(*sessionId);
            if (released == 0)
            {
                return ErrorResult(UnknownSubagentSessionErrorCode,
                    std::format("no live subagent session is named '{}': it never started or it was already released",
                                *sessionId));
            }

            return json{
                { "ok"                , true                     },
                { "sessionId"         , *sessionId               },
                { "status"            , "released"               },
                { "errorCode"         , ""                       },
                { "stoppedAtTurnLimit", false                    },
                { "context_tokens"    , json{ nullptr }          },
                { "context_window"    , 0u                       },
                { "context_size"      , json{ nullptr }          },
                { "turns_used"        , 0u                       },
                { "turns_allowed"     , 0u                       },
                { "summary"           , std::format("released subagent session '{}'; its history is gone and it can never be resumed", *sessionId) },
            };
        }

        std::string prompt = arguments.value("prompt", "");
        if (prompt.empty())
        {
            return ErrorResult("empty_prompt", "prompt must not be empty");
        }

        // The budget is per call and additive on a resume, so a resume that names no count simply gets the
        // default allowance on top of what the session already has.
        unsigned turns = SubagentMaxTurns;
        if (arguments.contains("turns") && !arguments.at("turns").is_null())
        {
            json const& value = arguments.at("turns");
            if (!value.is_number_integer() && !value.is_number_unsigned())
            {
                return ErrorResult("invalid_argument", "`turns` must be an integer");
            }
            std::int64_t const requested = value.get<std::int64_t>();
            if (requested < 1 || requested > static_cast<std::int64_t>(SubagentLifetimeMaxTurns))
            {
                return ErrorResult("invalid_argument",
                    std::format("`turns` must be between 1 and {}, the most one subagent session may spend over its whole lifetime",
                                SubagentLifetimeMaxTurns));
            }
            turns = static_cast<unsigned>(requested);
        }

        std::string systemPrompt = RawReadTextFile(GetRuntimeDataDirectory() / systemPromptFileName);
        systemPrompt += std::format(
            "\nYou have {} turns for this call. If they run out before the task is finished, this session is kept "
            "and can be resumed with more turns instead of being restarted, so everything you already read and "
            "wrote stays available.",
            turns);

        std::expected<SubagentRunResult, SubagentError> const run = context.createNewSession(
            context,
            parentSessionId,
            role,
            systemPrompt,
            tools,
            turns,
            sessionId ? std::optional<std::string_view>{ *sessionId } : std::nullopt,
            prompt);

        if (!run)
        {
            return ErrorResult(run.error().errorCode, run.error().message);
        }

        SubagentRunResult const& result = *run;

        // A wrap-up report, granted once the subagent spent its turn budget, is still an answer, but it is not a
        // finished task, so it must not read as "complete".
        std::string status = "incomplete";
        if (result.ok)
        {
            status = result.stoppedAtTurnLimit ? "stopped_at_turn_limit" : "complete";
        }

        return json{
            { "ok"                , result.ok                 },
            { "sessionId"         , result.sessionId          },
            { "status"            , std::move(status)         },
            { "errorCode"         , result.errorCode          },
            { "stoppedAtTurnLimit", result.stoppedAtTurnLimit },
            { "context_tokens"    , result.conversationTokens.has_value() ? json{ *result.conversationTokens } : json{ nullptr } },
            { "context_window"    , result.contextWindowTokens },
            // `context_size` phrases the same two figures as one readable phrase such as `113,387 of 131,072 tokens (86%)`.
            { "context_size"      , result.conversationTokens.has_value() ? json{ DescribeContextSize(*result.conversationTokens, result.contextWindowTokens) } : json{ nullptr } },
            { "turns_used"        , result.turnsUsed          },
            { "turns_allowed"     , result.turnsAllowed       },
            { "summary"           , result.content            },
        };
    }
    catch (ToolArgumentError const& e)
    {
        return ErrorResult("invalid_argument", e.what());
    }
    catch (std::exception const& e)
    {
        return ErrorResult("exception", e.what());
    }
}

} // namespace Tools::subagent
