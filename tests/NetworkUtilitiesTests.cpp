
#include "NetworkUtilities.h"

#include "TestUtilities.h"

#include <iostream>
#include <print>
#include <string>
#include <vector>

int main()
{
    // Per the documented contract the value after "data:" is kept verbatim, including a leading space, so every event
    // text below starts with a space unless the data line had an empty value.
    std::println("Test CompleteEvent");
    SseFrameBatch const single = ParseSseFrames("data: hello\n\n");
    ExpectEqual(single.events.size(), std::size_t{1}, "a complete frame must yield one event");
    ExpectEqual(single.events[0], std::string{" hello\n"}, "the event text is the verbatim data value plus one newline");
    Expect(single.remainder.empty(), "a fully consumed buffer must leave no remainder");

    std::println("Test TwoFramesInOrder");
    SseFrameBatch const two = ParseSseFrames("data: one\n\ndata: two\n\n");
    ExpectEqual(two.events.size(), std::size_t{2}, "two complete frames must yield two events");
    ExpectEqual(two.events[0], std::string{" one\n"}, "the first event must come first");
    ExpectEqual(two.events[1], std::string{" two\n"}, "the second event must come second");
    Expect(two.remainder.empty(), "a fully consumed buffer must leave no remainder");

    std::println("Test PartialTrailingFrame");
    // The trailing frame has no terminating blank line, so it must be handed back untouched.
    SseFrameBatch const partialData = ParseSseFrames("data: one\n\ndata: two");
    ExpectEqual(partialData.events.size(), std::size_t{1}, "only the complete frame is an event");
    ExpectEqual(partialData.events[0], std::string{" one\n"}, "the complete frame must be reported");
    ExpectEqual(partialData.remainder, std::string{"data: two"}, "the partial frame must be returned verbatim");

    // Same, but the partial frame already holds a complete line.
    SseFrameBatch const partialLine = ParseSseFrames("data: one\n\ndata: two\n");
    ExpectEqual(partialLine.events.size(), std::size_t{1}, "a frame without a blank line is not complete");
    ExpectEqual(partialLine.events[0], std::string{" one\n"}, "the complete frame must be reported");
    ExpectEqual(partialLine.remainder, std::string{"data: two\n"}, "the partial frame must be returned verbatim");

    std::println("Test EmptyAndWhitespaceBuffers");
    SseFrameBatch const emptyBuffer = ParseSseFrames("");
    Expect(emptyBuffer.events.empty(), "an empty buffer yields no events");
    Expect(emptyBuffer.remainder.empty(), "an empty buffer leaves no remainder");

    // An empty line with no data before it is not an event.
    SseFrameBatch const blankLine = ParseSseFrames("\n");
    Expect(blankLine.events.empty(), "a blank line without a data field yields no events");
    Expect(blankLine.remainder.empty(), "a blank line is consumed and leaves an empty remainder");

    std::println("Test CommentLines");
    SseFrameBatch const withComment = ParseSseFrames(": keep-alive\ndata: x\n\n");
    ExpectEqual(withComment.events.size(), std::size_t{1}, "a comment line must not become an event");
    ExpectEqual(withComment.events[0], std::string{" x\n"}, "the data field must still be collected");
    Expect(withComment.remainder.empty(), "the whole buffer is consumed");

    // A frame that only held comments has no data, so it yields nothing.
    SseFrameBatch const commentsOnly = ParseSseFrames(": keep-alive\n\n");
    Expect(commentsOnly.events.empty(), "a comment-only frame yields no events");
    Expect(commentsOnly.remainder.empty(), "the comment-only frame is consumed");

    std::println("Test EmptyDataLine");
    SseFrameBatch const emptyData = ParseSseFrames("data:\n\n");
    ExpectEqual(emptyData.events.size(), std::size_t{1}, "an empty data line is still an event");
    ExpectEqual(emptyData.events[0], std::string{"\n"}, "an empty data value contributes a bare newline");

    SseFrameBatch const mixedData = ParseSseFrames("data:\ndata: y\n\n");
    ExpectEqual(mixedData.events.size(), std::size_t{1}, "both data lines belong to one event");
    ExpectEqual(mixedData.events[0], std::string{"\n y\n"}, "an empty value keeps its bare newline in place");

    std::println("Test MultipleDataLines");
    SseFrameBatch const joinedData = ParseSseFrames("data: a\ndata: b\n\n");
    ExpectEqual(joinedData.events.size(), std::size_t{1}, "several data lines make one event");
    ExpectEqual(joinedData.events[0], std::string{" a\n b\n"}, "data values are joined, each followed by a newline");

    std::println("Test IgnoredFields");
    // "event:", "id:" and "retry:" carry no payload for the caller here.
    SseFrameBatch const otherFields = ParseSseFrames("event: message\nid: 7\nretry: 500\ndata: z\n\n");
    ExpectEqual(otherFields.events.size(), std::size_t{1}, "only the data field forms the event");
    ExpectEqual(otherFields.events[0], std::string{" z\n"}, "the other fields must not leak into the text");

    std::println("Test CrlfFraming");
    SseFrameBatch const crlf = ParseSseFrames("data: a\r\n\r\n");
    ExpectEqual(crlf.events.size(), std::size_t{1}, "a CRLF blank line terminates the frame");
    ExpectEqual(crlf.events[0], std::string{" a\n"}, "the trailing CR must not end up in the event text");
    Expect(crlf.remainder.empty(), "the whole CRLF buffer is consumed");

    std::println("Test DoneTerminator");
    SseFrameBatch const doneOnly = ParseSseFrames("data: [DONE]\n\n");
    Expect(doneOnly.events.empty(), "the terminator frame is swallowed");
    Expect(doneOnly.remainder.empty(), "the terminator frame is consumed");

    SseFrameBatch const doneLast = ParseSseFrames("data: x\n\ndata: [DONE]\n\n");
    ExpectEqual(doneLast.events.size(), std::size_t{1}, "the terminator is dropped but earlier events survive");
    ExpectEqual(doneLast.events[0], std::string{" x\n"}, "the real event before the terminator is reported");
    Expect(doneLast.remainder.empty(), "the terminator frame is consumed");

    std::println("Test ReassemblyThroughRemainder");
    // The documented streaming usage: keep the remainder and prepend it to the next chunk.
    SseFrameBatch const firstChunk = ParseSseFrames("data: par");
    Expect(firstChunk.events.empty(), "an incomplete frame yields no event");
    ExpectEqual(firstChunk.remainder, std::string{"data: par"}, "the incomplete frame is kept as the remainder");

    SseFrameBatch const secondChunk = ParseSseFrames(firstChunk.remainder + "tial\n\n");
    ExpectEqual(secondChunk.events.size(), std::size_t{1}, "the reassembled frame is now complete");
    ExpectEqual(secondChunk.events[0], std::string{" partial\n"}, "the reassembled event text is correct");
    Expect(secondChunk.remainder.empty(), "nothing is left over after reassembly");

    // No network here: every case above only drives the pure ParseSseFrames splitter, so no httplib::Client is
    // constructed and no socket is opened. HttpGet and HttpPost stay unexercised because they build their client
    // internally, leaving no seam a test could substitute.
    std::println("All tests passed!");
    return 0;
}
