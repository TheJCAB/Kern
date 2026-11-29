#pragma once

#include "Endpoint.h"

#include <functional>
#include <string>
#include <string_view>
#include <vector>

struct HttpResult
{
    int         status = 0;  // 0 if no response was received
    std::string error;       // transport-level failure (connection, TLS, timeout...); empty if a response arrived
    std::string body;        // the complete raw response body, with the API key redacted
    int         retryAfterSeconds = 0; // from the Retry-After header, if the server sent one in seconds

    bool IsSuccess() const { return error.empty() && status >= 200 && status < 300; }
};

// The complete SSE events found in a buffer, plus the bytes that were not consumed.
struct SseFrameBatch
{
    std::vector<std::string> events;   // complete events, in the order they arrived in the buffer
    std::string remainder;             // unconsumed trailing bytes, to be prepended to the next chunk
};

// Pure SSE frame splitter: no I/O, no logging, no network, so a test can drive it directly.
//
// An event is complete when the byte after its last field line is an empty line ("\n" or "\r\n"). Each event's text is
// the concatenation of its "data:" field values, in order, each followed by a single '\n'; the text after "data:" is
// kept verbatim, including a leading space. ":..." comment lines are ignored, as are all other fields ("event:", "id:",
// "retry:"). A frame that only had comment lines therefore yields no event, and a "data:" line with an empty value
// contributes a bare '\n' (so a frame holding one empty data line yields one event whose text is "\n").
// A frame whose text starts with "[DONE]" (at offset 0 or 1) is the stream terminator: it is swallowed and yields no
// event. A partial trailing frame produces no event and is returned verbatim in `remainder`, so the caller must keep it
// and re-parse it together with the next chunk.
SseFrameBatch ParseSseFrames(std::string_view buffered);

// Both functions below reach the real network: they resolve the host, open a socket and speak HTTP themselves, and the
// only seam a test could substitute for is the transport type `HttpPostFunction` declared in "ChatTransport.h". Their
// behaviour against a live server is therefore not unit-tested.

// Throws only if the request is refused before being sent; otherwise failures are reported in the result.
HttpResult HttpGet(Endpoint const& endpoint);

// Posts `payload` as `payloadType` and streams Server-Sent Events out through `sseCallback` as they arrive.
//
// Three facts the signature does not show:
//  - `sseCallback` is invoked once per complete SSE event, while the response is still being received, and therefore
//    before the status or success of the request is known; a call says nothing about whether the request will succeed.
//  - `sseCallback` receives the event text (joined "data:" fields, newline-terminated) and may consume it freely, but it
//    runs on the streaming path: it must be cheap, must not throw, and must not call HttpPost re-entrantly.
//  - The callback may run again with the same events if the body is replayed because a caller retried the request, so it
//    must be safe to invoke more than once with identical content.
//
// A non-empty `HttpResult::body` holds the whole raw response body (API key redacted) even when the callback already saw
// its events, and a failed request can still have delivered events before failing; the return value is the outcome of
// the request as a whole, not a second copy of the event stream.
HttpResult HttpPost(Endpoint const& endpoint, std::string_view payloadType, std::string_view payload, std::function<void(std::string_view)> const& sseCallback);
