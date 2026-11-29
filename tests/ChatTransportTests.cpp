#include "ChatTransport.h"
#include "Logging.h"
#include "TestUtilities.h"

#include <chrono>
#include <filesystem>
#include <format>
#include <print>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace
{

template <typename F>
bool Throws(F&& body)
{
    try
    {
        body();
    }
    catch (std::exception const&)
    {
        return true;
    }
    return false;
}

// One scripted HTTP answer: the status and body the injected POST returns, and the SSE events it hands to the callback
// before returning.
struct Step
{
    int                      status            = 200;
    int                      retryAfterSeconds = 0;
    std::string              body;
    std::vector<std::string> sseEvents;
};

// The injected POST: replays `steps` one per call and records everything the unit reports to its seams, so a test can
// assert on the number of requests, on the streamed text and on the retry delays without a network or a clock.
struct ScriptedTransport
{
    std::vector<Step>                      steps;
    std::size_t                            calls = 0;
    std::string                            output;
    std::vector<std::chrono::milliseconds> delays;

    // What the last request carried, recorded so that no parameter of the seam has to be ignored.
    Endpoint                               endpoint;
    std::string                            payloadType;
    std::string                            payload;

    HttpResult Post(Endpoint const& requestedEndpoint, std::string_view const requestedPayloadType, std::string_view const requestedPayload,
                    std::function<void(std::string_view)> const& sseCallback)
    {
        ++calls;
        endpoint    = requestedEndpoint;
        payloadType = requestedPayloadType;
        payload     = requestedPayload;

        Step const& step = steps.at(calls - 1);
        for (std::string const& event : step.sseEvents)
        {
            sseCallback(event);
        }

        return HttpResult{ .status = step.status, .body = step.body, .retryAfterSeconds = step.retryAfterSeconds };
    }

    void Output(std::string_view const text) { output.append(text); }

    void Wait(std::chrono::milliseconds const delay) { delays.push_back(delay); }
};

Endpoint MakeEndpoint()
{
    return Endpoint{ .host = "transport.test", .port = 443, .path = "/v1/chat/completions", .secure = true };
}

// An artifact directory of the test's own, so nothing is ever written into the real log directory.
LogFile MakeLogFile()
{
    std::filesystem::path const tempDirectory = CreateTempDirectory("chat_transport_tests");
    return LogFile{ tempDirectory, "transport" };
}

// The three seams: a scripted POST, a buffer for the streamed text and a wait that only records the delay.
Exchange RunRequest(ScriptedTransport& transport, LogFile& log)
{
    HttpPostFunction const post =
        [&transport](Endpoint const& endpoint, std::string_view const payloadType, std::string_view const payload,
                     std::function<void(std::string_view)> const& sseCallback)
        {
            return transport.Post(endpoint, payloadType, payload, sseCallback);
        };
    std::function<void(std::string_view)> const output = [&transport](std::string_view const text) { transport.Output(text); };
    std::function<void(std::chrono::milliseconds)> const wait =
        [&transport](std::chrono::milliseconds const delay) { transport.Wait(delay); };

    json const requestPayload = { { "model", "test-model" }, { "messages", json::array() }, { "stream", true } };

    return SendStreamedChatRequest(MakeEndpoint(), requestPayload, log, output, wait, post);
}

// One streaming event carrying `delta` and the finish reason the service reports with it.
std::string MakeDeltaEvent(json const& delta, std::string const& finishReason)
{
    json const choice = {
        { "index"        , 0           },
        { "delta"        , delta       },
        { "finish_reason", finishReason },
    };

    return json{ { "choices", json::array({ choice }) } }.dump();
}

// The usage-only event a service sends after the last content event when token usage is requested.
std::string MakeUsageEvent()
{
    return json{ { "choices", json::array() }, { "usage", json{ { "total_tokens", 42 } } } }.dump();
}

} // namespace

int main()
{
    // The retry path logs a warning and the debug artifact write is not what these tests are about.
    SetLogLevel(LogLevel::off);

    std::println("Succeeds on the second attempt with exactly two network calls and one delay");
    {
        ScriptedTransport transport;
        transport.steps = {
            { .status = 429, .retryAfterSeconds = 0, .body = "slow down" },
            {
                .status    = 200,
                .sseEvents = {
                    MakeDeltaEvent(json{ { "content", "ok" } }, "stop"),
                    MakeUsageEvent(),
                },
            },
        };

        auto log = MakeLogFile();

        auto const start          = std::chrono::steady_clock::now();
        Exchange const exchange   = RunRequest(transport, log);
        auto const elapsed        = std::chrono::steady_clock::now() - start;

        ExpectEqual(transport.calls, std::size_t{ 2 }, "exactly two network calls");
        ExpectEqual(transport.delays.size(), std::size_t{ 1 }, "exactly one retry delay");
        ExpectEqual(transport.delays.at(0), std::chrono::milliseconds{ 5000 }, "Retry-After 0 is clamped up to the 5 s base backoff");
        ExpectEqual(exchange.response.content, "ok", "streamed content");
        Expect(exchange.response.reason == ResponseFinishReason::stop, "finish reason is stop");
        ExpectEqual(exchange.usage.at("total_tokens").get<int>(), 42, "reported usage");
        Expect(elapsed < std::chrono::seconds{ 1 }, "the injected delay replaced the real sleep");
    }

    std::println("Fails after the maximum attempts instead of looping");
    {
        ScriptedTransport transport;
        for (int attempt = 0; attempt < 6; ++attempt)
        {
            transport.steps.push_back(Step{ .status = 429, .body = "too many requests" });
        }

        auto log = MakeLogFile();

        Expect(Throws([&] { RunRequest(transport, log); }), "an exhausted retry budget throws");

        ExpectEqual(transport.calls, std::size_t{ 6 }, "six network calls");
        std::vector<std::chrono::milliseconds> const expectedDelays{
            std::chrono::milliseconds{ 5000 },
            std::chrono::milliseconds{ 10000 },
            std::chrono::milliseconds{ 20000 },
            std::chrono::milliseconds{ 40000 },
            std::chrono::milliseconds{ 60000 },
        };
        Expect(transport.delays == expectedDelays, "the backoff doubles from 5 s and is capped at 60 s");
    }

    std::println("Assembles the streamed text");
    {
        ScriptedTransport transport;
        transport.steps = {
            {
                .sseEvents = {
                    MakeDeltaEvent(json{ { "reasoning_content", "first line\nsecond line" } }, "notFinished"),
                    MakeDeltaEvent(json{ { "content", "Hello" } }, "notFinished"),
                    MakeDeltaEvent(json{ { "content", ", world" } }, "stop"),
                    MakeUsageEvent(),
                },
            },
        };

        auto log = MakeLogFile();

        Exchange const exchange = RunRequest(transport, log);

        ExpectEqual(exchange.response.reasoning, "first line\nsecond line", "reasoning is assembled");
        ExpectEqual(exchange.response.content, "Hello, world", "content is assembled");
        Expect(exchange.response.toolCalls.empty(), "no tool calls");
        Expect(exchange.response.reason == ResponseFinishReason::stop, "finish reason is stop");
        ExpectEqual(exchange.usage.at("total_tokens").get<int>(), 42, "reported usage");
    }

    std::println("Routes every streamed delta to the sink in order");
    {
        ScriptedTransport transport;
        transport.steps = {
            {
                .sseEvents = {
                    MakeDeltaEvent(json{ { "reasoning_content", "first line\nsecond line" } }, "notFinished"),
                    MakeDeltaEvent(json{ { "content", "Hello" } }, "notFinished"),
                    MakeDeltaEvent(json{ { "content", ", world" } }, "stop"),
                    MakeUsageEvent(),
                },
            },
        };

        auto log = MakeLogFile();

        Exchange const exchange = RunRequest(transport, log);

        // The reasoning banner, the reasoning text with every newline indented, the assistant banner with its blank
        // line, each content delta verbatim and the newline the unit emits after the request.
        std::string const expected =
            "\n\n\n-----------------------------\nreasoning>\n\n  | first line\n  | second line"
            "\n\n\n-----------------------------\nassistant>\n\n"
            "Hello"
            ", world"
            "\n";

        // What this proves is that all of that text reaches the sink and that the unit prints none of it itself. The
        // absence of a terminal write cannot be asserted here without redirecting the process's stdout.
        ExpectEqual(transport.output, expected, "every delta is routed to the sink in order");
        ExpectEqual(exchange.response.content, "Hello, world", "content is assembled");
    }

    std::println("Assembles and reports a streamed tool call");
    {
        ScriptedTransport transport;
        transport.steps = {
            {
                .sseEvents = {
                    R"({"choices":[{"index":0,"delta":{"tool_calls":[{"index":0,"id":"call_1","type":"function","function":{"name":"get_weather","arguments":"{\"city\":"}}]},"finish_reason":"notFinished"}]})",
                    R"({"choices":[{"index":0,"delta":{"tool_calls":[{"index":0,"type":"function","function":{"arguments":"\"Lima\"}"}}]},"finish_reason":"tool_calls"}]})",
                },
            },
        };

        auto log = MakeLogFile();

        Exchange const exchange = RunRequest(transport, log);

        Expect(exchange.response.reason == ResponseFinishReason::tool_calls, "finish reason is tool_calls");
        ExpectEqual(exchange.response.toolCalls.size(), std::size_t{ 1 }, "one assembled tool call");

        auto const& toolCall = exchange.response.toolCalls.at(0);
        ExpectEqual(toolCall.id, "call_1", "tool call id");
        ExpectEqual(toolCall.name, "get_weather", "tool call name");
        Expect(toolCall.arguments == json::parse(R"({"city":"Lima"})"), "arguments are the parsed JSON of the streamed fragments");
        ExpectEqual(transport.output, std::string("\nAssembled tool call: get_weather({\"city\":\"Lima\"})\n"), "the sink reports the assembled call");
    }

    std::println("All tests passed!");
    return 0;
}
