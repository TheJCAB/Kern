#include "SessionRecorder.h"
#include "TurnRecord.h"

#include "FileUtilities.h"
#include "TestUtilities.h"

#include "Tools/transcripts.h"

#include <format>
#include <print>
#include <string>
#include <vector>

namespace
{

SessionIdentity MakeIdentity()
{
    return SessionIdentity{ .id = "abc123", .parentId = "", .role = "main", .tag = "" };
}

SessionProvenance MakeProvenance()
{
    SessionProvenance provenance;
    provenance.modelName   = "test-model";
    provenance.maxTokens   = 4096;
    provenance.decoding    = json{ { "temperature", 0.2 } };
    provenance.endpoint    = Endpoint{ .host = "example.invalid" };
    return provenance;
}

SessionInputs MakeInputs()
{
    SessionInputs inputs;
    inputs.systemPrompt    = "You are a helpful test double.\nSecond line.";
    inputs.toolDefinitions = json::array({ json{ { "name", "read_file" } } });
    inputs.userPrompt      = "unused";
    return inputs;
}

std::vector<std::string> SplitLines(std::string const& text)
{
    std::vector<std::string> lines;
    std::string              current;
    for (char const c : text)
    {
        if (c == '\n')
        {
            lines.push_back(current);
            current.clear();
        }
        else
        {
            current.push_back(c);
        }
    }
    if (!current.empty())
    {
        lines.push_back(current);
    }
    return lines;
}

json ReadManifest(std::filesystem::path const& path)
{
    return json::parse(RawReadTextFile(path));
}

}  // namespace

int main()
{
    auto const directory = CreateTempDirectory("kern_session_recorder_");
    auto const manifest  = directory / "abc123_session.json";
    auto const turns     = directory / "abc123_turns.jsonl";

    std::println("Test BeginSession writes the manifest");
    {
        SessionRecorder recorder{ MakeIdentity(), MakeProvenance(), MakeInputs(), directory };
        Expect(recorder.ManifestPath() == manifest, "manifest path is derived from the id");
        Expect(!std::filesystem::exists(manifest), "the constructor does no I/O");

        json promptFiles = json::array();
        promptFiles.push_back(json{
            { "filename", "notes.txt" },
            { "content", "remember this" },
        });
        recorder.BeginSession(7, "do the thing", promptFiles);
        Expect(recorder.Enabled(), "a successful write keeps the recorder enabled");
        Expect(std::filesystem::exists(manifest), "BeginSession writes the manifest");

        auto const parsed = ReadManifest(manifest);
        ExpectEqual(parsed.at("schemaVersion").get<int>(), 5, "schema version");
        Expect(parsed.at("complete").get<bool>() == false, "the manifest starts incomplete");
        ExpectEqual(parsed.at("identity").at("id").get<std::string>(), std::string("abc123"), "identity id");
        ExpectEqual(parsed.at("provenance").at("model").get<std::string>(), std::string("test-model"), "model name");
        ExpectEqual(parsed.at("provenance").at("maxTurns").get<unsigned>(), 7u, "max turns");
        ExpectEqual(parsed.at("inputs").at("userPrompt").get<std::string>(), std::string("do the thing"), "user prompt");
        ExpectEqual(parsed.at("inputs").at("promptFiles").at(0).at("filename").get<std::string>(),
            std::string("notes.txt"), "prompt file filename");
        ExpectEqual(parsed.at("inputs").at("promptFiles").at(0).at("content").get<std::string>(),
            std::string("remember this"), "prompt file content");
        ExpectEqual(parsed.at("inputs").at("systemPrompt").get<std::string>(), MakeInputs().systemPrompt, "system prompt");
        Expect(parsed.contains("outcome"), "outcome is always present");
        Expect(parsed.at("outcome").is_object() && parsed.at("outcome").empty(), "the initial outcome is empty");
        Expect(!parsed.contains("hashes"), "no hashes are written");
        ExpectEqual(parsed.at("identity").at("sessionFile").get<std::string>(), std::string("abc123_session.json"), "session file");
        ExpectEqual(parsed.at("identity").at("turnsFile").get<std::string>(), std::string("abc123_turns.jsonl"), "turns file");
        Expect(!parsed.at("identity").contains("tag"), "an empty tag is omitted");
        Expect(!parsed.at("provenance").contains("resumedFrom"), "an empty resumedFrom is omitted");
    }

    std::println("Test BeginSession twice");
    {
        SessionRecorder recorder{ MakeIdentity(), MakeProvenance(), MakeInputs(), directory };
        recorder.BeginSession(7, "do the thing");
        recorder.BeginSession(9, "a different prompt");
        Expect(recorder.Enabled(), "a repeated BeginSession is harmless");

        auto const parsed = ReadManifest(manifest);
        Expect(parsed.at("complete").get<bool>() == false, "the manifest is still incomplete");
        ExpectEqual(parsed.at("provenance").at("maxTurns").get<unsigned>(), 7u, "the first begin wins");
        ExpectEqual(parsed.at("inputs").at("userPrompt").get<std::string>(), std::string("do the thing"), "the first prompt wins");
    }

    std::println("Test RecordUserMessage appends the prompt as its own line");
    {
        auto const     userDirectory = CreateTempDirectory("kern_session_recorder_user_");
        auto const     userTurns     = userDirectory / "abc123_turns.jsonl";
        SessionRecorder recorder{ MakeIdentity(), MakeProvenance(), MakeInputs(), userDirectory };
        recorder.BeginSession(7, "do the thing");
        recorder.RecordUserMessage("search the transcripts");
        recorder.RecordUserMessage("summarise the transcripts");
        Expect(recorder.Enabled(), "a successful user line keeps the recorder enabled");

        Expect(std::filesystem::exists(userTurns), "RecordUserMessage creates the turns file");
        auto const lines = SplitLines(RawReadTextFile(userTurns));
        ExpectEqual(lines.size(), std::size_t{ 2 }, "one line per user message");

        auto const first = json::parse(lines.at(0));
        Expect(first.is_object(), "a user line is a JSON object");
        ExpectEqual(first.at("kind").get<std::string>(), std::string("user"), "the first line is a user line");
        ExpectEqual(first.at("text").get<std::string>(), std::string("search the transcripts"), "the first prompt is recorded");
        Expect(!first.contains("promptFiles"), "an empty promptFiles array is omitted");

        auto const second = json::parse(lines.at(1));
        Expect(second.is_object(), "the second user line is a JSON object");
        ExpectEqual(second.at("kind").get<std::string>(), std::string("user"), "the second line is a user line");
        ExpectEqual(second.at("text").get<std::string>(), std::string("summarise the transcripts"), "the second prompt is recorded in order");

        recorder.RecordUserMessage("read notes.txt", json::array({ json{ { "filename", "notes.txt" } } }));
        auto const withFiles = json::parse(SplitLines(RawReadTextFile(userTurns)).back());
        ExpectEqual(withFiles.at("text").get<std::string>(), std::string("read notes.txt"), "the third prompt is recorded");
        Expect(withFiles.at("promptFiles").is_array(), "a non-empty promptFiles array is written");
        ExpectEqual(withFiles.at("promptFiles").size(), std::size_t{ 1 }, "the prompt file is kept");
        ExpectEqual(withFiles.at("promptFiles").at(0).at("filename").get<std::string>(), std::string("notes.txt"), "the prompt file name is kept");
    }

    std::println("Test RecordCompaction appends the removed call ids");
    {
        auto const     compactDirectory = CreateTempDirectory("kern_session_recorder_compact_");
        auto const     compactTurns     = compactDirectory / "abc123_turns.jsonl";
        SessionRecorder compactRecorder{ MakeIdentity(), MakeProvenance(), MakeInputs(), compactDirectory };
        compactRecorder.BeginSession(7, "do the thing");

        json removedCallIds = json::array();
        removedCallIds.push_back("call_1");
        removedCallIds.push_back("call_2");
        compactRecorder.RecordCompaction(removedCallIds);

        Expect(compactRecorder.Enabled(), "a successful compact line keeps the recorder enabled");
        Expect(std::filesystem::exists(compactTurns), "RecordCompaction creates the turns file");

        auto const compactLines = SplitLines(RawReadTextFile(compactTurns));
        ExpectEqual(compactLines.size(), std::size_t{ 1 }, "one line per compaction");

        auto const parsed = json::parse(compactLines.at(0));
        Expect(parsed.is_object(), "a compact line is a JSON object");
        ExpectEqual(parsed.at("kind").get<std::string>(), std::string("compact"), "the line is a compact line");
        Expect(parsed.at("removedCallIds").is_array(), "the removed call ids are an array");
        Expect(parsed.at("removedCallIds") == removedCallIds, "the removed call ids are kept in order");
    }

    std::println("Test a disabled recorder writes no compact line");
    {
        auto const     disabledDirectory = CreateTempDirectory("kern_session_recorder_compact_off_");
        auto const     disabledTurns     = disabledDirectory / "abc123_turns.jsonl";
        SessionRecorder disabledRecorder{ MakeIdentity(), MakeProvenance(), MakeInputs(), disabledDirectory, false };
        disabledRecorder.RecordCompaction(json::array({ "call_1" }));

        Expect(!disabledRecorder.Enabled(), "the recorder stays disabled");
        Expect(!std::filesystem::exists(disabledTurns), "a disabled recorder writes no compact line");
    }

    std::println("Test RecordTurn appends one line per turn");
    {
        SessionRecorder recorder{ MakeIdentity(), MakeProvenance(), MakeInputs(), directory };
        recorder.BeginSession(7, "do the thing");
        recorder.RecordTurn(json{ { "index", 1 }, { "usage", { { "prompt_tokens", 2 }, { "completion_tokens", 3 } } } });
        recorder.RecordTurn(json{ { "index", 2 } });
        recorder.RecordTurn(json{ { "index", 3 } });

        Expect(std::filesystem::exists(turns), "RecordTurn creates the turns file");
        auto const lines = SplitLines(RawReadTextFile(turns));
        ExpectEqual(lines.size(), std::size_t{ 3 }, "three lines were appended");

        int expectedIndex = 1;
        for (auto const& line : lines)
        {
            Expect(!line.empty(), "no empty line is written");
            auto const parsed = json::parse(line);
            ExpectEqual(parsed.at("index").get<int>(), expectedIndex, "turns keep their order");
            ++expectedIndex;
        }

        auto const first = json::parse(lines.front());
        ExpectEqual(first.at("promptTokens").get<unsigned>(), 2u, "usage is normalised on the way out");
        ExpectEqual(first.at("totalTokens").get<unsigned>(), 5u, "the total is summed when absent");
    }

    std::println("Test NormaliseTokenUsage");
    {
        json canonical = json::parse(R"({"usage":{"prompt_tokens":11,"completion_tokens":5,"total_tokens":16}})");
        SessionRecorder::NormaliseTokenUsage(canonical);
        ExpectEqual(canonical.at("promptTokens").get<unsigned>(), 11u, "prompt tokens");
        ExpectEqual(canonical.at("completionTokens").get<unsigned>(), 5u, "completion tokens");
        ExpectEqual(canonical.at("totalTokens").get<unsigned>(), 16u, "total tokens");

        json alternative = json::parse(R"({"usage":{"prompt_eval_count":3,"eval_count":4}})");
        SessionRecorder::NormaliseTokenUsage(alternative);
        ExpectEqual(alternative.at("promptTokens").get<unsigned>(), 3u, "prompt_eval_count is a prompt count");
        ExpectEqual(alternative.at("completionTokens").get<unsigned>(), 4u, "eval_count is a completion count");
        ExpectEqual(alternative.at("totalTokens").get<unsigned>(), 7u, "the total is the sum when both are known");

        json withoutUsage = json::parse(R"({"index":9})");
        auto const before = withoutUsage;
        SessionRecorder::NormaliseTokenUsage(withoutUsage);
        Expect(withoutUsage == before, "a turn without usage is untouched");
        Expect(!withoutUsage.contains("promptTokens"), "no token key is invented");

        json wrongType = json::parse(R"({"usage":"not an object"})");
        SessionRecorder::NormaliseTokenUsage(wrongType);
        Expect(!wrongType.contains("promptTokens"), "a non-object usage yields no prompt count");
        Expect(!wrongType.contains("completionTokens"), "a non-object usage yields no completion count");
        Expect(!wrongType.contains("totalTokens"), "a non-object usage yields no total");

        Expect(!SessionRecorder::ReadTokenCount(json{ { "prompt_tokens", "eleven" } }, "prompt_tokens").has_value(),
               "a string count is rejected");
        Expect(!SessionRecorder::ReadTokenCount(json{ { "prompt_tokens", -1 } }, "prompt_tokens").has_value(),
               "a negative count is rejected");
    }

    std::println("Test EndSession completes the manifest");
    {
        SessionRecorder recorder{ MakeIdentity(), MakeProvenance(), MakeInputs(), directory };
        recorder.BeginSession(7, "do the thing");
        recorder.EndSession(json{ { "ok", true }, { "turnsUsed", 2 } });
        Expect(recorder.Enabled(), "a successful rewrite keeps the recorder enabled");

        auto const parsed = ReadManifest(manifest);
        Expect(parsed.at("complete").get<bool>() == true, "the manifest is complete");
        Expect(parsed.at("outcome").at("ok").get<bool>() == true, "the outcome is recorded");
        ExpectEqual(parsed.at("outcome").at("turnsUsed").get<int>(), 2, "the whole outcome object is preserved");
        ExpectEqual(parsed.at("schemaVersion").get<int>(), 5, "the schema version is preserved");
        ExpectEqual(parsed.at("identity").at("id").get<std::string>(), std::string("abc123"), "the identity is preserved");
        ExpectEqual(parsed.at("provenance").at("model").get<std::string>(), std::string("test-model"), "the model is preserved");
        ExpectEqual(parsed.at("provenance").at("maxTurns").get<unsigned>(), 7u, "the turn budget is preserved");
        ExpectEqual(parsed.at("inputs").at("systemPrompt").get<std::string>(), MakeInputs().systemPrompt, "the system prompt is preserved");
        ExpectEqual(parsed.at("inputs").at("userPrompt").get<std::string>(), std::string("do the thing"), "the user prompt is preserved");
        Expect(!std::filesystem::exists(manifest.string() + ".tmp"), "no temporary file is left behind");
    }

    std::println("Test a resumed session records the session it continued");
    {
        SessionProvenance resumedProvenance = MakeProvenance();
        resumedProvenance.resumedFrom       = "abc123";

        SessionRecorder recorder{ MakeIdentity(), resumedProvenance, MakeInputs(), directory };
        recorder.BeginSession(7, "keep going");
        recorder.EndSession(json{ { "ok", true }, { "turnsUsed", 1 } });

        auto const parsed = ReadManifest(manifest);
        ExpectEqual(parsed.at("provenance").at("resumedFrom").get<std::string>(), std::string("abc123"), "the continued session is recorded");
    }

    std::println("Test a failed write disables the recorder");
    {
        auto const blocker = directory / "blocker";
        RawWriteTextFile(blocker, "not a directory");

        SessionRecorder recorder{ MakeIdentity(), MakeProvenance(), MakeInputs(), blocker / "nested" };
        Expect(recorder.Enabled(), "the recorder starts enabled");
        recorder.BeginSession(3, "do the thing");
        Expect(!recorder.Enabled(), "a failed manifest write disables the recorder");
        Expect(!std::filesystem::exists(recorder.ManifestPath()), "the manifest was not written");

        recorder.RecordTurn(json{ { "index", 1 } });
        recorder.EndSession(json{ { "ok", false } });
        Expect(!recorder.Enabled(), "the recorder stays disabled");
    }
    std::println("Test a successful write keeps the recorder enabled");
    {
        SessionRecorder recorder{ MakeIdentity(), MakeProvenance(), MakeInputs(), directory };
        recorder.BeginSession(7, "do the thing");
        Expect(recorder.Enabled(), "the recorder stays enabled after a successful manifest write");
        recorder.RecordTurn(json{ { "index", 1 } });
        Expect(recorder.Enabled(), "the recorder stays enabled after a successful turn append");
        recorder.EndSession(json{ { "ok", true } });
        Expect(recorder.Enabled(), "the recorder stays enabled after a successful final manifest write");
    }

    std::println("Test the transcripts tool searches a recorded session");
    {
        auto const toolDirectory = CreateTempDirectory("kern_transcript_search_");

        SessionRecorder recorder{ MakeIdentity(), MakeProvenance(), MakeInputs(), toolDirectory };
        recorder.BeginSession(7, "do the thing");
        recorder.RecordUserMessage("a distinctive user prompt about wombats");

        std::string const longResultMarker = "END-OF-LONG-RESULT";
        std::string const longResult       = std::string(2500 - longResultMarker.size(), 'x') + longResultMarker;

        // The turn is written on destruction, so it must go out of scope before the search runs.
        {
            TurnRecord turn{ recorder, 1 };
            turn.SetAssistantText("A distinctive assistant answer about burrow layouts.");
            turn.SetReasoning("A distinctive reasoning about the digging habits of marsupials.");
            turn.AddToolResult("read_file", longResult);
        }

        // Whether a match on one JSON path of a line of the given kind was returned.
        auto const hasMatch = [](json const& matches, std::string const& path, std::string const& kind)
        {
            for (json const& match : matches)
            {
                if (match.at("path").get<std::string>() == path && match.at("kind").get<std::string>() == kind)
                {
                    return true;
                }
            }
            return false;
        };

        ToolsRuntimeContext const toolContext{ .sessionDirectory = toolDirectory };
        // The session records itself, so the recorder's own id is the caller id the tool is dispatched with.
        std::string const callerId = MakeIdentity().id;
        json const        result   = transcripts.callTool(json{ { "pattern", "wombat" } }, toolContext, callerId);
        Expect(result.at("ok").get<bool>(), "a search of a recorded session succeeds");
        Expect(result.at("errorCode").is_null(), "a successful search reports no error code");
        Expect(result.at("returned").get<std::size_t>() >= 1, "the recorded prompt is found");
        for (json const& match : result.at("matches"))
        {
            ExpectEqual(match.at("session").get<std::string>(), std::string("abc123"), "a match names its session");
            ExpectEqual(match.at("file").get<std::string>(), std::string("abc123_turns.jsonl"), "a match names its turns file");
        }
        Expect(hasMatch(result.at("matches"), std::string("text"), std::string("user")), "the user prompt line is searchable");

        json const turnsOnly = transcripts.callTool(json{ { "pattern", "wombat" }, { "kind", "turn" } }, toolContext, callerId);
        ExpectEqual(turnsOnly.at("returned").get<std::size_t>(), std::size_t{ 0 }, "the kind filter excludes the user line");

        std::string const reasoningPattern = "A distinctive reasoning about the digging habits of marsupials.";
        json const        reasoningResult  = transcripts.callTool(json{ { "pattern", reasoningPattern } }, toolContext, callerId);
        Expect(hasMatch(reasoningResult.at("matches"), std::string("reasoning"), std::string("turn")), "the reasoning is searchable");

        json const toolResultSearch = transcripts.callTool(json{ { "pattern", "END-OF-LONG-RESULT" } }, toolContext, callerId);
        bool       foundToolResult  = false;
        for (json const& match : toolResultSearch.at("matches"))
        {
            std::string const path = match.at("path").get<std::string>();
            if (match.at("kind").get<std::string>() == "turn" && path.starts_with("toolResults[") && path.ends_with("].result"))
            {
                foundToolResult = true;
            }
        }
        Expect(foundToolResult, "the long tool result is stored in full and is searchable");

        json const badPattern = transcripts.callTool(json{ { "pattern", "(" } }, toolContext, callerId);
        Expect(!badPattern.at("ok").get<bool>(), "an invalid regular expression fails the search");
        ExpectEqual(badPattern.at("errorCode").get<std::string>(), std::string("invalid_pattern"), "an invalid pattern is reported");

        json const emptyPattern = transcripts.callTool(json{ { "pattern", "" } }, toolContext, callerId);
        Expect(!emptyPattern.at("ok").get<bool>(), "an empty pattern fails the search");
        ExpectEqual(emptyPattern.at("errorCode").get<std::string>(), std::string("invalid_argument"), "an empty pattern is reported");

        json const missingDirectory = transcripts.callTool(json{ { "pattern", "wombat" }, { "directory", (toolDirectory / "missing").string() } },
                                                           toolContext, callerId);
        Expect(!missingDirectory.at("ok").get<bool>(), "a missing directory fails the search");
        ExpectEqual(missingDirectory.at("errorCode").get<std::string>(), std::string("directory_not_found"), "a missing directory is reported");
    }

    std::println("All tests passed!");
    return 0;
}
