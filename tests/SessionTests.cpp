#include "Session.h"

#include "TestUtilities.h"

#include "Conversation.h"
#include "JsonUtilities.h"
#include "ErrorRecovery.h"
#include "ModelResponse.h"
#include "TokenLimitRecovery.h"
#include "ToolUtilities.h"
#include "TurnLimitRecovery.h"
#include "TurnLimitRecovery.h"
#include "XmlToolCallParser.h"
#include "Tools/compact.h"
#include "Tools/note.h"

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <optional>
#include <print>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace
{

// A session over a temporary directory, which the caller keeps alive for its whole scope.
struct TestSession
{
    std::filesystem::path directory;
    Session               session;
};

// The one place the test decides which transport and which output a session uses: a canned exchange and a buffer.
TestSession MakeTestSession(std::filesystem::path directory,
                            std::span<ToolDefinition const> tools = {},
                            unsigned maxTurns = 0,
                            std::vector<ConversationMessage> initialHistory = {})
{
    return TestSession{
        .directory = directory,
        .session = Session{Session::Config{
            .endpointDescriptor = Endpoint{ .host = "example.invalid", .port = 443, .path = "/v1/chat/completions", .secure = true },
            .toolContext        = ToolsRuntimeContext{},
            .systemPrompt       = "system",
            .modelName          = "test-model",
            .tools              = tools,          // an empty tool list makes every name unknown
            .maxTokens          = 0,
            .maxTurns           = maxTurns,
            .identity           = SessionIdentity{ .id = "test", .role = "main" },
            .sessionDirectory   = directory,
            .record             = true,
            .initialHistory     = std::move(initialHistory),
        }},
    };
}

// One scripted step of a transport: the answer to return with the usage it reported, or the failure to throw instead.
struct Step
{
    std::optional<ModelResponse> answer;
    std::string                  failure;
    json                         usage = json::object();
};

// Consumes the steps the test scripted, in order, and remembers every payload it was handed.
struct ScriptedTransport
{
    std::vector<Step> steps;
    std::vector<json> sentPayloads;
    std::size_t       next = 0;

    // Scripts a successful exchange, with the usage the service reported for it.
    void Answer(ModelResponse answer, json usage = json::object())
    {
        steps.push_back(Step{ .answer = std::move(answer), .usage = std::move(usage) });
    }

    // Scripts a request that fails outright, which the transport reports by throwing.
    void Failure(std::string message)
    {
        steps.push_back(Step{ .failure = std::move(message) });
    }

    StreamedRequest Make()
    {
        return [this](Endpoint const&, json const& payload, LogFile&) -> Exchange
        {
            sentPayloads.push_back(payload);
            Expect(next < steps.size(), "the scripted transport ran out of responses");
            Step step = std::move(steps[next++]);
            if (!step.answer.has_value())
            {
                throw std::runtime_error(step.failure.empty() ? "a scripted step carries either an answer or a failure" : step.failure);
            }
            return Exchange{
                .response = std::move(*step.answer),
                .usage    = std::move(step.usage),
                .duration = {},
            };
        };
    }
};

// The two tools the compaction test drives: one whose result is meant to be forgotten, and the eraser itself.
constexpr ToolDefinition CompactionTools[] =
{
    note,
    compact,
};

// Whether a request payload carries the result that answered the tool call with this id.
bool HasToolResultFor(json const& payload, std::string_view const callId)
{
    for (json const& message : payload.at("messages"))
    {
        if (message.contains("tool_call_id") && message.at("tool_call_id").get<std::string>() == callId)
        {
            return true;
        }
    }
    return false;
}

// Whether any tool message of a request payload still carries this text.
bool HasToolContent(json const& payload, std::string_view const text)
{
    for (json const& message : payload.at("messages"))
    {
        if (message.at("role").get<std::string>() != "tool")
        {
            continue;
        }
        if (message.at("content").get<std::string>().find(text) != std::string::npos)
        {
            return true;
        }
    }
    return false;
}

// The JSON a tool result carries beneath the [tool_call_id: ...] header line that names the call it answers.
json ToolResultJsonFor(json const& payload, std::string_view const callId)
{
    for (json const& message : payload.at("messages"))
    {
        if (message.at("role").get<std::string>() != "tool" || message.value("tool_call_id", std::string{}) != callId)
        {
            continue;
        }

        std::string const content = message.at("content").get<std::string>();
        std::size_t const header  = content.find('\n');
        if (header == std::string::npos)
        {
            return json::object();
        }
        return json::parse(content.substr(header + 1));
    }
    return json::object();
}

void TestSingleTurnAppendsUserThenAssistant()
{
    std::println("Test a single-turn prompt appends the user message and then the assistant message");

    ScriptedTransport transport;
    transport.Answer(ModelResponse{ .reason = ResponseFinishReason::stop, .content = "hello" });
    transport.Answer(ModelResponse{ .reason = ResponseFinishReason::stop, .content = "world" });

    std::string          transcript;
    StreamedRequest const streamedRequest = transport.Make();
    OutputSink const      output          = [&transcript](std::string_view text) { transcript += text; };

    TestSession testSession = MakeTestSession(CreateTempDirectory("kern_session_"));

    Session::PromptResult const first = testSession.session.Prompt("hi", {}, streamedRequest, output);
    Expect(first.ok                                                 , "the first prompt succeeded");
    ExpectEqual(first.errorCode, std::string{}                      , "the first prompt reports no error code");
    ExpectEqual(first.turnsUsed, 1u                                 , "the first prompt used one turn");
    ExpectEqual(transport.sentPayloads.size(), std::size_t{ 1 }     , "exactly one request was sent");
    Expect(!transcript.empty()                                      , "the turn's prose went to the output sink");

    Session::PromptResult const second = testSession.session.Prompt("again", {}, streamedRequest, output);
    Expect(second.ok                                                                          , "the second prompt succeeded");
    ExpectEqual(transport.sentPayloads.size(), std::size_t{ 2 }                               , "exactly two requests were sent");

    json const& messages = transport.sentPayloads.at(1).at("messages");
    ExpectEqual(messages.size(), std::size_t{ 4 }                                             , "the second request carries four messages");
    ExpectEqual(messages.at(0).at("role").get<std::string>(), std::string("system")           , "the first message is the system prompt");
    ExpectEqual(messages.at(1).at("role").get<std::string>(), std::string("user")             , "the second message is the user prompt");
    Expect(messages.at(1).at("content").get<std::string>().find("hi") != std::string::npos    , "the user message carries the first prompt");
    ExpectEqual(messages.at(2).at("role").get<std::string>(), std::string("assistant")        , "the third message is the answer");
    ExpectEqual(messages.at(2).at("content").get<std::string>(), std::string("hello")         , "the assistant message is the answer text");
    ExpectEqual(messages.at(3).at("role").get<std::string>(), std::string("user")             , "the fourth message is the second prompt");
    Expect(messages.at(3).at("content").get<std::string>().find("again") != std::string::npos , "the fourth message carries the second prompt");

    Expect(std::filesystem::exists(testSession.directory / "test_session.json")               , "the transcript manifest was written under the configured directory");
}

// A seeded session opens its first request with the system message, then the messages it was seeded with, then the prompt;
// the default (empty) history keeps the plain system-then-prompt opening.
void TestInitialHistoryIsSentAheadOfTheFirstPrompt()
{
    std::println("Test a session's initial history reaches the first request ahead of the new prompt");

    // Part 1: a seeded history is carried into the very first request, in order.
    {
        ScriptedTransport transport;
        transport.Answer(ModelResponse{ .reason = ResponseFinishReason::stop, .content = "the answer" });

        std::string           transcript;
        StreamedRequest const streamedRequest = transport.Make();
        OutputSink const      output          = [&transcript](std::string_view text) { transcript += text; };

        std::vector<ConversationMessage> initialHistory{
            ConversationMessage{ .role = "user", .content = "earlier question" },
            ConversationMessage{ .role = "assistant", .content = "earlier answer" },
        };

        TestSession testSession = MakeTestSession(CreateTempDirectory("kern_session_"), {}, 0, std::move(initialHistory));

        Session::PromptResult const result = testSession.session.Prompt("hi", {}, streamedRequest, output);
        Expect(result.ok                                                                              , "the prompt succeeded");
        ExpectEqual(transport.sentPayloads.size(), std::size_t{ 1 }                                   , "exactly one request was sent");

        json const& messages = transport.sentPayloads.at(0).at("messages");
        ExpectEqual(messages.size(), std::size_t{ 4 }                                                 , "the first request carries the system message, both seeded messages and the prompt");
        ExpectEqual(messages.at(0).at("role").get<std::string>(), std::string("system")               , "the first message is the system prompt");
        ExpectEqual(messages.at(1).at("role").get<std::string>(), std::string("user")                 , "the second message is the seeded user message");
        ExpectEqual(messages.at(1).at("content").get<std::string>(), std::string("earlier question")  , "the seeded user message keeps its content");
        ExpectEqual(messages.at(2).at("role").get<std::string>(), std::string("assistant")            , "the third message is the seeded assistant message");
        ExpectEqual(messages.at(2).at("content").get<std::string>(), std::string("earlier answer")    , "the seeded assistant message keeps its content");
        ExpectEqual(messages.at(3).at("role").get<std::string>(), std::string("user")                 , "the fourth message is the new prompt");
        Expect(messages.at(3).at("content").get<std::string>().find("hi") != std::string::npos        , "the fourth message carries the new prompt");
    }

    // Part 2: with no seeded history the first request is only the system message followed by the prompt.
    {
        ScriptedTransport transport;
        transport.Answer(ModelResponse{ .reason = ResponseFinishReason::stop, .content = "the answer" });

        std::string           transcript;
        StreamedRequest const streamedRequest = transport.Make();
        OutputSink const      output          = [&transcript](std::string_view text) { transcript += text; };

        TestSession testSession = MakeTestSession(CreateTempDirectory("kern_session_"));

        Session::PromptResult const result = testSession.session.Prompt("hi", {}, streamedRequest, output);
        Expect(result.ok                                                                              , "the prompt succeeded");
        ExpectEqual(transport.sentPayloads.size(), std::size_t{ 1 }                                   , "exactly one request was sent");

        json const& messages = transport.sentPayloads.at(0).at("messages");
        ExpectEqual(messages.size(), std::size_t{ 2 }                                                 , "an empty history leaves only the system message and the prompt");
        ExpectEqual(messages.at(0).at("role").get<std::string>(), std::string("system")               , "the first message is the system prompt");
        ExpectEqual(messages.at(1).at("role").get<std::string>(), std::string("user")                 , "the second message is the new prompt");
        Expect(messages.at(1).at("content").get<std::string>().find("hi") != std::string::npos        , "the second message carries the new prompt");
    }
}


void TestTwoToolCallsNormalise()
{
    std::println("Test two native tool calls normalise to two calls");
    ModelResponse const input{
        .reason = ResponseFinishReason::tool_calls,
        .toolCalls = {
            ToolCall{ .id = "call-a", .name = "read_file_chunk", .arguments = json{ { "path", "src/x.cpp" } } },
            ToolCall{ .id = "call-b", .name = "note", .arguments = json{ { "text", "remember" } } },
        },
    };

    SessionDetail::NormalisedResponse const normalised = SessionDetail::NormaliseResponse(input, {}, "test", {});
    ExpectEqual(normalised.toolCalls.size(), std::size_t{ 2 }                   , "both calls survive normalisation");
    ExpectEqual(normalised.toolCalls.at(0).id, std::string("call-a")            , "the first id is preserved");
    ExpectEqual(normalised.toolCalls.at(0).name, std::string("read_file_chunk") , "the first name is preserved");
    ExpectEqual(normalised.toolCalls.at(1).id, std::string("call-b")            , "the second id is preserved");
    ExpectEqual(normalised.toolCalls.at(1).name, std::string("note")            , "the second name is preserved");
    ExpectEqual(normalised.reason, ResponseFinishReason::tool_calls             , "the reason stays tool_calls");
    Expect(normalised.proseToolResult.empty()                                   , "no prose tool result is produced");
}

void TestNormaliseResponseTable()
{
    std::println("Test the NormaliseResponse table");

    struct Row
    {
        std::string               name;
        ModelResponse             input;
        std::vector<std::string>  expectedNames;
        ResponseFinishReason      expectedReason;
        bool                      expectedProseResult;
    };

    std::string_view const xmlCall = R"(<tool_call>
<function=read_file_chunk>
<parameter=path>src/x.cpp</parameter>
</function>
</tool_call>)";

    std::string_view const jsonCall = R"(<tool_call>{"name": "read_file_chunk", "arguments": {"path": "src/x.cpp"}}</tool_call>)";

    std::vector<Row> const rows{
        Row{
            .name           = "a plain stop answer carries no calls",
            .input          = ModelResponse{ .reason = ResponseFinishReason::stop, .content = "all done" },
            .expectedNames  = {},
            .expectedReason = ResponseFinishReason::stop,
            .expectedProseResult = false,
        },
        Row{
            .name = "an XML call in stop content is merged as a call",
            .input = ModelResponse{ .reason = ResponseFinishReason::stop, .content = std::string(xmlCall) },
            .expectedNames  = { "read_file_chunk" },
            .expectedReason = ResponseFinishReason::tool_calls,
            .expectedProseResult = false,
        },
        Row{
            .name = "a JSON-bodied tool call in stop content is merged as a call",
            .input = ModelResponse{ .reason = ResponseFinishReason::stop, .content = std::string(jsonCall) },
            .expectedNames  = { "read_file_chunk" },
            .expectedReason = ResponseFinishReason::tool_calls,
            .expectedProseResult = false,
        },
        Row{
            .name = "a native two-call answer is unchanged",
            .input = ModelResponse{
                .reason = ResponseFinishReason::tool_calls,
                .toolCalls = {
                    ToolCall{ .id = "call-a", .name = "read_file_chunk", .arguments = json{ { "path", "src/x.cpp" } } },
                    ToolCall{ .id = "call-b", .name = "note", .arguments = json{ { "text", "remember" } } },
                },
            },
            .expectedNames  = { "read_file_chunk", "note" },
            .expectedReason = ResponseFinishReason::tool_calls,
            .expectedProseResult = false,
        },
        Row{
            .name           = "a length answer is never merged",
            .input          = ModelResponse{ .reason = ResponseFinishReason::length, .content = "half a thought" },
            .expectedNames  = {},
            .expectedReason = ResponseFinishReason::length,
            .expectedProseResult = false,
        },
        Row{
            .name = "a one-line textual call is a prose tool result",
            .input = ModelResponse{ .reason = ResponseFinishReason::stop, .content = R"({"tool":"read_file_chunk","path":"src/x.cpp"})" },
            .expectedNames  = {},
            .expectedReason = ResponseFinishReason::stop,
            .expectedProseResult = true,
        },
        Row{
            .name = "an XML call the native calls already hold is not duplicated",
            .input = ModelResponse{
                .reason  = ResponseFinishReason::stop,
                .content = std::string(xmlCall),
                .toolCalls = {
                    ToolCall{ .id = "call-a", .name = "read_file_chunk", .arguments = json{ { "path", "src/x.cpp" } } },
                },
            },
            .expectedNames  = { "read_file_chunk" },
            .expectedReason = ResponseFinishReason::stop,
            .expectedProseResult = false,
        },
    };

    ToolsRuntimeContext const toolContext{};

    for (Row const& row : rows)
    {
        SessionDetail::NormalisedResponse const normalised = SessionDetail::NormaliseResponse(row.input, toolContext, "test", {});

        std::vector<std::string> names;
        names.reserve(normalised.toolCalls.size());
        for (ToolCall const& toolCall : normalised.toolCalls)
        {
            names.push_back(toolCall.name);
        }

        ExpectEqual(names, row.expectedNames                                , std::format("{}: the call names", row.name));
        ExpectEqual(normalised.reason, row.expectedReason                   , std::format("{}: the reason", row.name));
        Expect(normalised.proseToolResult.empty() != row.expectedProseResult, std::format("{}: the prose tool result", row.name));
    }
}
void TestXmlToolCallParsesJsonBodies()
{
    std::println("Test a JSON-bodied tool call is parsed out of the answer");

    std::vector<ToolCall> const objectArguments = ParseToolCallsXml(R"(<tool_call>{"name": "note", "arguments": {"text": "remember"}}</tool_call>)");
    ExpectEqual(objectArguments.size(), std::size_t{ 1 }, "a JSON-bodied tool call must produce one call");
    ExpectEqual(objectArguments.front().name, std::string("note"), "a JSON-bodied tool call must carry its name");
    ExpectEqual(objectArguments.front().arguments.at("text").get<std::string>(), std::string("remember"), "a JSON-bodied tool call must carry its arguments");

    std::vector<ToolCall> const stringArguments = ParseToolCallsXml(R"(<tool_call>{"name": "note", "arguments": "{\"text\": \"remember\"}"}</tool_call>)");
    ExpectEqual(stringArguments.size(), std::size_t{ 1 }, "arguments serialised as JSON text must be accepted");
    ExpectEqual(stringArguments.front().arguments.at("text").get<std::string>(), std::string("remember"), "arguments serialised as JSON text must be parsed");

    std::vector<ToolCall> const noArguments = ParseToolCallsXml(R"(<tool_call>{"name": "note"}</tool_call>)");
    ExpectEqual(noArguments.size(), std::size_t{ 1 }, "a JSON-bodied tool call without arguments must still be one call");
    Expect(noArguments.front().arguments.is_object() && noArguments.front().arguments.empty(), "a JSON-bodied tool call without arguments must carry an empty object");

    std::vector<ToolCall> const unnamed = ParseToolCallsXml(R"(<tool_call>{"arguments": {}}</tool_call>)");
    ExpectEqual(unnamed.size(), std::size_t{ 1 }, "a JSON body without a name must still become one call");
    Expect(unnamed.front().name.empty(), "a JSON body without a name must become a call without a name");

    std::vector<ToolCall> const mixed = ParseToolCallsXml(R"(<tool_call>{not json}</tool_call><tool_call>{"name": "note", "arguments": {"text": "remember"}}</tool_call>)");
    ExpectEqual(mixed.size(), std::size_t{ 2 }, "a malformed block must not stop the block after it from being read");
    Expect(mixed.front().name.empty(), "a malformed block must become a call without a name");
    ExpectEqual(mixed.back().name, std::string("note"), "the well-formed block after a malformed one must still be a call");

    std::vector<ToolCall> const unterminated = ParseToolCallsXml(R"(<tool_call>{"name": "note", "arguments": {}})");
    ExpectEqual(unterminated.size(), std::size_t{ 1 }, "a block with no closing tag must still become one call");
    Expect(unterminated.front().name.empty(), "a block with no closing tag must become a call without a name");

    std::vector<ToolCall> const xmlParameters = ParseToolCallsXml(R"(<tool_call><function=read_file_chunk><parameter=path>src/x.cpp</parameter></function></tool_call>)");
    ExpectEqual(xmlParameters.size(), std::size_t{ 1 }, "the XML parameter form must still produce one call");
    ExpectEqual(xmlParameters.front().name, std::string("read_file_chunk"), "the XML parameter form must still carry its name");
    ExpectEqual(xmlParameters.front().arguments.at("path").get<std::string>(), std::string("src/x.cpp"), "the XML parameter form must still carry its arguments");
}

void TestUnknownToolYieldsAnErrorResult()
{
    std::println("Test an unknown tool name becomes an error tool result and never a failed request");

    ScriptedTransport transport;
    transport.Answer(ModelResponse{
        .reason    = ResponseFinishReason::tool_calls,
        .toolCalls = { ToolCall{ .id = "call-a", .name = "no_such_tool", .arguments = json::object() } },
    });
    transport.Answer(ModelResponse{ .reason = ResponseFinishReason::stop, .content = "done" });

    std::string           transcript;
    StreamedRequest const streamedRequest = transport.Make();
    OutputSink const      output          = [&transcript](std::string_view text) { transcript += text; };

    TestSession testSession = MakeTestSession(CreateTempDirectory("kern_session_"), {}, 2);

    Session::PromptResult const result = testSession.session.Prompt("use a tool", {}, streamedRequest, output);
    Expect(result.ok                                            , "the prompt still succeeded");
    Expect(result.errorCode.empty()                             , "the failure did not become an error code");
    Expect(result.errorCode != std::string("request_failed")    , "the failure never reached the request-failure path");
    ExpectEqual(transport.sentPayloads.size(), std::size_t{ 2 } , "exactly two requests were sent");
    Expect(transcript.find("  error  ") != std::string::npos   , "a failed tool call is reported as an error");

    json const& messages = transport.sentPayloads.at(1).at("messages");
    bool        found    = false;
    for (json const& message : messages)
    {
        std::string const content = message.at("content").get<std::string>();
        if (content.find("unknown tool") == std::string::npos)
        {
            continue;
        }

        found = true;
        ExpectEqual(message.at("role").get<std::string>(), std::string("tool"), "the error result answers the tool call");
    }
    Expect(found, "the second request carries the unknown-tool error as a tool result");
}
void TestMalformedToolCallYieldsAnErrorResult()
{
    std::println("Test a malformed tool call becomes an error result and never a failed prompt");

    ScriptedTransport transport;
    transport.Answer(ModelResponse{
        .reason  = ResponseFinishReason::stop,
        .content = std::string(R"(<tool_call>{not json}</tool_call>)"),
    });
    transport.Answer(ModelResponse{ .reason = ResponseFinishReason::stop, .content = "done" });

    std::string           transcript;
    StreamedRequest const streamedRequest = transport.Make();
    OutputSink const      output          = [&transcript](std::string_view text) { transcript += text; };

    TestSession testSession = MakeTestSession(CreateTempDirectory("kern_session_"), {}, 2);

    Session::PromptResult const result = testSession.session.Prompt("use a tool", {}, streamedRequest, output);
    Expect(result.ok, "a malformed tool call never fails the prompt");
    ExpectEqual(transport.sentPayloads.size(), std::size_t{ 2 }, "the answer is still answered with a tool result");

    json const& messages = transport.sentPayloads.at(1).at("messages");
    bool        found    = false;
    for (json const& message : messages)
    {
        if (message.at("role").get<std::string>() != "tool")
        {
            continue;
        }

        found = true;
        Expect(message.at("content").get<std::string>().find("named no tool") != std::string::npos, "the tool result explains that the call named no tool");
    }

    Expect(found, "the second request carries the malformed call as an error tool result");
}

void TestCompactionErasesAFinishedCallAndItsResult()
{
    std::println("Test the compact tool erases a finished call and its result and leaves the turn in flight alone");

    ScriptedTransport transport;
    transport.Answer(ModelResponse{
        .reason    = ResponseFinishReason::tool_calls,
        .toolCalls = { ToolCall{ .id = "call_a", .name = "note", .arguments = json{ { "text", "kept thought" } } } },
    });
    transport.Answer(ModelResponse{
        .reason    = ResponseFinishReason::tool_calls,
        .toolCalls = { ToolCall{ .id = "call_b", .name = "compact", .arguments = json{ { "callIds", json::array({ "call_a" }) } } } },
    });
    transport.Answer(ModelResponse{ .reason = ResponseFinishReason::stop, .content = "done" });

    std::string           transcript;
    StreamedRequest const streamedRequest = transport.Make();
    OutputSink const      output          = [&transcript](std::string_view text) { transcript += text; };

    TestSession testSession = MakeTestSession(CreateTempDirectory("kern_session_"), CompactionTools);

    Session::PromptResult const result = testSession.session.Prompt("use a tool", {}, streamedRequest, output);
    Expect(result.ok                                                                          , "the prompt succeeded");
    ExpectEqual(transport.sentPayloads.size(), std::size_t{ 3 }                               , "exactly three requests were sent");

    Expect(HasToolResultFor(transport.sentPayloads.at(1), "call_a")                            , "the second request still carries the result that answered call_a");
    Expect(!HasToolResultFor(transport.sentPayloads.at(2), "call_a")                            , "the third request no longer carries the result that answered call_a");
    Expect(!HasToolContent(transport.sentPayloads.at(2), "kept thought")                        , "no tool message of the third request carries the removed note");
    Expect(HasToolResultFor(transport.sentPayloads.at(2), "call_b")                             , "the third request still carries the result of the compact call of the turn in flight");
}
// A tool result names the call that produced it, so the model can copy an id into compact, and a compact request that
// erases nothing is an error rather than a success.
void TestToolResultsNameTheirCallIdAndCompactionErasesNothingInError()
{
    std::println("Test a tool result names its call id and the compact tool refuses a request that removes nothing");

    ScriptedTransport transport;
    transport.Answer(ModelResponse{
        .reason    = ResponseFinishReason::tool_calls,
        .toolCalls = { ToolCall{ .id = "call_a", .name = "note", .arguments = json{ { "text", "kept thought" } } } },
    });
    transport.Answer(ModelResponse{
        .reason    = ResponseFinishReason::tool_calls,
        .toolCalls = { ToolCall{ .id = "call_b", .name = "compact", .arguments = json{ { "callIds", json::array({ "call_missing" }) } } } },
    });
    transport.Answer(ModelResponse{ .reason = ResponseFinishReason::stop, .content = "done" });

    std::string           transcript;
    StreamedRequest const streamedRequest = transport.Make();
    OutputSink const      output          = [&transcript](std::string_view text) { transcript += text; };

    TestSession testSession = MakeTestSession(CreateTempDirectory("kern_session_"), CompactionTools);

    Session::PromptResult const result = testSession.session.Prompt("use a tool", {}, streamedRequest, output);
    Expect(result.ok                                                                          , "the prompt succeeded");
    ExpectEqual(transport.sentPayloads.size(), std::size_t{ 3 }                               , "exactly three requests were sent");

    // Change 1: the id of the call that produced a result is readable in the content of that result.
    Expect(HasToolContent(transport.sentPayloads.at(1), "call_a")                             , "the result of call_a names the id of the call that produced it");

    // Change 3: a request that erased nothing must not report success.
    json const compactResult = ToolResultJsonFor(transport.sentPayloads.at(2), "call_b");
    Expect(!compactResult.value("ok", true)                                                   , "the compact tool reports that it did not succeed");
    ExpectEqual(compactResult.value("errorCode", std::string{})
              , std::string{ "nothing_removed" }                                              , "the compact tool reports the nothing_removed error code");
}

void TestTerminalFinishReasonEndsTheLoop()
{
    std::println("Test the loop stops at a terminal finish reason");

    ScriptedTransport transport;
    transport.Answer(ModelResponse{ .reason = ResponseFinishReason::stop, .content = "the answer" });

    std::string           transcript;
    StreamedRequest const streamedRequest = transport.Make();
    OutputSink const      output          = [&transcript](std::string_view text) { transcript += text; };

    TestSession testSession = MakeTestSession(CreateTempDirectory("kern_session_"));

    Session::PromptResult const result = testSession.session.Prompt("answer me", {}, streamedRequest, output);
    Expect(result.ok                                            , "the prompt succeeded");
    ExpectEqual(transport.sentPayloads.size(), std::size_t{ 1 } , "exactly one request was sent");
    ExpectEqual(result.turnsUsed, 1u                            , "one turn was used");
    Expect(!result.stoppedAtTurnLimit                           , "the answer did not come from the report turn");
}

void TestSpentBudgetEntersTheWrapUpLoop()
{
    std::println("Test a spent turn budget enters the nested report-turn loop and the report becomes the answer");

    ScriptedTransport transport;
    transport.Answer(ModelResponse{
        .reason    = ResponseFinishReason::tool_calls,
        .toolCalls = { ToolCall{ .id = "call-a", .name = "no_such_tool", .arguments = json::object() } },
    });
    transport.Answer(ModelResponse{ .reason = ResponseFinishReason::stop, .content = "the report" });

    std::string           transcript;
    StreamedRequest const streamedRequest = transport.Make();
    OutputSink const      output          = [&transcript](std::string_view text) { transcript += text; };

    TestSession testSession = MakeTestSession(CreateTempDirectory("kern_session_"), {}, 1);

    Session::PromptResult const result = testSession.session.Prompt("do the work", {}, streamedRequest, output);
    ExpectEqual(transport.sentPayloads.size(), std::size_t{ 2 }                             , "exactly two requests were sent");
    Expect(result.ok                                                                        , "the prompt succeeded");
    ExpectEqual(result.errorCode, std::string{}                                             , "the prompt reports no error code");
    ExpectEqual(result.content, std::string("the report")                                   , "the answer is the report turn's prose");
    Expect(result.stoppedAtTurnLimit                                                        , "the answer came from the report turn and not from the budgeted turn");
    ExpectEqual(result.turnsUsed, 2u                                                        , "the retried/report request counts as a turn");

    // The report instruction is a transient message only the wrap-up request carries.
    std::string_view const reportInstruction = "This is your last turn";
    Expect(transport.sentPayloads.at(0).dump().find(reportInstruction) == std::string::npos , "the budgeted request does not carry the report instruction");
    Expect(transport.sentPayloads.at(1).dump().find(reportInstruction) != std::string::npos , "the report request carries the report instruction");

    Expect(!transcript.empty()                                                              , "the turns' prose went to the output sink");
}

void TestRequestFailureIsRetriedAndTheTurnRecovers()
{
    std::println("Test a failed request is reported to the model and the turn recovers on the retry");

    ScriptedTransport transport;
    transport.Failure("connection reset by peer");
    transport.Failure("connection reset by peer");
    transport.Answer(ModelResponse{ .reason = ResponseFinishReason::stop, .content = "recovered" });

    std::string           transcript;
    StreamedRequest const streamedRequest = transport.Make();
    OutputSink const      output          = [&transcript](std::string_view text) { transcript += text; };

    TestSession testSession = MakeTestSession(CreateTempDirectory("kern_session_"));

    Session::PromptResult const result = testSession.session.Prompt("do the work", {}, streamedRequest, output);
    Expect(result.ok                                                                                  , "the prompt recovered and succeeded");
    ExpectEqual(result.errorCode, std::string{}                                                       , "the recovered prompt reports no error code");
    ExpectEqual(result.turnsUsed, 3u                                                                  , "each attempt spent a turn");
    ExpectEqual(transport.sentPayloads.size(), std::size_t{ 3 }                                       , "three requests were sent");
    ExpectEqual(result.content, std::string("recovered")                                              , "the answer is the retried request's prose");

    // The report is a transient message, so the first request does not carry it and every retry does.
    std::string_view const reportFragment = "The previous request to the model service failed";
    Expect(transport.sentPayloads.at(0).dump().find(reportFragment) == std::string::npos              , "the first request carries no failure report");
    Expect(transport.sentPayloads.at(1).dump().find(reportFragment) != std::string::npos              , "the first retry carries the failure report");
    Expect(transport.sentPayloads.at(1).dump().find("connection reset by peer") != std::string::npos  , "the first retry carries the transport's diagnostic");
    Expect(transport.sentPayloads.at(2).dump().find(reportFragment) != std::string::npos              , "the second retry carries the failure report");
}

void TestExhaustedRequestFailuresEndThePrompt()
{
    std::println("Test {} consecutive request failures end the prompt with request_failed", ErrorRecovery::MaxRetries);

    ScriptedTransport transport;
    for (unsigned attempt = 0; attempt < ErrorRecovery::MaxRetries; ++attempt)
    {
        transport.Failure("connection reset by peer");
    }

    std::string           transcript;
    StreamedRequest const streamedRequest = transport.Make();
    OutputSink const      output          = [&transcript](std::string_view text) { transcript += text; };

    TestSession testSession = MakeTestSession(CreateTempDirectory("kern_session_"));

    Session::PromptResult const result = testSession.session.Prompt("do the work", {}, streamedRequest, output);
    Expect(!result.ok                                                                                 , "the prompt failed");
    ExpectEqual(result.errorCode, std::string("request_failed")                                       , "the error code names the failed request");
    ExpectEqual(result.turnsUsed, ErrorRecovery::MaxRetries                                           , "one turn was spent per failed attempt");
    ExpectEqual(transport.sentPayloads.size(), std::size_t{ ErrorRecovery::MaxRetries }               , "one request was sent per failed attempt");
    ExpectEqual(result.content,
                std::format("The model request failed {} times in a row: connection reset by peer", ErrorRecovery::MaxRetries),
                "the content counts the failed attempts as the source formats them");
}

void TestTokenLimitRecoveryRetriesWithThePartialContent()
{
    std::println("Test a cut-off response is retried with its partial content carried over");

    ScriptedTransport transport;
    transport.Answer(ModelResponse{ .reason = ResponseFinishReason::length, .content = "half a thought" });
    transport.Answer(ModelResponse{ .reason = ResponseFinishReason::stop, .content = "the answer" });

    std::string           transcript;
    StreamedRequest const streamedRequest = transport.Make();
    OutputSink const      output          = [&transcript](std::string_view text) { transcript += text; };

    TestSession testSession = MakeTestSession(CreateTempDirectory("kern_session_"));

    Session::PromptResult const result = testSession.session.Prompt("do the work", {}, streamedRequest, output);
    Expect(result.ok                                                                                  , "the prompt recovered and succeeded");
    ExpectEqual(result.errorCode, std::string{}                                                       , "the recovered prompt reports no error code");
    ExpectEqual(result.turnsUsed, 2u                                                                  , "the retried request counts as a turn");
    ExpectEqual(transport.sentPayloads.size(), std::size_t{ 2 }                                       , "exactly two requests were sent");
    ExpectEqual(result.content, std::string("the answer")                                             , "the answer is the retried request's prose");

    // The partial output and the nudge are transient: the cut-off response never enters the conversation itself.
    std::string const retryPayload = transport.sentPayloads.at(1).dump();
    Expect(retryPayload.find("[Partial reply]") != std::string::npos                                  , "the retry carries the partial reply");
    Expect(retryPayload.find("half a thought") != std::string::npos                                   , "the retry carries the cut-off content");
    Expect(retryPayload.find("[End of partial reply]") != std::string::npos                           , "the retry marks where the partial reply ends");
    Expect(retryPayload.find("Your previous response was cut off") != std::string::npos               , "the retry carries the cut-off nudge");
    Expect(transport.sentPayloads.at(0).dump().find("[Partial reply]") == std::string::npos           , "the first request carries no partial reply");
}

void TestExhaustedTokenLimitEndsThePrompt()
{
    std::println("Test {} consecutive cut-off responses end the prompt with length", TokenLimitRecovery::MaxRetries + 1);

    ScriptedTransport transport;
    // The policy nudges MaxRetries times; the response after the last nudge is still a cut-off, and the prompt gives up.
    for (unsigned attempt = 0; attempt <= TokenLimitRecovery::MaxRetries; ++attempt)
    {
        transport.Answer(ModelResponse{ .reason = ResponseFinishReason::length, .content = "half a thought" });
    }

    std::string           transcript;
    StreamedRequest const streamedRequest = transport.Make();
    OutputSink const      output          = [&transcript](std::string_view text) { transcript += text; };

    TestSession testSession = MakeTestSession(CreateTempDirectory("kern_session_"));

    Session::PromptResult const result = testSession.session.Prompt("do the work", {}, streamedRequest, output);
    Expect(!result.ok                                                                                 , "the prompt failed");
    ExpectEqual(result.errorCode, std::string("length")                                               , "the error code names the token limit");
    ExpectEqual(result.turnsUsed, TokenLimitRecovery::MaxRetries + 1                                  , "the nudged retries and the final attempt each spent a turn");
    ExpectEqual(transport.sentPayloads.size(), std::size_t{ TokenLimitRecovery::MaxRetries + 1 }      , "one request was sent per attempt");
    ExpectEqual(result.content,
                std::string("The model hit the token limit repeatedly without producing a tool call or an answer"),
                "the content names the repeated cut-off");
}

void TestFailureDuringTokenLimitRecoveryKeepsBothMessages()
{
    std::println("Test a failed request during token-limit recovery carries both transient messages, the failure report first");

    ScriptedTransport transport;
    transport.Answer(ModelResponse{ .reason = ResponseFinishReason::length, .content = "half a thought" });
    transport.Failure("connection reset by peer");
    transport.Answer(ModelResponse{ .reason = ResponseFinishReason::stop, .content = "the answer" });

    std::string           transcript;
    StreamedRequest const streamedRequest = transport.Make();
    OutputSink const      output          = [&transcript](std::string_view text) { transcript += text; };

    TestSession testSession = MakeTestSession(CreateTempDirectory("kern_session_"));

    Session::PromptResult const result = testSession.session.Prompt("do the work", {}, streamedRequest, output);
    Expect(result.ok                                                                                  , "the prompt recovered and succeeded");
    ExpectEqual(result.turnsUsed, 3u                                                                  , "the cut-off, the failure and the answer each spent a turn");
    ExpectEqual(transport.sentPayloads.size(), std::size_t{ 3 }                                       , "three requests were sent");

    // The transient messages accumulate in the request loop's `userMessage`, so this request carries the nudge the
    // failed attempt already appended, then the failure report, then the nudge appended again for this attempt.
    std::string const finalPayload = transport.sentPayloads.at(2).dump();
    std::size_t const reportAt     = finalPayload.find("The previous request to the model service failed");
    std::size_t const cutOffAt     = finalPayload.rfind("[Partial reply]");
    Expect(reportAt != std::string::npos                                                              , "the final request carries the failure report");
    Expect(cutOffAt != std::string::npos                                                              , "the final request carries the cut-off nudge");
    Expect(reportAt < cutOffAt                                                                        , "the failure report precedes the nudge appended for this request");
}

void TestRecoveryBookkeepingIsPerRequestLoopNotPerSession()
{
    std::println("Test the recovery policies are built per request loop, so one failure per prompt is retried each time");

    // Both prompts fail exactly once. The policies live inside AskModel, so the second prompt's single failure is a
    // first failure again rather than the second of a session-wide escalation: this pins their per-call scope.
    ScriptedTransport transport;
    transport.Failure("connection reset by peer");
    transport.Answer(ModelResponse{ .reason = ResponseFinishReason::stop, .content = "first" });
    transport.Failure("connection reset by peer");
    transport.Answer(ModelResponse{ .reason = ResponseFinishReason::stop, .content = "second" });

    std::string           transcript;
    StreamedRequest const streamedRequest = transport.Make();
    OutputSink const      output          = [&transcript](std::string_view text) { transcript += text; };

    TestSession testSession = MakeTestSession(CreateTempDirectory("kern_session_"));

    Session::PromptResult const first = testSession.session.Prompt("do the work", {}, streamedRequest, output);
    Expect(first.ok                                                                                   , "the first prompt recovered and succeeded");
    ExpectEqual(first.turnsUsed, 2u                                                                   , "the first prompt spent a failed turn and an answered one");

    Session::PromptResult const second = testSession.session.Prompt("do it again", {}, streamedRequest, output);
    Expect(second.ok                                                                                  , "the second prompt recovered and succeeded");
    ExpectEqual(second.turnsUsed, 4u                                                                  , "the turn counter carries on across prompts");
    ExpectEqual(transport.sentPayloads.size(), std::size_t{ 4 }                                       , "one request was sent per attempt of both prompts");

    // The second prompt's retry is a first failure again, so it gets the first-failure wording rather than the second.
    std::string const secondRetry = transport.sentPayloads.at(3).dump();
    Expect(secondRetry.find("The previous request to the model service failed") != std::string::npos   , "the second prompt's retry carries the failure report");
    Expect(secondRetry.find("Keep any reasoning to a short paragraph") != std::string::npos            , "the second prompt's retry gets the first-failure wording");
}

void TestWrapUpTurnTokenLimitEndsThePrompt()
{
    std::println("Test a token limit inside the wrap-up turn ends the prompt with length and executes no tool");

    ScriptedTransport transport;
    transport.Answer(ModelResponse{
        .reason    = ResponseFinishReason::tool_calls,
        .toolCalls = { ToolCall{ .id = "call-a", .name = "no_such_tool", .arguments = json::object() } },
    });
    // AskModel builds its TokenLimitRecovery per call, so the wrap-up request is nudged MaxRetries times and the
    // cut-off after the last nudge is what RunWrapUpTurn's own length branch reports.
    for (unsigned attempt = 0; attempt <= TokenLimitRecovery::MaxRetries; ++attempt)
    {
        transport.Answer(ModelResponse{ .reason = ResponseFinishReason::length, .content = "half a thought" });
    }

    std::string           transcript;
    StreamedRequest const streamedRequest = transport.Make();
    OutputSink const      output          = [&transcript](std::string_view text) { transcript += text; };

    TestSession testSession = MakeTestSession(CreateTempDirectory("kern_session_"), {}, 1);

    Session::PromptResult const result = testSession.session.Prompt("do the work", {}, streamedRequest, output);
    Expect(!result.ok                                                                                 , "the prompt failed");
    ExpectEqual(result.errorCode, std::string("length")                                               , "the wrap-up turn's length branch names the token limit");
    ExpectEqual(result.turnsUsed, 1u + TokenLimitRecovery::MaxRetries + 1                             , "the budgeted turn and every cut-off attempt spent a turn");
    ExpectEqual(transport.sentPayloads.size(), std::size_t{ 1 + TokenLimitRecovery::MaxRetries + 1 }  , "the budgeted request and every cut-off attempt was sent");
    Expect(!result.stoppedAtTurnLimit                                                                , "the length branch of the wrap-up turn sets no turn-limit flag");
}

void TestWrapUpTurnRequestFailureEndsThePrompt()
{
    std::println("Test request failures inside the wrap-up turn end the prompt with request_failed");

    ScriptedTransport transport;
    transport.Answer(ModelResponse{
        .reason    = ResponseFinishReason::tool_calls,
        .toolCalls = { ToolCall{ .id = "call-a", .name = "no_such_tool", .arguments = json::object() } },
    });
    for (unsigned attempt = 0; attempt < ErrorRecovery::MaxRetries; ++attempt)
    {
        transport.Failure("connection reset by peer");
    }

    std::string           transcript;
    StreamedRequest const streamedRequest = transport.Make();
    OutputSink const      output          = [&transcript](std::string_view text) { transcript += text; };

    TestSession testSession = MakeTestSession(CreateTempDirectory("kern_session_"), {}, 1);

    Session::PromptResult const result = testSession.session.Prompt("do the work", {}, streamedRequest, output);
    Expect(!result.ok                                                                                 , "the prompt failed");
    ExpectEqual(result.errorCode, std::string("request_failed")                                       , "the error code names the failed request");
    // Every attempt of AskModel spends a turn, so the failed wrap-up requests count too.
    ExpectEqual(result.turnsUsed, 1u + ErrorRecovery::MaxRetries                                     , "the budgeted turn and every failed attempt spent a turn");
    ExpectEqual(transport.sentPayloads.size(), std::size_t{ 1 + ErrorRecovery::MaxRetries }           , "the budgeted request and every failed attempt was sent");
    ExpectEqual(result.content,
                std::format("The model request failed {} times in a row: connection reset by peer", ErrorRecovery::MaxRetries),
                "the wrap-up failure reuses the request-failure outcome");
}

void TestWrapUpTurnTokenLimitRecoverySucceeds()
{
    std::println("Test a cut-off retry that succeeds inside the wrap-up turn ends the prompt with the report");

    ScriptedTransport transport;
    transport.Answer(ModelResponse{
        .reason    = ResponseFinishReason::tool_calls,
        .toolCalls = { ToolCall{ .id = "call-a", .name = "no_such_tool", .arguments = json::object() } },
    });
    transport.Answer(ModelResponse{ .reason = ResponseFinishReason::length, .content = "half a thought" });
    transport.Answer(ModelResponse{ .reason = ResponseFinishReason::stop, .content = "the report" });

    std::string           transcript;
    StreamedRequest const streamedRequest = transport.Make();
    OutputSink const      output          = [&transcript](std::string_view text) { transcript += text; };

    TestSession testSession = MakeTestSession(CreateTempDirectory("kern_session_"), {}, 1);

    Session::PromptResult const result = testSession.session.Prompt("do the work", {}, streamedRequest, output);
    Expect(result.ok                                                                                  , "the prompt recovered and succeeded");
    ExpectEqual(result.errorCode, std::string{}                                                       , "the recovered prompt reports no error code");
    Expect(result.stoppedAtTurnLimit                                                                  , "the answer came from the wrap-up turn");
    ExpectEqual(result.content, std::string("the report")                                             , "the answer is the wrap-up answer's prose");
    ExpectEqual(result.turnsUsed, 3u                                                                  , "the budgeted turn, the cut-off and the answer each spent a turn");
    ExpectEqual(transport.sentPayloads.size(), std::size_t{ 3 }                                       , "the budgeted request, the cut-off and the answer were sent");
}

void TestBudgetedTurnFailureEntersTheWrapUpLoopSooner()
{
    std::println("Test a failed budgeted turn still consumes a turn and so reaches the wrap-up loop sooner");

    ScriptedTransport transport;
    transport.Failure("connection reset by peer");
    transport.Answer(ModelResponse{
        .reason    = ResponseFinishReason::tool_calls,
        .toolCalls = { ToolCall{ .id = "call-a", .name = "no_such_tool", .arguments = json::object() } },
    });
    transport.Answer(ModelResponse{ .reason = ResponseFinishReason::stop, .content = "the report" });

    std::string           transcript;
    StreamedRequest const streamedRequest = transport.Make();
    OutputSink const      output          = [&transcript](std::string_view text) { transcript += text; };

    TestSession testSession = MakeTestSession(CreateTempDirectory("kern_session_"), {}, 1);

    Session::PromptResult const result = testSession.session.Prompt("do the work", {}, streamedRequest, output);
    Expect(result.ok                                                                                  , "the prompt succeeded");
    Expect(result.stoppedAtTurnLimit                                                                  , "the budgeted attempt failed, so the answer came from the wrap-up turn");
    // A failed attempt still spends a turn against maxTurns: the throw plus the retried tool call are the whole budget,
    // which is why the wrap-up turn follows them immediately.
    ExpectEqual(result.turnsUsed, 3u                                                                  , "the failed attempt, the retried tool call and the report each spent a turn");
    ExpectEqual(transport.sentPayloads.size(), std::size_t{ 3 }                                       , "three requests were sent");
}

void TestWrapUpToolCallIsNotExecuted()
{
    std::println("Test a tool call in the wrap-up turn ends the prompt without being executed");

    ScriptedTransport transport;
    transport.Answer(ModelResponse{
        .reason    = ResponseFinishReason::tool_calls,
        .toolCalls = { ToolCall{ .id = "call-a", .name = "no_such_tool", .arguments = json::object() } },
    });
    transport.Answer(ModelResponse{
        .reason    = ResponseFinishReason::tool_calls,
        .toolCalls = { ToolCall{ .id = "call-b", .name = "no_such_tool", .arguments = json::object() } },
    });

    std::string           transcript;
    StreamedRequest const streamedRequest = transport.Make();
    OutputSink const      output          = [&transcript](std::string_view text) { transcript += text; };

    TestSession testSession = MakeTestSession(CreateTempDirectory("kern_session_"), {}, 1);

    Session::PromptResult const result = testSession.session.Prompt("do the work", {}, streamedRequest, output);
    Expect(!result.ok                                                                                 , "the prompt failed");
    ExpectEqual(result.errorCode, std::string{ TurnLimitErrorCode }                                    , "the wrap-up tool call falls through to the out-of-turns outcome");
    ExpectEqual(result.turnsUsed, 2u                                                                  , "the budgeted turn and the wrap-up turn each spent a turn");
    // No third request means nothing ran for the wrap-up call, and the wrap-up request's history holds no tool result.
    ExpectEqual(transport.sentPayloads.size(), std::size_t{ 2 }                                       , "no request followed the wrap-up tool call");

    std::size_t toolMessages  = 0;
    std::size_t wrapUpResults = 0;
    for (json const& message : transport.sentPayloads.at(1).at("messages"))
    {
        if (message.at("role").get<std::string>() == "tool")
        {
            ++toolMessages;
            if (message.at("tool_call_id").get<std::string>() == "call-b")
            {
                ++wrapUpResults;
            }
        }
    }
    ExpectEqual(toolMessages, std::size_t{ 1 }                                                        , "the wrap-up call ran nothing, so no result was recorded for it");
    ExpectEqual(wrapUpResults, std::size_t{ 0 }                                                       , "no tool message carries the wrap-up call's id");
}

void TestSessionIdIsTheConfiguredId()
{
    std::println("Test Session::Id reports the configured session id");

    TestSession testSession = MakeTestSession(CreateTempDirectory("kern_session_"));

    ExpectEqual(testSession.session.Id(), std::string("test")                                         , "the id is the configured identity's id");
}

void TestPromptResultReportsUsageAndConversationTokens()
{
    std::println("Test a prompt whose exchange reports usage fills in the usage and the conversation size");

    ScriptedTransport transport;
    transport.Answer(ModelResponse{ .reason = ResponseFinishReason::stop, .content = "the answer" },
        json{ { "prompt_tokens", 100 }, { "completion_tokens", 20 }, { "total_tokens", 120 } });

    std::string           transcript;
    StreamedRequest const streamedRequest = transport.Make();
    OutputSink const      output          = [&transcript](std::string_view text) { transcript += text; };

    TestSession testSession = MakeTestSession(CreateTempDirectory("kern_session_"));

    Session::PromptResult const result = testSession.session.Prompt("do the work", {}, streamedRequest, output);
    Expect(result.ok                                                                                  , "the prompt succeeded");
    ExpectEqual(result.usage.promptTokens, std::optional<std::int64_t>{ 100 }                         , "the prompt tokens the service reported");
    ExpectEqual(result.usage.completionTokens, std::optional<std::int64_t>{ 20 }                      , "the completion tokens the service reported");
    // No reasoning was reported, so the whole completion stays in the history: 100 prompt + 20 answer tokens.
    ExpectEqual(result.conversationTokens, std::optional<std::int64_t>{ 120 }                         , "the conversation is the prompt plus the answer");
    // MakeTestSession configures no window, so the result echoes the configured 0 and Session never substitutes a default.
    ExpectEqual(result.contextWindowTokens, std::int64_t{ 0 }                                         , "no window was configured, so none is reported");
}

void TestGrantTurnsResumesASpentSession()
{
    std::println("Test GrantTurns resumes a session that ran out of turns so the next prompt is answered by a normal turn");

    ScriptedTransport transport;
    transport.Answer(ModelResponse{
        .reason    = ResponseFinishReason::tool_calls,
        .toolCalls = { ToolCall{ .id = "call-a", .name = "no_such_tool", .arguments = json::object() } },
    });
    transport.Answer(ModelResponse{ .reason = ResponseFinishReason::stop, .content = "the report" });
    transport.Answer(ModelResponse{ .reason = ResponseFinishReason::stop, .content = "the answer" });

    std::string           transcript;
    StreamedRequest const streamedRequest = transport.Make();
    OutputSink const      output          = [&transcript](std::string_view text) { transcript += text; };

    TestSession testSession = MakeTestSession(CreateTempDirectory("kern_session_"), {}, 1);

    Session::PromptResult const first = testSession.session.Prompt("do the work", {}, streamedRequest, output);
    Expect(first.ok                                                                                   , "the first prompt still ended with an answer");
    Expect(first.stoppedAtTurnLimit                                                                   , "the first prompt's answer came from the wrap-up turn");
    ExpectEqual(first.content, std::string("the report")                                              , "the first prompt's answer is the report");
    ExpectEqual(first.turnsUsed, 2u                                                                   , "the budgeted turn and the wrap-up turn each spent a turn");
    ExpectEqual(transport.sentPayloads.size(), std::size_t{ 2 }                                       , "the budgeted request and the wrap-up request were sent");

    // The two spent turns are still counted, so the answering turn of the resumed prompt must fit under the raised
    // budget: 1 configured plus 3 granted is 4, and the answer is written on turn 3, which is below that cap.
    testSession.session.GrantTurns(3);

    Session::PromptResult const second = testSession.session.Prompt("continue", {}, streamedRequest, output);
    Expect(second.ok                                                                                  , "the resumed prompt succeeded");
    ExpectEqual(second.errorCode, std::string{}                                                       , "the resumed prompt reports no error code");
    ExpectEqual(second.content, std::string("the answer")                                             , "the resumed prompt's answer is the normal turn's prose");
    Expect(!second.stoppedAtTurnLimit                                                                 , "the resumed prompt was answered by a normal turn and not the wrap-up turn");
    // MakePromptResult reports m_currentTurn, which keeps counting across prompts: the two turns of the first prompt plus
    // the one the resumed prompt spent.
    ExpectEqual(second.turnsUsed, 3u                                                                  , "the turn counter carries on from the two turns the first prompt spent");
    ExpectEqual(transport.sentPayloads.size(), std::size_t{ 3 }                                       , "the resumed prompt sent exactly one further request");
}

void TestGrantTurnsWithoutABudgetOrWithZeroChangesNothing()
{
    std::println("Test GrantTurns is a no-op for a session with no turn budget and for a grant of zero turns");

    // A session configured with no turn limit has nothing to grant, so two plain prompts are answered normally.
    {
        ScriptedTransport transport;
        transport.Answer(ModelResponse{ .reason = ResponseFinishReason::stop, .content = "first" });
        transport.Answer(ModelResponse{ .reason = ResponseFinishReason::stop, .content = "second" });

        std::string           transcript;
        StreamedRequest const streamedRequest = transport.Make();
        OutputSink const      output          = [&transcript](std::string_view text) { transcript += text; };

        TestSession testSession = MakeTestSession(CreateTempDirectory("kern_session_"), {}, 0);
        testSession.session.GrantTurns(5);

        Session::PromptResult const first = testSession.session.Prompt("do the work", {}, streamedRequest, output);
        Expect(first.ok                                                                               , "the first prompt of an unlimited session succeeded");
        Expect(!first.stoppedAtTurnLimit                                                              , "the first prompt was answered by a normal turn");

        Session::PromptResult const second = testSession.session.Prompt("do it again", {}, streamedRequest, output);
        Expect(second.ok                                                                              , "granting turns left the unlimited session unchanged");
        Expect(!second.stoppedAtTurnLimit                                                             , "the second prompt was answered by a normal turn too");
        ExpectEqual(second.turnsUsed, 2u                                                              , "the turn counter carries on across the two prompts");
        ExpectEqual(transport.sentPayloads.size(), std::size_t{ 2 }                                   , "one request was sent per prompt");
    }

    // A grant of zero turns changes nothing, so the second prompt still runs the wrap-up loop of its spent budget.
    {
        ScriptedTransport transport;
        transport.Answer(ModelResponse{
            .reason    = ResponseFinishReason::tool_calls,
            .toolCalls = { ToolCall{ .id = "call-a", .name = "no_such_tool", .arguments = json::object() } },
        });
        transport.Answer(ModelResponse{ .reason = ResponseFinishReason::stop, .content = "the report" });
        transport.Answer(ModelResponse{ .reason = ResponseFinishReason::stop, .content = "still the report" });

        std::string           transcript;
        StreamedRequest const streamedRequest = transport.Make();
        OutputSink const      output          = [&transcript](std::string_view text) { transcript += text; };

        TestSession testSession = MakeTestSession(CreateTempDirectory("kern_session_"), {}, 1);

        Session::PromptResult const first = testSession.session.Prompt("do the work", {}, streamedRequest, output);
        Expect(first.stoppedAtTurnLimit                                                               , "the first prompt spent its budget on the wrap-up turn");

        testSession.session.GrantTurns(0);

        Session::PromptResult const second = testSession.session.Prompt("continue", {}, streamedRequest, output);
        Expect(second.ok                                                                              , "the second prompt still ended with a report");
        Expect(second.stoppedAtTurnLimit                                                              , "a grant of zero turns did not prevent the wrap-up loop");
        ExpectEqual(second.content, std::string("still the report")                                   , "the second prompt's answer is its own report");
        ExpectEqual(second.turnsUsed, 3u                                                              , "the two spent turns and the new wrap-up turn were counted");
        ExpectEqual(transport.sentPayloads.size(), std::size_t{ 3 }                                   , "the second prompt sent one further wrap-up request");
    }
}

void TestEmptyPromptFailsBeforeSendingAnyRequest()
{
    std::println("Test an empty prompt fails with empty_prompt without sending any request");

    // Nothing is scripted, so any request at all would trip the transport's own out-of-responses expectation.
    ScriptedTransport transport;

    std::string           transcript;
    StreamedRequest const streamedRequest = transport.Make();
    OutputSink const      output          = [&transcript](std::string_view text) { transcript += text; };

    TestSession testSession = MakeTestSession(CreateTempDirectory("kern_session_"), {}, 1);

    Session::PromptResult const result = testSession.session.Prompt("", {}, streamedRequest, output);
    Expect(!result.ok                                                                                 , "the empty prompt failed");
    ExpectEqual(result.errorCode, std::string("empty_prompt")                                         , "the error code names the empty prompt");
    ExpectEqual(result.turnsUsed, 0u                                                                  , "no turn was spent");
    Expect(transport.sentPayloads.empty()                                                             , "no request was sent");
    ExpectEqual(transport.next, std::size_t{ 0 }                                                      , "the scripted transport was never asked for a response");
    Expect(transcript.empty()                                                                         , "RunPrompt returned before writing anything to the output sink");
}

} // namespace

int main()
{
    try
    {
        TestSingleTurnAppendsUserThenAssistant();
        TestInitialHistoryIsSentAheadOfTheFirstPrompt();
        TestTwoToolCallsNormalise();
        TestNormaliseResponseTable();
        TestNormaliseResponseTable();
        TestXmlToolCallParsesJsonBodies();
        TestUnknownToolYieldsAnErrorResult();
        TestMalformedToolCallYieldsAnErrorResult();
        TestCompactionErasesAFinishedCallAndItsResult();
        TestToolResultsNameTheirCallIdAndCompactionErasesNothingInError();
        TestTerminalFinishReasonEndsTheLoop();
        TestSpentBudgetEntersTheWrapUpLoop();
        TestRequestFailureIsRetriedAndTheTurnRecovers();
        TestExhaustedRequestFailuresEndThePrompt();
        TestTokenLimitRecoveryRetriesWithThePartialContent();
        TestExhaustedTokenLimitEndsThePrompt();
        TestFailureDuringTokenLimitRecoveryKeepsBothMessages();
        TestRecoveryBookkeepingIsPerRequestLoopNotPerSession();
        TestWrapUpTurnTokenLimitEndsThePrompt();
        TestWrapUpTurnRequestFailureEndsThePrompt();
        TestWrapUpTurnTokenLimitRecoverySucceeds();
        TestBudgetedTurnFailureEntersTheWrapUpLoopSooner();
        TestWrapUpToolCallIsNotExecuted();
        TestSessionIdIsTheConfiguredId();
        TestPromptResultReportsUsageAndConversationTokens();
        TestGrantTurnsResumesASpentSession();
        TestGrantTurnsWithoutABudgetOrWithZeroChangesNothing();
        TestEmptyPromptFailsBeforeSendingAnyRequest();

        std::println("All tests passed!");
        return 0;
    }
    catch (std::exception const& error)
    {
        std::println("Test failed: {}", error.what());
        return 1;
    }
}
