#pragma once

#include "Endpoint.h"
#include "JsonUtilities.h"
#include "LogFile.h"
#include "ModelResponse.h"
#include "NetworkUtilities.h"

#include <chrono>
#include <functional>
#include <string_view>

// One request/response exchange with the service: the normalised answer, the usage the service reported and the
// round-trip time of the request that produced the response.
struct Exchange
{
    ModelResponse                       response;
    json                                usage        = json::object(); // as the service reported it; empty when it reported none
    std::chrono::steady_clock::duration duration { 0 };                // round-trip time of the request that produced the response
};

// Exactly what HttpPost is, so the request itself is a seam.
using HttpPostFunction = std::function<HttpResult(Endpoint const&, std::string_view payloadType, std::string_view payload, std::function<void(std::string_view)> const&)>;

// The production seams: the terminal for streamed text and the real clock for a retry's wait.
void PrintStreamedText(std::string_view text);
void WaitBeforeRetry(std::chrono::milliseconds delay);

// The class this unit used to be held no state, so it is now a plain struct and a plain function. Every side effect a
// caller cannot see is a seam: `output` receives every chunk of prose the stream produces, `waitBeforeRetry` receives
// every retry's wait and `post` performs the request. Each defaults to the production behaviour, so the harness calls
// it with the endpoint, the payload and the log alone, while a test passes a buffer, a no-op and a scripted POST and
// runs the whole retry and assembly path without a network or a clock.

// Sends `payload` and returns the normalised answer, saving the request artifact and, at debug level, the raw
// response body. Throws std::runtime_error when the transport fails or the answer is malformed.
Exchange SendStreamedChatRequest(Endpoint endpoint, json const& payload, LogFile& log,
                                 std::function<void(std::string_view)> const& output                   = PrintStreamedText,
                                 std::function<void(std::chrono::milliseconds)> const& waitBeforeRetry = WaitBeforeRetry,
                                 HttpPostFunction const& post                                           = HttpPost);
