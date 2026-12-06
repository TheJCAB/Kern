#include "Session.h"

#include "Conversation.h"
#include "ErrorRecovery.h"
#include "JsonUtilities.h"
#include "LogFile.h"
#include "Logging.h"
#include "ModelResponse.h"
#include "RuntimePaths.h"
#include "SessionId.h"
#include "StringUtilities.h"
#include "TokenLimitRecovery.h"
#include "ToolUtilities.h"
#include "TurnRecord.h"
#include "TurnLimitRecovery.h"
#include "XmlToolCallParser.h"

#include <algorithm>
#include <filesystem>
#include <format>
#include <memory>
#include <optional>
#include <print>
#include <set>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace
{
    // Appends the calls the model wrote as XML in `text` that `calls` does not already hold: the service reports some
    // tool calls natively and some only in the prose, and one call must never be dispatched twice.
    void AppendUniqueXmlToolCalls(std::vector<ToolCall>& calls, std::string_view text)
    {
        for (ToolCall toolCall : ParseToolCallsXml(text))
        {
            if (std::ranges::find(calls, toolCall) == calls.end())
            {
                calls.push_back(std::move(toolCall));
            }
        }
    }
    // The obsolete id a note call carries, or an empty string when the call is not a note or names none. A note that
    // another call retires leaves the conversation, so every path that appends such a call asks this first.
    std::string ObsoleteNoteId(ToolCall const& call)
    {
        if (call.name != "note" || !call.arguments.is_object())
        {
            return {};
        }

        auto const obsolete = call.arguments.find("obsolete");
        if (obsolete == call.arguments.end() || !obsolete->is_string())
        {
            return {};
        }
        return obsolete->get<std::string>();
    }
}  // namespace

// The extracted normalisation/merge step: it builds no payload, writes no log and executes nothing directly.
SessionDetail::NormalisedResponse SessionDetail::NormaliseResponse(ModelResponse const& response,
                                                                  ToolsRuntimeContext const& toolContext,
                                                                  std::string_view sessionId,
                                                                  std::span<ToolDefinition const> tools)
{
    SessionDetail::NormalisedResponse normalised;
    normalised.reason           = response.reason;
    normalised.toolCalls        = response.toolCalls;
    normalised.assistantContent = response.content;

    // The old textual form: the model wrote one call and its result as prose, so the turn appends both and runs
    // nothing. This is checked before the merge and for every reason, exactly as the loop did.
    if (!response.content.empty())
    {
        if (std::optional<std::string> prose = ParseToolCall(response.content, toolContext, sessionId, tools))
        {
            normalised.proseToolResult = std::move(*prose);
            return normalised;
        }
    }

    if (response.reason != ResponseFinishReason::stop)
    {
        return normalised;
    }

    // An answer that says it stopped can still carry calls the service did not report as calls: merge what the model
    // wrote as XML into the native calls, and only then decide whether the turn has work to dispatch.
    std::size_t const nativeToolCalls = normalised.toolCalls.size();
    AppendUniqueXmlToolCalls(normalised.toolCalls, response.content);
    if (normalised.toolCalls.empty())
    {
        AppendUniqueXmlToolCalls(normalised.toolCalls, response.reasoning);
    }
    if (normalised.toolCalls.size() > nativeToolCalls)
    {
        normalised.reason = ResponseFinishReason::tool_calls;
    }
    return normalised;
}

struct Session::Pimpl
{
    // Builds a prefix for recorder log files.
    static std::string MakeLogPrefix(SessionIdentity const& identity)
    {
        if (identity.parentId.empty())
        {
            return std::format("{}_{}", identity.id, identity.role);
        }
        else
        {
            return std::format("{}_{}_{}", identity.parentId, identity.id, identity.role);
        }
    }

    // Builds the provenance row; credential material is never recorded, so apiKey is not copied.
    static SessionProvenance MakeRecorderProvenance(Config const& config)
    {
        SessionProvenance provenance;
        provenance.modelName   = config.modelName;
        provenance.maxTokens   = config.maxTokens;
        provenance.resumedFrom = config.resumedFrom;
        provenance.endpoint    = config.endpointDescriptor;
        return provenance;
    }

    // Builds the inputs row; the user prompt is left empty because BeginSession fills it in.
    static SessionInputs MakeRecorderInputs(Config const& config, json const& toolDefinitions)
    {
        SessionInputs inputs;
        inputs.systemPrompt    = config.systemPrompt;
        inputs.toolDefinitions = toolDefinitions;
        return inputs;
    }

    // Picks the directory that receives the manifest and the turn file: the configured one, or the workspace sessions
    // directory. It is deliberately not the log directory, because a transcript is the record a session is continued
    // from rather than a diagnostic dump.
    static std::filesystem::path MakeRecorderDirectory(Config const& config)
    {
        return config.sessionDirectory.empty() ? GetDefaultSessionsDirectory() : config.sessionDirectory;
    }

    Pimpl(Config config)
        : m_endpointDescriptor{ config.endpointDescriptor                }
        , m_toolContext       { std::move(config.toolContext)            }
        , m_modelName         { config.modelName                         }
        , m_tools             { config.tools.begin(), config.tools.end() }
        , m_toolDefinitions    { BuildPayloadToolDefinitions(config.tools, m_toolContext) }
        , m_maxTokens         { config.maxTokens                         }
        , m_maxTurns          { config.maxTurns                         }
        , m_contextWindowTokens{ config.contextWindowTokens             }
        , m_id                { config.identity                          }
        // The raw request and response dumps exist only to diagnose a run, so they stay in the log directory and
        // `--session-dir` cannot move them; only the manifest and the turn file follow that option.
        , m_log               { LogFile::Directory(), MakeLogPrefix(config.identity) }
        , m_recorder          { config.identity,
                                MakeRecorderProvenance(config),
                                MakeRecorderInputs(config, m_toolDefinitions),
                                MakeRecorderDirectory(config),
                                config.record                        }
    {

        std::string systemPrompt = std::move(config.systemPrompt);
        if (m_maxTokens != 0)
        {
            // Reasoning and the reply share one output budget, so say so up front and not only after a cut-off.
            systemPrompt += "\n\nYour output budget for each response is " + std::to_string(m_maxTokens)
                          + " tokens, shared between your reasoning and your reply, so a long chain of thought can use all of it"
                            " and leave no room for the tool call or the answer you were thinking about.";
        }
        m_conversationHistory.push_back({ .role = "system", .content = std::move(systemPrompt) });

        // A resumed session continues from the messages its earlier run ended with, in the order the model saw them.
        for (ConversationMessage& message : config.initialHistory)
        {
            m_conversationHistory.push_back(std::move(message));
        }

        std::println("log id: {}", m_log.Id());

        // Each session binds the eraser to itself: a tool only ever receives a copy of the context, and the history it
        // may compact is the one of the session that runs it.
        m_toolContext.compactConversation = [this](std::span<std::string const> callIds) { return CompactCalls(callIds); };
        // A subagent's spend lands on the session that ran it, kept apart from what the session spent itself.
        m_toolContext.recordSubagentUsage = [this](AccumulatedUsage const& usage) { m_descendantsUsage.Merge(usage); };
    }

    // The terminal result of a prompt; the single epilogue turns it into a PromptResult and nothing else does.
    // Continuation is never a value a stage returns: it is the loops' own business.
    struct LoopOutcome
    {
        enum class Kind { answered, failed };
        Kind        kind = Kind::failed;
        bool        ok = false;
        std::string errorCode;
        std::string content;
        bool        stoppedAtTurnLimit = false;
    };

    // What one attempt at a request produced: the normalised answer with the turn it was recorded as, or the
    // diagnostic of the failure that replaced it.
    struct TurnAnswer
    {
        enum class Outcome { answered, failed };
        Outcome                           outcome = Outcome::failed;
        SessionDetail::NormalisedResponse response{};
        Exchange                          exchange{};
        std::string                       error;
        std::unique_ptr<TurnRecord>       turnRecord;
        [[nodiscard]] bool Failed() const { return outcome == Outcome::failed; }
    };

    // What one dispatched turn decided: the conversation continues, or the prompt is over with this result.
    struct TurnDispatch
    {
        enum class Outcome { continueTurn, promptEnded };
        Outcome     outcome = Outcome::continueTurn;
        LoopOutcome result{};
        [[nodiscard]] bool PromptEnded() const { return outcome == Outcome::promptEnded; }
    };

    // The stage that ends a prompt whose turn budget is gone for good.
    [[nodiscard]] LoopOutcome OutOfTurns() const
    {
        return {
            .kind      = LoopOutcome::Kind::failed,
            .errorCode = std::string(TurnLimitErrorCode),
            .content   = std::format("The model spent all {} turns this session is allowed without producing a final answer; everything done so far is in the conversation and can be continued if more turns are granted", m_maxTurns),
        };
    }

    // The value builder that assembles this turn's request; it decides nothing about control flow.
    json BuildTurnPayload(std::string userMessage) const
    {
        // The context note is the lowest precedence of the four, and it costs the same every turn instead of
        // growing with the history, which is why it stays transient rather than entering the conversation.
        if (m_conversationTokens)
        {
            if (!userMessage.empty())
            {
                userMessage += "\n\n";
            }
            userMessage += std::format(
                "[Context] The conversation occupied about {} at the previous request, which is the service's own token count for that request rather than a figure this harness computes, so the request you are reading is somewhat larger by whatever was added since. This note is shown for this request only and is never added to the conversation.",
                DescribeContextSize(*m_conversationTokens, m_contextWindowTokens)
            );
        }

        return BuildChatPayload(m_conversationHistory, userMessage, {
            .modelName       = m_modelName,
            .toolDefinitions = m_toolDefinitions,
            .maxTokens       = m_maxTokens,
        });
    }

    // The nested request/response loop. A failed request and a cut-off response are both answered by sending the same
    // request again with that policy's temporary messages, so this is where both interruptions are handled. Borrows the
    // two policies whose interruptions are answered by another request, and loops until one attempt produces an answer
    // the turn loop can act on, or until a policy has spent its retries.
    [[nodiscard]] TurnAnswer AskModel(StreamedRequest const& streamedRequest, OutputSink const& output, std::string userMessage)
    {
        TokenLimitRecovery tokenLimit;
        ErrorRecovery      errorPolicy;

        while (true)
        {
            m_log.SetSequence(m_currentTurn);

            // Each request attempt owns its own record, so a failed attempt is written as "error" and a later attempt
            // never overwrites what the service said.
            auto turnRecord = std::make_unique<TurnRecord>(m_recorder, m_currentTurn);

            output(std::format("===============================\nTurn {} [{}]\n", m_currentTurn, m_log.Id()));

            // Transient messages for this request only, highest precedence first: the report instruction outranks a
            // failure report, which outranks a cut-off nudge.
            auto& errorMessage = errorPolicy.Message();
            auto& tokenLimitMessage = tokenLimit.Message();

            if (!errorMessage.empty())
            {
                if (!userMessage.empty())
                {
                    userMessage += "\n\n";
                }
                userMessage += errorMessage;
            }

            if (!tokenLimitMessage.empty())
            {
                if (!userMessage.empty())
                {
                    userMessage += "\n\n";
                }
                userMessage += tokenLimitMessage;
            }

            json const payload = BuildTurnPayload(userMessage);
            Log(LogLevel::debug, "m_currentTurn {}: sending {} messages to model '{}' (request saved as log {}_{:03}_request.json)",
                m_currentTurn, m_conversationHistory.size(), m_modelName, m_log.Id(), m_currentTurn);

            ++m_currentTurn;

            // A tool call runs on behalf of this turn, and the subagent tools use the number to refuse two
            // resumes of one subagent session in the same turn.
            m_toolContext.turnEpoch = m_currentTurn;

            Exchange                          exchange;
            SessionDetail::NormalisedResponse normalised;
            try
            {
                exchange   = streamedRequest(m_endpointDescriptor, payload, m_log);
                normalised = SessionDetail::NormaliseResponse(exchange.response, m_toolContext, m_id.id, m_tools);
            }
            catch (std::exception const& error)
            {
                // A failed request is not fatal: report it to the model so that it can try again, and give up only
                // once the consecutive failures have spent every retry.
                output(std::format("agent error: {}\n", error.what()));
                turnRecord->SetFinishReason("error");
                errorPolicy.OnFailure(error.what());
                if (errorPolicy.Exhausted())
                {
                    return { .outcome = TurnAnswer::Outcome::failed, .error = error.what() };
                }
                continue;
            }

            RecordExchange(exchange, *turnRecord);

            if (exchange.response.reason == ResponseFinishReason::length && !tokenLimit.Exhausted())
            {
                // Token cap hit mid-thought: for one request only, show the model its partial output and tell it to act.
                // The replacement response is what ends up in the history.
                tokenLimit.OnCutOff(exchange.response.reasoning, exchange.response.content, m_maxTokens);
                continue;
            }

            return {
                .outcome    = TurnAnswer::Outcome::answered,
                .response   = std::move(normalised),
                .exchange   = std::move(exchange),
                .turnRecord = std::move(turnRecord),
            };
        }
    }

    // Records everything the exchange carries: the answer as the service sent it, what it cost and why it stopped.
    void RecordExchange(Exchange const& exchange, TurnRecord& turnRecord)
    {
        json assembledResponse{
            { "reason"   , to_string(exchange.response.reason) },
            { "reasoning", exchange.response.reasoning         },
            { "content"  , exchange.response.content           },
        };

        json::array_t tool_calls;
        for (auto&& call : exchange.response.toolCalls)
        {
            tool_calls.push_back(json{
                { "id"       , call.id },
                { "name"     , call.name },
                { "arguments", call.arguments },
            });
        }

        assembledResponse["tool_calls"] = std::move(tool_calls);

        m_log.Write("response", assembledResponse.dump(2));

        turnRecord.SetResponseDuration(exchange.duration);
        if (exchange.usage.is_object() && !exchange.usage.empty())
        {
            turnRecord.SetUsage(exchange.usage);
            m_lastUsage = exchange.usage;
            // The session's running total grows by exactly this turn, recorded here because this is the one site that
            // sees a turn's usage once, however the turn later ends.
            m_accumulatedUsage.Add(ParseTokenUsage(exchange.usage));
            // The running estimate: this is the conversation the next request will carry.
            m_conversationTokens = EstimateConversationTokens(ParseTokenUsage(exchange.usage));
        }
        turnRecord.SetFinishReason(to_string(exchange.response.reason));
        turnRecord.SetAssistantText(exchange.response.content);
        turnRecord.SetReasoning(exchange.response.reasoning);
    }

    // The only stage that turns an exhausted request-failure policy into the failure that ends the prompt; the
    // reporting of each failed attempt belongs to the request loop, which sends them.
    [[nodiscard]] LoopOutcome RequestFailedOutcome(TurnAnswer const& answer) const
    {
        return {
            .kind      = LoopOutcome::Kind::failed,
            .errorCode = "request_failed",
            .content   = std::format("The model request failed {} times in a row: {}", ErrorRecovery::MaxRetries, answer.error),
        };
    }

    // The stage that routes an answer by the reason the turn must act on: it either dispatches the turn's work or ends
    // the prompt with the result the dispatch carries.
    [[nodiscard]] TurnDispatch HandleAnswer(OutputSink const& output, TurnRecord& turnRecord, TurnAnswer const& answer)
    {
        SessionDetail::NormalisedResponse const& response = answer.response;

        if (!response.proseToolResult.empty())
        {
            // The old textual form: the model wrote one call and its result as prose, so both go into the history and
            // nothing is executed.
            output(std::format("tool> {} -> {}\n\n", OneLine(response.assistantContent, 20), OneLine(response.proseToolResult, 20)));

            m_conversationHistory.push_back({
                .role    = "assistant",
                .content = response.assistantContent,
            });
            m_conversationHistory.push_back({
                .role    = "user",
                .content = response.proseToolResult,
            });
            return { .outcome = TurnDispatch::Outcome::continueTurn };
        }

        if (response.reason == ResponseFinishReason::stop)
        {
            return HandleStoppedTurn(response);
        }

        if (response.reason == ResponseFinishReason::tool_calls)
        {
            return HandleToolCallTurn(output, turnRecord, answer);
        }

        if (response.reason == ResponseFinishReason::length)
        {
            // The cut-off retries were spent inside the request loop, so there is nothing left to nudge and the prompt
            // gives up on the cut-off it cannot recover from.
            output("Response hit the token limit again without producing a tool call or an answer; giving up\n");
            return {
                .outcome = TurnDispatch::Outcome::promptEnded,
                .result  = {
                    .kind      = LoopOutcome::Kind::failed,
                    .errorCode = "length",
                    .content   = "The model hit the token limit repeatedly without producing a tool call or an answer",
                },
            };
        }

        // Only the two reasons the session has no answer for are left, and neither has a defined behaviour yet.
        output(std::format("TODO: stop reason {}\n", to_string(response.reason)));
        throw std::runtime_error(std::string("TODO: stop reason ") + to_string(response.reason));
    }

    // The stage that ends the prompt with the answer the model wrote.
    [[nodiscard]] TurnDispatch HandleStoppedTurn(SessionDetail::NormalisedResponse const& response)
    {
        m_conversationHistory.push_back({
            .role      = "assistant",
            .content   = response.assistantContent,
        });
        return {
            .outcome = TurnDispatch::Outcome::promptEnded,
            .result  = {
                .kind               = LoopOutcome::Kind::answered,
                .ok                 = true,
                .content            = response.assistantContent,
                .stoppedAtTurnLimit = m_maxTurns != 0 && m_currentTurn >= m_maxTurns,
            },
        };
    }

    // Erases whole pairs only: an assistant tool call and the result that answered it leave the conversation together.
    json CompactCalls(std::span<std::string const> callIds);

    // The stage that runs the calls the turn asked for and hands their results back to the model.
    [[nodiscard]] TurnDispatch HandleToolCallTurn(OutputSink const& output, TurnRecord& turnRecord, TurnAnswer const& answer)
    {
        SessionDetail::NormalisedResponse const& response = answer.response;

        if (response.toolCalls.empty())
        {
            if (response.assistantContent.empty())
            {
                output("The model said it was calling tools, but we didn't find any tool to call\n");
                throw std::runtime_error("The model said it was calling tools, but we didn't find any tool to call");
            }

            // Figure it's really a stop...?
            m_conversationHistory.push_back({
                .role      = "assistant",
                .content   = response.assistantContent,
            });
            return {
                .outcome = TurnDispatch::Outcome::promptEnded,
                .result  = {
                    .kind               = LoopOutcome::Kind::answered,
                    .ok                 = true,
                    .content            = response.assistantContent,
                    .stoppedAtTurnLimit = m_maxTurns != 0 && m_currentTurn >= m_maxTurns,
                },
            };
        }

        // The service supplies an id only for a call it reports natively; a call parsed out of XML or prose has none. An
        // id-less call cannot be answered by an OpenAI-style endpoint, which rejects a tool result without a
        // tool_call_id, and compact can never match it either, so one is minted here, before both the assistant message
        // that asks for the call and the result that answers it are stored. Minting it earlier would defeat the dedup
        // that collapses a native call and the same call written again as XML, which only matches while both ids are empty.
        std::vector<ToolCall> toolCalls{ response.toolCalls.begin(), response.toolCalls.end() };
        for (ToolCall& toolCall : toolCalls)
        {
            if (toolCall.id.empty())
            {
                toolCall.id = std::format("call_{}", GenerateId());
            }
        }
        // The assistant turn that asked for these calls belongs in the history too: without it the tool results
        // answer calls the model cannot see, and an OpenAI-style endpoint rejects such orphan tool messages.
        m_conversationHistory.push_back(MakeAssistantToolCallsMessage(response.assistantContent, toolCalls));
        for (ToolCall const& toolCall : toolCalls)
        {
            output(std::format("\n  call   {}\n", DescribeToolCall(toolCall.name, toolCall.arguments)));
            turnRecord.AddToolCall(json{ { "id", toolCall.id }, { "name", toolCall.name }, { "arguments", toolCall.arguments } });
            std::string toolResult;
            try
            {
                toolResult = CallTool(toolCall.name, toolCall.arguments, m_toolContext, m_id.id, m_tools);
            }
            catch (std::exception const& error)
            {
                // A call that cannot run becomes an error result in the conversation: it must never reach the
                // request-failure path, which would report the failure instead of letting the model react to it.
                toolResult = json{ { "error", error.what() } }.dump();
            }
            turnRecord.AddToolResult(toolCall.name, toolResult);
            bool const callFailed = ToolResultError(toolResult).has_value();
            output(std::format("  {} {}\n", callFailed ? "error " : "ok    ", DescribeToolResult(toolCall.name, toolResult)));
            m_conversationHistory.push_back(MakeToolResultMessage(toolCall.id, toolResult));

            // A note call that retires an earlier note removes that note now, after its own result is in the
            // conversation, so the stale note is gone before the next request is built. The rule needs no record: a
            // replay derives the same removal from this very call.
            if (std::string const obsolete = ObsoleteNoteId(toolCall); !obsolete.empty())
            {
                RetireNote(m_conversationHistory, obsolete);
            }
        }
        return { .outcome = TurnDispatch::Outcome::continueTurn };
    }

    // The nested loop that spends the report turns: the couple of temporary turns granted after the budget ran out,
    // which encourage the model to wrap things up. It owns that interruption, so no flag has to carry it.
    [[nodiscard]] LoopOutcome RunWrapUpTurn(StreamedRequest const& streamedRequest, OutputSink const& output)
    {
        TurnLimitRecovery turnLimit;
        turnLimit.OfferWrapUp(m_currentTurn, m_maxTurns);

        TurnAnswer const answer = AskModel(streamedRequest, output, turnLimit.Message());
        if (answer.Failed())
        {
            return RequestFailedOutcome(answer);
        }

        SessionDetail::NormalisedResponse const& response = answer.response;

        if (!response.proseToolResult.empty())
        {
            // The old textual form, exactly as the main loop handles it: both messages go into the history and
            // nothing is executed.
            output(std::format("tool> {} -> {}\n\n", OneLine(response.assistantContent, 20), OneLine(response.proseToolResult, 20)));

            m_conversationHistory.push_back({
                .role    = "assistant",
                .content = response.assistantContent,
            });
            m_conversationHistory.push_back({
                .role    = "user",
                .content = response.proseToolResult,
            });
        }
        else
        {
            switch (response.reason)
            {
                case ResponseFinishReason::stop:
                    m_conversationHistory.push_back({
                        .role    = "assistant",
                        .content = response.assistantContent,
                    });
                    return {
                        .kind               = LoopOutcome::Kind::answered,
                        .ok                 = true,
                        .content            = response.assistantContent,
                        .stoppedAtTurnLimit = true,
                    };
                case ResponseFinishReason::tool_calls:
                    // The report turn went to a tool call, so there will be no report. The tool is not
                    // executed: the model was told in the instruction that it would not be.
                    output("The model spent its final report turn on a tool call instead of writing a report\n");
                    break;
                case ResponseFinishReason::length:
                    output("Response hit the token limit again without producing a tool call or an answer; giving up\n");
                    return {
                        .kind      = LoopOutcome::Kind::failed,
                        .errorCode = "length",
                        .content   = "The model hit the token limit repeatedly without producing a tool call or an answer",
                    };
                case ResponseFinishReason::notFinished:
                case ResponseFinishReason::content_filter:
                    output(std::format("TODO: stop reason {}\n", to_string(response.reason)));
                    throw std::runtime_error(std::string("TODO: stop reason ") + to_string(response.reason));
            }
        }

        return OutOfTurns();
    }

    // The main turn loop: it owns the budget interruption and leaves the two request-level ones to the request loop.
    [[nodiscard]] LoopOutcome RunTurnLoop(StreamedRequest const& streamedRequest, OutputSink const& output)
    {
        while (true)
        {
            // First decide whether we ran out of the budgeted turns.
            if (m_maxTurns != 0 && m_currentTurn >= m_maxTurns)
            {
                // We ran out of turn budget. We run an extra turn so the model can complete the session's answer.
                // Once one has been offered and spent, the session is out of turns.
                return RunWrapUpTurn(streamedRequest, output);
            }

            TurnAnswer const answer = AskModel(streamedRequest, output, "");
            if (answer.Failed())
            {
                return RequestFailedOutcome(answer);
            }

            TurnDispatch const dispatch = HandleAnswer(output, *answer.turnRecord, answer);
            if (dispatch.PromptEnded())
            {
                return dispatch.result;
            }
        }
    }

    // The one epilogue of the loop: every outcome becomes a PromptResult here and nowhere else.
    [[nodiscard]] PromptResult MakePromptResult(LoopOutcome const& outcome) const
    {
        return {
            .ok                 = outcome.ok,
            .errorCode          = outcome.errorCode,
            .content            = outcome.content,
            .turnsUsed          = m_currentTurn,
            .stoppedAtTurnLimit = outcome.stoppedAtTurnLimit,
        };
    }

    PromptResult RunPrompt(std::string_view prompt, std::span<PromptFile const> promptFiles, StreamedRequest const& streamedRequest, OutputSink const& output)
    {
        if (prompt.empty())
        {
            return { .ok = false, .errorCode = "empty_prompt", .content = {}, .turnsUsed = 0 };
        }

        output(std::format("===============================\n[{}]\nPrompt: {}\n", m_log.Id(), prompt));
        for (PromptFile const& promptFile : promptFiles)
        {
            output(std::format("Prompt file: {}\n", promptFile.filename));
        }

        m_conversationHistory.push_back(MakePromptMessage(prompt, promptFiles));

        return MakePromptResult(RunTurnLoop(streamedRequest, output));
    }

    // Writes the session manifest before the first request and rewrites it with the outcome afterwards; a throw
    // leaves the manifest marked incomplete, which the harness refuses.
    PromptResult Prompt(std::string_view prompt, std::span<PromptFile const> promptFiles, StreamedRequest const& streamedRequest, OutputSink const& output)
    {
        // A prompt that reports no usage must not inherit the previous prompt's numbers.
        m_lastUsage = json::object();

        json const promptFilesJson = BuildPromptFilesJson(promptFiles);
        m_recorder.BeginSession(m_maxTurns, prompt, promptFilesJson);
        m_recorder.RecordUserMessage(prompt, promptFilesJson);

        PromptResult result{};
        try
        {
            result = RunPrompt(prompt, promptFiles, streamedRequest, output);
        }
        catch (std::exception const& error)
        {
            m_recorder.EndSession(json{
                { "ok"       , false          },
                { "errorCode", "exception"    },
                { "content"  , error.what()   },
                { "turnsUsed", 0u             },
            });
            throw;
        }

        // Every return path of the loop carries the usage, so the caller never has to know which one it was.
        result.usage = ParseTokenUsage(m_lastUsage);
        // The caller gets the size and the window together instead of having to know where the figures live.
        result.conversationTokens = EstimateConversationTokens(result.usage);
        result.contextWindowTokens = m_contextWindowTokens;
        // The session's running total, not this prompt's: the caller reads one figure for the whole session.
        result.accumulatedUsage = m_accumulatedUsage;
        // What this session's subagents spent, so the caller can report the tree separately from the session.
        result.descendantsUsage = m_descendantsUsage;

        m_recorder.EndSession(static_cast<json>(result));
        return result;
    }

    // Grants extra turns on top of the configured budget: the way a REPL user resumes a session that ran out of
    // turns. A session configured with no turn limit has nothing to grant, and 0 extra turns grants nothing.
    void GrantTurns(unsigned extraTurns)
    {
        if (m_maxTurns == 0 || extraTurns == 0)
        {
            return;
        }

        m_maxTurns += extraTurns;
        std::println("[{}] granted {} more turns; budget is now {} turns and {} have been spent", m_log.Id(), extraTurns, m_maxTurns, m_currentTurn);
    }

    Endpoint                         m_endpointDescriptor;
    ToolsRuntimeContext              m_toolContext;
    std::string                      m_modelName;
    std::vector<ToolDefinition>      m_tools;
    // Built once here, so that every request of this session carries the same tool definitions.
    json                             m_toolDefinitions;
    unsigned                         m_maxTokens = 0;
    unsigned                         m_maxTurns = 0;
    unsigned                         m_currentTurn = 0;
    // The window the conversation is measured against; 0 when the service declared none, so no capacity is known.
    std::int64_t                     m_contextWindowTokens = 0;
    // The size the conversation has reached, deliberately not reset when a new prompt starts because it describes the
    // conversation that is still growing.
    std::optional<std::int64_t>      m_conversationTokens;
    // The usage object the service reported for the most recent turn, kept so that a prompt's result can describe it;
    // empty when the service reported none, and reset at the start of every prompt.
    json                             m_lastUsage = json::object();
    // Everything the session has spent, summed over every turn of every prompt and never reset, because the figure
    // describes the whole session rather than the prompt that happens to be running.
    AccumulatedUsage                 m_accumulatedUsage{};
    // What this session's subagents spent, folded in as their results came back, never mixed with the session's own.
    AccumulatedUsage                 m_descendantsUsage{};

    std::vector<ConversationMessage> m_conversationHistory;
    SessionIdentity                  m_id;
    LogFile                          m_log;
    // Writes <id>_session.json beside the per-turn log files; best effort, never throws.
    SessionRecorder                  m_recorder;
};

json Session::Pimpl::CompactCalls(std::span<std::string const> callIds)
{
    // Measured before anything is removed, so the ratio comes from the conversation the figures describe.
    std::size_t conversationChars = 0;
    for (ConversationMessage const& message : m_conversationHistory)
    {
        conversationChars += message.content.size();
        for (json const& toolCall : message.toolCalls)
        {
            conversationChars += toolCall.dump().size();
        }
    }
    std::optional<double> const charsPerToken = CharsPerToken(m_conversationTokens, conversationChars);

    std::set<std::string> const requested{ callIds.begin(), callIds.end() };

    // Which ids some assistant message asks for, and which of them a tool message already answers.
    std::set<std::string> asked;
    std::set<std::string> answered;
    for (ConversationMessage const& message : m_conversationHistory)
    {
        if (!message.toolCallId.empty())
        {
            answered.insert(message.toolCallId);
        }
        for (json const& toolCall : message.toolCalls)
        {
            if (toolCall.is_object())
            {
                asked.insert(toolCall.value("id", std::string{}));
            }
        }
    }

    std::set<std::string> removable;
    json                  inFlight = json::array();
    json                  unknown  = json::array();
    for (std::string const& id : requested)
    {
        if (id.empty() || !asked.contains(id))
        {
            unknown.push_back(id);
        }
        else if (!answered.contains(id))
        {
            // The call belongs to this very turn: its result is appended after the tool returns, so removing it now
            // would leave a request with no answer or an answer with no request.
            inFlight.push_back(id);
        }
        else
        {
            removable.insert(id);
        }
    }

    std::size_t removedCalls   = 0;
    std::size_t removedResults = 0;
    std::size_t removedChars   = 0;

    if (!removable.empty())
    {
        std::erase_if(m_conversationHistory,
                      [&](ConversationMessage const& message)
                      {
                          if (message.toolCallId.empty() || !removable.contains(message.toolCallId))
                          {
                              return false;
                          }
                          removedChars += message.content.size();
                          ++removedResults;
                          return true;
                      });

        std::size_t index = 0;
        while (index < m_conversationHistory.size())
        {
            ConversationMessage& message  = m_conversationHistory[index];
            bool const           hadCalls = !message.toolCalls.empty();

            json::array_t kept;
            for (json const& toolCall : message.toolCalls)
            {
                if (toolCall.is_object() && removable.contains(toolCall.value("id", std::string{})))
                {
                    removedChars += toolCall.dump().size();
                    ++removedCalls;
                    continue;
                }
                kept.push_back(toolCall);
            }
            message.toolCalls = std::move(kept);

            // An assistant message that asked only for removed calls and said nothing of its own is an empty husk now.
            if (hadCalls && message.toolCalls.empty() && message.content.empty())
            {
                m_conversationHistory.erase(m_conversationHistory.begin() + static_cast<std::ptrdiff_t>(index));
                continue;
            }
            ++index;
        }
    }

    // A request that erased nothing must not look like success: report it as an error, and carry the same diagnostics so
    // the caller can see whether an id was never asked for or belongs to the turn in flight.
    if (removedCalls == 0 && removedResults == 0)
    {
        return { { "error", "nothing was removed: no requested callId names a finished call whose result is in the conversation" },
                 { "errorCode", "nothing_removed" },
                 { "ok", false },
                 { "removedCalls", removedCalls },
                 { "removedResults", removedResults },
                 { "removedChars", removedChars },
                 { "removedEstimatedTokens", EstimateTokensFromChars(removedChars, charsPerToken) },
                 { "estimatedCharsPerToken", charsPerToken.value_or(DefaultCharsPerToken) },
                 { "remainingMessages", m_conversationHistory.size() },
                 { "inFlight", inFlight },
                 { "unknown", unknown } };
    }

    // The turn file still holds every call this conversation just dropped, so without a record of the compaction a resume
    // would replay the removed material straight back into the conversation. The line is appended here, after the history
    // has been rewritten and before the release below, so a crash between the two cannot claim a compaction that never
    // took effect.
    json::array_t removedCallIds;
    for (std::string const& id : removable)
    {
        removedCallIds.push_back(id);
    }
    m_recorder.RecordCompaction(removedCallIds);
    // Compaction erases the very tool result that held a subagent session's id, and a live session is never freed on its
    // own: each one keeps a conversation that never shrinks for the rest of the run. Compaction is the moment the handle
    // disappears, so it is the place to reclaim the sessions this history no longer names. The live-session registry is
    // shared while each session's history is private, so an unfiltered sweep from inside a subagent would see its
    // sibling sessions as unreferenced and terminate them: a session reclaims only the ones it created itself. A noted
    // session id keeps its session alive, because a note is searched here too, and its text lives in a tool call's
    // arguments rather than in the message content.
    std::vector<std::string> releasedSessions;
    if (m_toolContext.releaseSubagentSessions && m_toolContext.liveSubagentSessionIds)
    {
        std::string reachable;
        for (ConversationMessage const& message : m_conversationHistory)
        {
            reachable += message.content;
            reachable += '\n';
            for (json const& toolCall : message.toolCalls)
            {
                reachable += toolCall.dump();
                reachable += '\n';
            }
        }

        std::vector<std::string> const liveSessions = m_toolContext.liveSubagentSessionIds(m_id.id);
        for (std::string const& sessionId : liveSessions)
        {
            if (sessionId == m_id.id || reachable.contains(sessionId))
            {
                continue;
            }
            m_toolContext.releaseSubagentSessions(sessionId);
            releasedSessions.push_back(sessionId);
        }
    }

    return { { "ok", true },
             { "removedCalls", removedCalls },
             { "removedResults", removedResults },
             { "removedChars", removedChars },
             { "removedEstimatedTokens", EstimateTokensFromChars(removedChars, charsPerToken) },
             { "estimatedCharsPerToken", charsPerToken.value_or(DefaultCharsPerToken) },
             { "releasedSessions", releasedSessions },
             { "remainingMessages", m_conversationHistory.size() },
             { "inFlight", inFlight },
             { "unknown", unknown } };
}

Session::PromptResult::operator nlohmann::json() const
{
    return {
        { "ok"                , ok                 },
        { "errorCode"         , errorCode          },
        { "content"           , content            },
        { "turnsUsed"         , turnsUsed          },
        { "stoppedAtTurnLimit", stoppedAtTurnLimit },
        { "usage"             , usage.ToJson()      },
        { "conversationTokens", conversationTokens.has_value() ? json{ *conversationTokens } : json{ nullptr } },
        { "contextWindowTokens", contextWindowTokens }
    };
}

Session::Session(Config config) : m_pimpl{ std::make_unique<Pimpl>(std::move(config)) } {}

Session::~Session() = default;

Session::Session(Session&&) = default;

Session& Session::operator=(Session&&) = default;

Session::PromptResult Session::Prompt(std::string_view prompt, std::span<PromptFile const> promptFiles, StreamedRequest const& streamedRequest, OutputSink const& output)
{
    return m_pimpl->Prompt(prompt, promptFiles, streamedRequest, output);
}

void Session::GrantTurns(unsigned extraTurns) { m_pimpl->GrantTurns(extraTurns); }

std::string const& Session::Id() const { return m_pimpl->m_id.id; }

AccumulatedUsage const& Session::GetAccumulatedUsage() const noexcept { return m_pimpl->m_accumulatedUsage; }
