#include "SessionReplay.h"
#include "SessionRecorder.h"

#include "Conversation.h"

#include "FileUtilities.h"
#include "TestUtilities.h"

#include <algorithm>
#include <filesystem>
#include <print>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace
{

std::string ManifestFileName(std::string const& id)
{
    return id + "_session.json";
}

std::string TurnsFileName(std::string const& id)
{
    return id + "_turns.jsonl";
}

// A manifest shaped exactly as SessionRecorder writes it, so the replay is exercised against the real layout. The
// recorder omits `provenance.resumedFrom` unless the run continued an earlier session, and so does this.
json MakeManifest(std::string const& userPrompt, json promptFiles, std::string const& model, std::string const& resumedFrom = "")
{
    json provenance = json{
        { "buildId", "test build" },
        { "model", model },
        { "decoding", json::object() },
        { "maxTokens", 4096 },
        { "maxTurns", 7 },
    };
    if (!resumedFrom.empty())
    {
        provenance["resumedFrom"] = resumedFrom;
    }

    return json{
        { "schemaVersion", SessionTranscriptSchemaVersion },
        { "complete", false },
        { "identity", json{
              { "id", "abc123" },
              { "role", "main" },
              { "parentId", "" },
              { "sessionFile", "abc123_session.json" },
              { "turnsFile", "abc123_turns.jsonl" },
          } },
        { "provenance", std::move(provenance) },
        { "inputs", json{
              { "systemPrompt", "You are a test double." },
              { "toolDefinitions", json::array() },
              { "userPrompt", userPrompt },
              { "promptFiles", promptFiles },
          } },
        { "outcome", json::object() },
    };
}

void WriteManifest(std::filesystem::path const& directory, std::string const& id, json const& manifest)
{
    RawWriteTextFile(directory / ManifestFileName(id), manifest.dump(2));
}

// The turn file is written verbatim, because several cases need a trailing newline that is absent or a last line that
// was cut in half.
void WriteTurns(std::filesystem::path const& directory, std::string const& id, std::string_view content)
{
    RawWriteTextFile(directory / TurnsFileName(id), content);
}

json MakePromptFilesJson()
{
    return json::array({ json{ { "filename", "notes.txt" }, { "content", "remember this" } } });
}

std::string const UserLine = R"({"kind":"user","text":"do the thing","promptFiles":[{"filename":"notes.txt","content":"remember this"}]})";

// The message `UserLine` replays to, so a case that checks the oldest message of a chain does not have to rebuild it.
std::string UserMessageContent()
{
    std::vector<PromptFile> const promptFiles{ PromptFile{ .filename = "notes.txt", .content = "remember this" } };
    return MakePromptMessage("do the thing", promptFiles).content;
}

std::string const ToolCallTurnLine =
    R"({"kind":"turn","turn":1,"assistantText":"let me look","reasoning":"thinking","toolCalls":[{"id":"call_1","name":"read_file","arguments":{"path":"a.txt"}}],"toolResults":[{"tool":"read_file","result":"file text","resultLength":9}],"finishReason":"tool_calls","usage":{"prompt_tokens":10},"responseMs":12.5})";

std::string const AnswerTurnLine = R"({"kind":"turn","turn":2,"assistantText":"done","reasoning":"","toolCalls":[],"toolResults":[],"finishReason":"stop"})";

// True when one of the warnings contains `needle`, which lets a case assert the phrasing it cares about without
// freezing the whole sentence.
bool WarnedAbout(ReplayedSession const& session, std::string_view const needle)
{
    return std::ranges::any_of(session.warnings,
                               [needle](std::string const& warning) { return warning.contains(needle); });
}

std::vector<std::string> RolesOf(std::vector<ConversationMessage> const& history)
{
    std::vector<std::string> roles;
    roles.reserve(history.size());
    for (ConversationMessage const& message : history)
    {
        roles.push_back(message.role);
    }
    return roles;
}

// One call to the stateless note tool, as a case that builds a history by hand asks for it.
ToolCall NoteCall(std::string id, json arguments)
{
    return ToolCall{ .id = std::move(id), .name = "note", .arguments = std::move(arguments) };
}

// The note ids the history still asks the note tool to keep, in the order they are asked for, so that a case can assert
std::vector<std::string> NotedIdsOf(std::vector<ConversationMessage> const& history)
{
    std::vector<std::string> ids;
    for (ConversationMessage const& message : history)
    {
        for (json const& toolCall : message.toolCalls)
        {
            if (!toolCall.is_object() || !toolCall.contains("function"))
            {
                continue;
            }
            json const& function = toolCall.at("function");
            if (!function.is_object() || function.value("name", std::string{}) != "note" || !function.contains("arguments")
                || !function.at("arguments").is_string())
            {
                continue;
            }

            json const arguments = json::parse(function.at("arguments").get<std::string>(), nullptr, false);
            if (arguments.is_object() && arguments.contains("id") && arguments.at("id").is_string())
            {
                ids.push_back(arguments.at("id").get<std::string>());
            }
        }
    }
    return ids;
}

// The ids of the tool results the history still carries, so that a case can assert which answers survive a replay.
std::vector<std::string> ToolResultIdsOf(std::vector<ConversationMessage> const& history)
{
    std::vector<std::string> ids;
    for (ConversationMessage const& message : history)
    {
        if (!message.toolCallId.empty())
        {
            ids.push_back(message.toolCallId);
        }
    }
    return ids;
}

}  // namespace

int main()
{
    std::println("Test a well-formed session replays in order");
    {
        auto const directory = CreateTempDirectory("kern_session_replay_ok_");
        WriteManifest(directory, "abc123", MakeManifest("do the thing", MakePromptFilesJson(), "test-model"));
        WriteTurns(directory, "abc123", UserLine + "\n" + ToolCallTurnLine + "\n" + AnswerTurnLine + "\n");

        ReplayedSession const session = LoadRecordedSession(directory, "abc123");

        Expect(session.manifestRead, "the manifest was read");
        Expect(session.turnsFileRead, "the turn file was read");
        ExpectEqual(session.sessionId, std::string("abc123"), "the session id is echoed");
        ExpectEqual(session.turnsReplayed, std::size_t{ 2 }, "two turns were replayed");
        ExpectEqual(session.userMessagesReplayed, std::size_t{ 1 }, "one user message was replayed");
        ExpectEqual(session.linesSkipped, std::size_t{ 0 }, "nothing was skipped");
        Expect(session.warnings.empty(), "a well-formed session warns about nothing");

        ExpectEqual(session.userPrompt, std::string("do the thing"), "the user prompt comes from the manifest");
        ExpectEqual(session.modelName, std::string("test-model"), "the model comes from the manifest provenance");
        Expect(session.promptFiles == MakePromptFilesJson(), "the prompt files come from the manifest");

        Expect(RolesOf(session.history) == std::vector<std::string>{ "user", "assistant", "tool", "assistant" },
               "the roles come back in the order the model saw them");

        // The user message must be what the live session built, prompt files and all.
        std::vector<PromptFile> const expectedFiles{ PromptFile{ .filename = "notes.txt", .content = "remember this" } };
        ExpectEqual(session.history.at(0).content, MakePromptMessage("do the thing", expectedFiles).content,
                    "the user message is rebuilt byte for byte");

        ExpectEqual(session.history.at(1).content, std::string("let me look"), "the assistant text is kept");
        ExpectEqual(session.history.at(1).toolCalls.size(), std::size_t{ 1 }, "the requested call is kept");
        ExpectEqual(session.history.at(1).toolCalls.at(0).at("id").get<std::string>(), std::string("call_1"), "the call id is kept");
        ExpectEqual(session.history.at(1).toolCalls.at(0).at("function").at("arguments").get<std::string>(),
                    json{ { "path", "a.txt" } }.dump(), "the arguments are re-serialised as JSON text");

        ExpectEqual(session.history.at(2).toolCallId, std::string("call_1"), "the result answers the call");
        ExpectEqual(session.history.at(2).content, MakeToolResultMessage("call_1", "file text").content,
                    "the result message is rebuilt byte for byte");

        ExpectEqual(session.history.at(3).content, std::string("done"), "the final answer is kept");
        Expect(session.history.at(3).toolCalls.empty(), "a plain answer requests nothing");
    }

    std::println("Test error results and empty results");
    {
        auto const directory = CreateTempDirectory("kern_session_replay_results_");
        WriteManifest(directory, "abc123", MakeManifest("go", json::array(), "test-model"));

        // Two calls, one answered with an error and one with nothing at all.
        std::string const line =
            R"({"kind":"turn","turn":1,"toolCalls":[{"id":"call_1","name":"read_file","arguments":{}},{"id":"call_2","name":"build","arguments":"{}"}],"toolResults":[{"tool":"read_file","error":"boom","resultLength":0},{"tool":"build","resultLength":0}]})";
        WriteTurns(directory, "abc123", line + "\n");

        ReplayedSession const session = LoadRecordedSession(directory, "abc123");

        ExpectEqual(session.history.size(), std::size_t{ 3 }, "one request and two results");
        ExpectEqual(session.history.at(1).toolCallId, std::string("call_1"), "the first result answers the first call");
        ExpectEqual(session.history.at(1).content, MakeToolResultMessage("call_1", "error: boom").content,
                    "an error result is prefixed");
        ExpectEqual(session.history.at(2).toolCallId, std::string("call_2"), "the second result answers the second call");
        ExpectEqual(session.history.at(2).content, MakeToolResultMessage("call_2", "").content,
                    "a result with neither value replays as an empty result");
        ExpectEqual(session.turnsReplayed, std::size_t{ 1 }, "the turn was replayed");
        ExpectEqual(session.linesSkipped, std::size_t{ 0 }, "nothing was skipped");
    }

    std::println("Test a truncated final line is dropped");
    {
        auto const directory = CreateTempDirectory("kern_session_replay_torn_");
        WriteManifest(directory, "abc123", MakeManifest("do the thing", MakePromptFilesJson(), "test-model"));
        // The write stopped in the middle of the last line, which therefore has no trailing newline either.
        WriteTurns(directory, "abc123", UserLine + "\n" + ToolCallTurnLine + "\n" + R"({"kind":"turn","turn":2,"assistantTe)");

        ReplayedSession const session = LoadRecordedSession(directory, "abc123");

        ExpectEqual(session.linesSkipped, std::size_t{ 1 }, "the torn line was skipped");
        ExpectEqual(session.turnsReplayed, std::size_t{ 1 }, "the completed turn survives");
        ExpectEqual(session.userMessagesReplayed, std::size_t{ 1 }, "the user message survives");
        Expect(RolesOf(session.history) == std::vector<std::string>{ "user", "assistant", "tool" }, "the earlier turns survive");
        Expect(WarnedAbout(session, "incomplete"), "the torn line is described as incomplete");
    }

    std::println("Test a final line without a trailing newline still parses");
    {
        auto const directory = CreateTempDirectory("kern_session_replay_nonewline_");
        WriteManifest(directory, "abc123", MakeManifest("do the thing", MakePromptFilesJson(), "test-model"));
        WriteTurns(directory, "abc123", UserLine + "\n" + ToolCallTurnLine + "\n" + AnswerTurnLine);

        ReplayedSession const session = LoadRecordedSession(directory, "abc123");

        ExpectEqual(session.linesSkipped, std::size_t{ 0 }, "a complete last line is not skipped");
        ExpectEqual(session.turnsReplayed, std::size_t{ 2 }, "the last turn is kept");
        ExpectEqual(session.history.size(), std::size_t{ 4 }, "the whole history is kept");
        ExpectEqual(session.history.back().content, std::string("done"), "the last answer is kept");
        Expect(WarnedAbout(session, "does not end with a newline"), "the missing newline is reported");
    }

    std::println("Test a missing turn file returns an empty history");
    {
        auto const directory = CreateTempDirectory("kern_session_replay_noturns_");
        WriteManifest(directory, "abc123", MakeManifest("do the thing", MakePromptFilesJson(), "test-model"));

        ReplayedSession const session = LoadRecordedSession(directory, "abc123");

        Expect(session.manifestRead, "the manifest was still read");
        Expect(!session.turnsFileRead, "the turn file was not read");
        Expect(session.history.empty(), "there is no history to replay");
        ExpectEqual(session.turnsReplayed, std::size_t{ 0 }, "no turn was replayed");
        ExpectEqual(session.userPrompt, std::string("do the thing"), "the manifest still supplies the prompt");
        Expect(!session.warnings.empty(), "the missing turn file is reported");
    }

    std::println("Test a missing and a garbage manifest still leave the turn file");
    {
        auto const directory = CreateTempDirectory("kern_session_replay_nomanifest_");
        WriteTurns(directory, "abc123", UserLine + "\n" + AnswerTurnLine + "\n");

        ReplayedSession const missing = LoadRecordedSession(directory, "abc123");
        Expect(!missing.manifestRead, "there was no manifest to read");
        Expect(missing.turnsFileRead, "the turn file was still read");
        ExpectEqual(missing.history.size(), std::size_t{ 2 }, "the history comes from the turn file alone");
        ExpectEqual(missing.userPrompt, std::string(""), "an unknown prompt is empty");
        ExpectEqual(missing.modelName, std::string(""), "an unknown model is empty");
        Expect(missing.promptFiles == json::array(), "unknown prompt files are an empty array");
        Expect(!missing.warnings.empty(), "the missing manifest is reported");

        RawWriteTextFile(directory / ManifestFileName("abc123"), "this is not json at all");
        ReplayedSession const garbage = LoadRecordedSession(directory, "abc123");
        Expect(!garbage.manifestRead, "an unparseable manifest is not read");
        ExpectEqual(garbage.history.size(), std::size_t{ 2 }, "the history still comes from the turn file");
        Expect(!garbage.warnings.empty(), "the unparseable manifest is reported");

        RawWriteTextFile(directory / ManifestFileName("abc123"), "[1, 2, 3]");
        ReplayedSession const wrongShape = LoadRecordedSession(directory, "abc123");
        Expect(!wrongShape.manifestRead, "a manifest that is not an object is not read");
        ExpectEqual(wrongShape.history.size(), std::size_t{ 2 }, "the history is unaffected by the manifest shape");
    }

    std::println("Test an unanswered tool request at the end is dropped");
    {
        auto const directory = CreateTempDirectory("kern_session_replay_unanswered_");
        WriteManifest(directory, "abc123", MakeManifest("do the thing", MakePromptFilesJson(), "test-model"));

        std::string const dangling =
            R"({"kind":"turn","turn":2,"assistantText":"calling again","toolCalls":[{"id":"call_2","name":"build","arguments":{}}],"finishReason":"tool_calls"})";
        WriteTurns(directory, "abc123", UserLine + "\n" + ToolCallTurnLine + "\n" + dangling + "\n");

        ReplayedSession const session = LoadRecordedSession(directory, "abc123");

        Expect(RolesOf(session.history) == std::vector<std::string>{ "user", "assistant", "tool" },
               "the unanswered request is gone and the answered turn survives");
        ExpectEqual(session.history.back().toolCallId, std::string("call_1"), "the history ends with the answer that exists");
        Expect(WarnedAbout(session, "never answered"), "the dropped request is reported");

        // A request answered by only some of its results is equally unacceptable to the endpoint.
        std::string const partiallyAnswered =
            R"({"kind":"turn","turn":2,"toolCalls":[{"id":"call_2","name":"build","arguments":{}},{"id":"call_3","name":"build","arguments":{}}],"toolResults":[{"tool":"build","result":"ok","resultLength":2}]})";
        WriteTurns(directory, "abc123", UserLine + "\n" + ToolCallTurnLine + "\n" + partiallyAnswered + "\n");

        ReplayedSession const partial = LoadRecordedSession(directory, "abc123");
        Expect(RolesOf(partial.history) == std::vector<std::string>{ "user", "assistant", "tool" },
               "a half-answered request is dropped with its partial results");

        // A request that is fully answered must never be touched.
        std::string const answered =
            R"({"kind":"turn","turn":2,"assistantText":"done","toolCalls":[{"id":"call_2","name":"build","arguments":{}}],"toolResults":[{"tool":"build","result":"ok","resultLength":2}]})";
        WriteTurns(directory, "abc123", UserLine + "\n" + ToolCallTurnLine + "\n" + answered + "\n");

        ReplayedSession const complete = LoadRecordedSession(directory, "abc123");
        Expect(RolesOf(complete.history) == std::vector<std::string>{ "user", "assistant", "tool", "assistant", "tool" },
               "an answered request is kept");
    }

    std::println("Test a bad line in the middle costs only that line");
    {
        auto const directory = CreateTempDirectory("kern_session_replay_badline_");
        WriteManifest(directory, "abc123", MakeManifest("do the thing", MakePromptFilesJson(), "test-model"));
        // An empty line, an unknown kind and a user line without text, then a good turn.
        WriteTurns(directory, "abc123",
                   UserLine + "\n"
                   + "\n"
                   + R"({"kind":"mystery","text":"who am I"})" + "\n"
                   + R"({"kind":"user","promptFiles":[]})" + "\n"
                   + AnswerTurnLine + "\n");

        ReplayedSession const session = LoadRecordedSession(directory, "abc123");

        ExpectEqual(session.linesSkipped, std::size_t{ 3 }, "every unusable line is counted once");
        ExpectEqual(session.userMessagesReplayed, std::size_t{ 1 }, "the good user line was replayed");
        ExpectEqual(session.turnsReplayed, std::size_t{ 1 }, "the following turn was replayed");
        Expect(RolesOf(session.history) == std::vector<std::string>{ "user", "assistant" }, "the good lines replay in order");
        Expect(WarnedAbout(session, "line 2"), "the empty line is named by its line number");
        Expect(WarnedAbout(session, "unknown kind"), "an unknown kind is reported as such");
        Expect(WarnedAbout(session, "line 4"), "the textless user line is named by its line number");
    }

    std::println("Test a compaction line removes the calls it names");
    {
        auto const directory = CreateTempDirectory("kern_session_replay_compact_");
        WriteManifest(directory, "abc123", MakeManifest("do the thing", MakePromptFilesJson(), "test-model"));

        // One turn asks for two calls; the compaction removes only the second, and a later turn must survive it.
        std::string const twoCalls =
            R"({"kind":"turn","turn":1,"assistantText":"let me look","toolCalls":[{"id":"call_1","name":"read_file","arguments":{"path":"a.txt"}},{"id":"call_2","name":"build","arguments":{}}],"toolResults":[{"tool":"read_file","result":"file text"},{"tool":"build","result":"ok"}]})";
        std::string const compaction = R"({"kind":"compact","removedCallIds":["call_2"]})";
        WriteTurns(directory, "abc123", UserLine + "\n" + twoCalls + "\n" + compaction + "\n" + AnswerTurnLine + "\n");

        ReplayedSession const session = LoadRecordedSession(directory, "abc123");

        Expect(RolesOf(session.history) == std::vector<std::string>{ "user", "assistant", "tool", "assistant" },
               "the removed request and its result are gone and the other call stays");
        ExpectEqual(session.history.at(1).toolCalls.size(), std::size_t{ 1 }, "the unrelated call is kept");
        ExpectEqual(session.history.at(1).toolCalls.at(0).at("id").get<std::string>(), std::string("call_1"),
                    "the kept call is the one that was not removed");
        ExpectEqual(session.history.at(2).toolCallId, std::string("call_1"), "the kept call keeps its result");
        ExpectEqual(session.history.at(3).content, std::string("done"), "the following turn is intact");
        ExpectEqual(session.linesSkipped, std::size_t{ 0 }, "a compaction line is not skipped");
        Expect(session.warnings.empty(), "a compaction that applies warns about nothing");

        // A request whose every call is removed and which said nothing of its own leaves no message behind.
        std::string const silentCalls =
            R"({"kind":"turn","turn":1,"toolCalls":[{"id":"call_1","name":"read_file","arguments":{}},{"id":"call_2","name":"build","arguments":{}}],"toolResults":[{"tool":"read_file","result":"file text"},{"tool":"build","result":"ok"}]})";
        std::string const removeBoth = R"({"kind":"compact","removedCallIds":["call_1","call_2"]})";
        WriteTurns(directory, "abc123", UserLine + "\n" + silentCalls + "\n" + removeBoth + "\n" + AnswerTurnLine + "\n");

        ReplayedSession const emptied = LoadRecordedSession(directory, "abc123");
        Expect(RolesOf(emptied.history) == std::vector<std::string>{ "user", "assistant" },
               "an assistant message left with no calls and no text is dropped with its results");
        ExpectEqual(emptied.history.at(1).content, std::string("done"), "the following turn is intact");
    }

    std::println("Test a compaction line without removedCallIds is skipped");
    {
        auto const directory = CreateTempDirectory("kern_session_replay_compactbad_");
        WriteManifest(directory, "abc123", MakeManifest("do the thing", MakePromptFilesJson(), "test-model"));
        WriteTurns(directory, "abc123", UserLine + "\n" + R"({"kind":"compact"})" + "\n" + ToolCallTurnLine + "\n");

        ReplayedSession const session = LoadRecordedSession(directory, "abc123");

        ExpectEqual(session.linesSkipped, std::size_t{ 1 }, "the unusable compaction line is counted as skipped");
        Expect(WarnedAbout(session, "line 2"), "the skipped compaction line is named by its line number");
        Expect(WarnedAbout(session, "removedCallIds"), "the missing member is named");
        Expect(RolesOf(session.history) == std::vector<std::string>{ "user", "assistant", "tool" },
               "the rest of the history survives");
        ExpectEqual(session.turnsReplayed, std::size_t{ 1 }, "the following turn is still replayed");
    }

    std::println("Test a compaction line is not counted as a turn");
    {
        auto const directory = CreateTempDirectory("kern_session_replay_compactcount_");
        WriteManifest(directory, "abc123", MakeManifest("do the thing", MakePromptFilesJson(), "test-model"));
        WriteTurns(directory, "abc123",
                   UserLine + "\n" + ToolCallTurnLine + "\n" + R"({"kind":"compact","removedCallIds":["call_1"]})" + "\n");

        ReplayedSession const session = LoadRecordedSession(directory, "abc123");

        ExpectEqual(session.turnsReplayed, std::size_t{ 1 }, "the compaction adds no turn");
        ExpectEqual(session.userMessagesReplayed, std::size_t{ 1 }, "the compaction adds no user message");
        ExpectEqual(session.linesSkipped, std::size_t{ 0 }, "the compaction line is not skipped");
        Expect(RolesOf(session.history) == std::vector<std::string>{ "user", "assistant" },
               "the compacted call and its result are gone and the assistant text stays");
        ExpectEqual(session.history.at(1).content, std::string("let me look"), "the assistant text is kept");
        Expect(session.history.at(1).toolCalls.empty(), "the compacted request is gone");
    }

    std::println("Test ListRecordedSessionIds enumerates the directory");
    {
        auto const directory = CreateTempDirectory("kern_session_replay_list_");
        WriteManifest(directory, "zzz999", MakeManifest("second", json::array(), "test-model"));
        WriteManifest(directory, "abc123", MakeManifest("first", json::array(), "test-model"));
        WriteTurns(directory, "abc123", UserLine + "\n");
        RawWriteTextFile(directory / "notes.txt", "not a session");
        RawWriteTextFile(directory / "abc123_manifest.json.bak", "not a manifest name");

        std::vector<std::string> const ids = ListRecordedSessionIds(directory);
        Expect(ids == std::vector<std::string>{ "abc123", "zzz999" }, "only manifest files contribute an id, sorted");

        Expect(ListRecordedSessionIds(directory / "missing").empty(), "a missing directory lists no session");
    }

    std::println("Test a tool call without a recorded id still gets a usable id");
    {
        auto const directory = CreateTempDirectory("kern_session_replay_noid_");
        WriteManifest(directory, "abc123", MakeManifest("do the thing", json::array(), "test-model"));

        std::string const line =
            R"({"kind":"turn","turn":1,"assistantText":"let me look","toolCalls":[{"name":"read_file","arguments":{"path":"a.txt"}}],"toolResults":[{"tool":"read_file","result":"file text","resultLength":9}]})";
        WriteTurns(directory, "abc123", line + "\n");

        ReplayedSession const session = LoadRecordedSession(directory, "abc123");

        Expect(RolesOf(session.history) == std::vector<std::string>{ "assistant", "tool" },
               "a call without an id is still replayed");
        std::string const callId = session.history.at(0).toolCalls.at(0).at("id").get<std::string>();
        Expect(!callId.empty(), "a call without a recorded id gets a non-empty id");
        ExpectEqual(session.history.at(1).toolCallId, callId, "the result answers the id the call was given");
        Expect(!session.history.at(1).toolCallId.empty(), "the result id is non-empty");
        ExpectEqual(session.linesSkipped, std::size_t{ 0 }, "nothing was skipped");
    }

    std::println("Test an empty and a whitespace-only recorded id get a usable id");
    {
        auto const directory = CreateTempDirectory("kern_session_replay_blankid_");
        WriteManifest(directory, "abc123", MakeManifest("do the thing", json::array(), "test-model"));

        std::string const emptyId =
            R"({"kind":"turn","turn":1,"toolCalls":[{"id":"","name":"read_file","arguments":{}}],"toolResults":[{"tool":"read_file","result":"file text"}]})";
        WriteTurns(directory, "abc123", emptyId + "\n");

        ReplayedSession const empty = LoadRecordedSession(directory, "abc123");
        ExpectEqual(empty.history.size(), std::size_t{ 2 }, "an empty id does not cost the turn");
        std::string const emptyCallId = empty.history.at(0).toolCalls.at(0).at("id").get<std::string>();
        Expect(!emptyCallId.empty(), "an empty recorded id is replaced by a non-empty one");
        ExpectEqual(empty.history.at(1).toolCallId, emptyCallId, "the result answers the replacement id");

        std::string const spacesId =
            R"({"kind":"turn","turn":1,"toolCalls":[{"id":"   ","name":"read_file","arguments":{}}],"toolResults":[{"tool":"read_file","result":"file text"}]})";
        WriteTurns(directory, "abc123", spacesId + "\n");

        ReplayedSession const spaces = LoadRecordedSession(directory, "abc123");
        ExpectEqual(spaces.history.size(), std::size_t{ 2 }, "a whitespace-only id does not cost the turn");
        std::string const spacesCallId = spaces.history.at(0).toolCalls.at(0).at("id").get<std::string>();
        Expect(!spacesCallId.empty(), "a whitespace-only recorded id is replaced by a non-empty one");
        ExpectEqual(spaces.history.at(1).toolCallId, spacesCallId, "the result answers the replacement id");
    }

    std::println("Test two calls sharing a recorded id are replayed as distinct calls");
    {
        auto const directory = CreateTempDirectory("kern_session_replay_dupid_");
        WriteManifest(directory, "abc123", MakeManifest("do the thing", json::array(), "test-model"));

        std::string const line =
            R"({"kind":"turn","turn":1,"toolCalls":[{"id":"call_1","name":"read_file","arguments":{}},{"id":"call_1","name":"build","arguments":{}}],"toolResults":[{"tool":"read_file","result":"file text"},{"tool":"build","result":"ok"}]})";
        WriteTurns(directory, "abc123", line + "\n");

        ReplayedSession const session = LoadRecordedSession(directory, "abc123");

        ExpectEqual(session.history.size(), std::size_t{ 3 }, "the request and both results replay");
        ExpectEqual(session.history.at(0).toolCalls.size(), std::size_t{ 2 }, "both calls are kept");
        std::string const firstId  = session.history.at(0).toolCalls.at(0).at("id").get<std::string>();
        std::string const secondId = session.history.at(0).toolCalls.at(1).at("id").get<std::string>();
        Expect(!firstId.empty() && !secondId.empty(), "both replayed ids are non-empty");
        Expect(firstId != secondId, "a duplicated recorded id is replaced so the calls stay distinct");
        ExpectEqual(session.history.at(1).toolCallId, firstId, "the first result answers the first call");
        ExpectEqual(session.history.at(2).toolCallId, secondId, "the second result answers the second call");
    }

    std::println("Test calls without an id in different turn lines get different ids");
    {
        auto const directory = CreateTempDirectory("kern_session_replay_noidlines_");
        WriteManifest(directory, "abc123", MakeManifest("do the thing", json::array(), "test-model"));

        std::string const first =
            R"({"kind":"turn","turn":1,"toolCalls":[{"name":"read_file","arguments":{}}],"toolResults":[{"tool":"read_file","result":"file text"}]})";
        std::string const second =
            R"({"kind":"turn","turn":2,"toolCalls":[{"name":"build","arguments":{}}],"toolResults":[{"tool":"build","result":"ok"}]})";
        WriteTurns(directory, "abc123", first + "\n" + second + "\n");

        ReplayedSession const session = LoadRecordedSession(directory, "abc123");

        Expect(RolesOf(session.history) == std::vector<std::string>{ "assistant", "tool", "assistant", "tool" },
               "both turns replay");
        std::string const firstId  = session.history.at(0).toolCalls.at(0).at("id").get<std::string>();
        std::string const secondId = session.history.at(2).toolCalls.at(0).at("id").get<std::string>();
        Expect(!firstId.empty() && !secondId.empty(), "both generated ids are non-empty");
        Expect(firstId != secondId, "the ids of two turns do not collide");
        ExpectEqual(session.history.at(1).toolCallId, firstId, "the first result answers the first call");
        ExpectEqual(session.history.at(3).toolCallId, secondId, "the second result answers the second call");
    }

    std::println("Test a good recorded id is preserved verbatim");
    {
        auto const directory = CreateTempDirectory("kern_session_replay_goodid_");
        WriteManifest(directory, "abc123", MakeManifest("do the thing", json::array(), "test-model"));

        std::string const line =
            R"({"kind":"turn","turn":1,"toolCalls":[{"id":"call_abc123","name":"read_file","arguments":{}}],"toolResults":[{"tool":"read_file","result":"file text"}]})";
        WriteTurns(directory, "abc123", line + "\n");

        ReplayedSession const session = LoadRecordedSession(directory, "abc123");

        ExpectEqual(session.history.at(0).toolCalls.at(0).at("id").get<std::string>(), std::string("call_abc123"),
                    "a unique recorded id is not rewritten");
        ExpectEqual(session.history.at(1).toolCallId, std::string("call_abc123"), "the result keeps the recorded id");
    }

    std::println("Test a session that continued an earlier one replays both");
    {
        auto const directory = CreateTempDirectory("kern_session_replay_chain2_");

        // The earlier session ends with a complete answer, so nothing about it needs repairing.
        WriteManifest(directory, "first1", MakeManifest("first prompt", json::array(), "test-model"));
        WriteTurns(directory, "first1", UserLine + "\n" + AnswerTurnLine + "\n");

        WriteManifest(directory, "second2", MakeManifest("second prompt", json::array(), "test-model", "first1"));
        WriteTurns(directory, "second2", std::string{ R"({"kind":"user","text":"carry on"})" } + "\n" + ToolCallTurnLine + "\n");

        ReplayedSession const session = LoadRecordedSession(directory, "second2");

        ExpectEqual(session.sessionId, std::string("second2"), "the id asked for is echoed");
        Expect(session.sessionChain == std::vector<std::string>{ "second2", "first1" }, "the chain runs newest first");
        ExpectEqual(session.history.size(), std::size_t{ 5 }, "both sessions contribute their messages");

        ExpectEqual(session.history.at(0).content, UserMessageContent(), "the oldest session's user message comes first");
        ExpectEqual(session.history.at(1).content, std::string("done"), "the oldest session's answer follows its prompt");
        ExpectEqual(session.history.at(2).content, std::string("carry on"), "the newer session's user message comes third");
        ExpectEqual(session.history.at(3).content, std::string("let me look"), "the newer session's turn follows");
        ExpectEqual(session.history.at(4).toolCallId, std::string("call_1"), "the newest message comes last");

        ExpectEqual(session.turnsReplayed, std::size_t{ 2 }, "the turns of both sessions are summed");
        ExpectEqual(session.userMessagesReplayed, std::size_t{ 2 }, "the user messages of both sessions are summed");
        Expect(WarnedAbout(session, "assembled from 2 recorded sessions"), "the assembly is described");
        Expect(WarnedAbout(session, "continued first1"), "the continued session is named");
    }

    std::println("Test three continued sessions replay oldest first");
    {
        auto const directory = CreateTempDirectory("kern_session_replay_chain3_");

        WriteManifest(directory, "oldest", MakeManifest("one", json::array(), "test-model"));
        WriteTurns(directory, "oldest", UserLine + "\n");

        WriteManifest(directory, "middle", MakeManifest("two", json::array(), "test-model", "oldest"));
        WriteTurns(directory, "middle", std::string{ R"({"kind":"user","text":"middle words"})" } + "\n");

        WriteManifest(directory, "newest", MakeManifest("three", json::array(), "test-model", "middle"));
        WriteTurns(directory, "newest", std::string{ R"({"kind":"user","text":"newest words"})" } + "\n" + AnswerTurnLine + "\n");
        ReplayedSession const session = LoadRecordedSession(directory, "newest");

        Expect(session.sessionChain == std::vector<std::string>{ "newest", "middle", "oldest" }, "every link is listed newest first");
        ExpectEqual(session.history.size(), std::size_t{ 4 }, "every session contributes its history");
        ExpectEqual(session.history.front().content, UserMessageContent(), "the oldest message comes first");
        ExpectEqual(session.history.at(1).content, std::string("middle words"), "the middle session comes next");
        ExpectEqual(session.history.at(2).content, std::string("newest words"), "the newest session comes last");
        ExpectEqual(session.history.back().content, std::string("done"), "the newest answer is the final message");
        ExpectEqual(session.userMessagesReplayed, std::size_t{ 3 }, "all three user messages are replayed");
        Expect(WarnedAbout(session, "assembled from 3 recorded sessions"), "the length of the chain is reported");
    }
    std::println("Test a chain of eight continued sessions loads completely");
    {
        auto const directory = CreateTempDirectory("kern_session_replay_chain8_");

        // Eight links, each continuing the previous, so the chain is longer than a few links and no ceiling may cut it short.
        std::string previousId;
        for (std::size_t index = 0; index < 8; ++index)
        {
            std::string const id = "link" + std::to_string(index);
            WriteManifest(directory, id, MakeManifest("prompt " + id, json::array(), "test-model", previousId));
            WriteTurns(directory, id, "{\"kind\":\"user\",\"text\":\"words from " + id + "\"}\n");
            previousId = id;
        }

        ReplayedSession const session = LoadRecordedSession(directory, "link7");

        ExpectEqual(session.sessionChain.size(), std::size_t{ 8 }, "every link of the chain is followed");
        ExpectEqual(session.sessionChain.front(), std::string("link7"), "the chain starts at the session asked for");
        ExpectEqual(session.sessionChain.back(), std::string("link0"), "the chain reaches the oldest session");
        ExpectEqual(session.history.size(), std::size_t{ 8 }, "all eight sessions contribute their message");
        ExpectEqual(session.userMessagesReplayed, std::size_t{ 8 }, "all eight user messages are replayed");
        for (std::size_t index = 0; index < session.history.size(); ++index)
        {
            ExpectEqual(session.history.at(index).content, "words from link" + std::to_string(index),
                        "the messages come oldest first");
        }
        Expect(WarnedAbout(session, "assembled from 8 recorded sessions"), "the length of the chain is reported");
        Expect(!WarnedAbout(session, "links, so only the newest"), "no link ceiling cuts the chain");
    }

    std::println("Test a broken link keeps the history it could read");
    {
        auto const directory = CreateTempDirectory("kern_session_replay_chainbroken_");

        WriteManifest(directory, "second2", MakeManifest("second prompt", json::array(), "test-model", "gone99"));
        WriteTurns(directory, "second2", UserLine + "\n" + AnswerTurnLine + "\n");

        ReplayedSession const session = LoadRecordedSession(directory, "second2");

        Expect(session.sessionChain == std::vector<std::string>{ "second2" }, "an unfollowable parent is not part of the chain");
        Expect(RolesOf(session.history) == std::vector<std::string>{ "user", "assistant" }, "the child history is still returned");
        Expect(WarnedAbout(session, "gone99"), "the warning names the missing session");
        Expect(WarnedAbout(session, "not in this directory"), "the warning says why the earlier part is missing");
        ExpectEqual(session.turnsReplayed, std::size_t{ 1 }, "the child's counters survive");
    }

    std::println("Test a cycle of continued sessions terminates");
    {
        auto const directory = CreateTempDirectory("kern_session_replay_chainloop_");

        WriteManifest(directory, "alpha1", MakeManifest("alpha prompt", json::array(), "test-model", "beta22"));
        WriteTurns(directory, "alpha1", UserLine + "\n");

        WriteManifest(directory, "beta22", MakeManifest("beta prompt", json::array(), "test-model", "alpha1"));
        WriteTurns(directory, "beta22", AnswerTurnLine + "\n");

        ReplayedSession const session = LoadRecordedSession(directory, "alpha1");

        ExpectEqual(session.sessionChain.size(), std::size_t{ 2 }, "the walk stops where the chain repeats");
        ExpectEqual(session.history.size(), std::size_t{ 2 }, "both histories are kept once");
        ExpectEqual(session.history.at(0).content, std::string("done"), "the session named as continued comes first");
        ExpectEqual(session.history.at(1).content, UserMessageContent(), "the session asked for comes last");
        Expect(WarnedAbout(session, "loops"), "the loop is reported");
    }

    std::println("Test a session with no parent has a chain of one");
    {
        auto const directory = CreateTempDirectory("kern_session_replay_chainnone_");
        WriteManifest(directory, "abc123", MakeManifest("do the thing", MakePromptFilesJson(), "test-model"));
        WriteTurns(directory, "abc123", UserLine + "\n" + ToolCallTurnLine + "\n" + AnswerTurnLine + "\n");

        ReplayedSession const session = LoadRecordedSession(directory, "abc123");

        Expect(session.sessionChain == std::vector<std::string>{ "abc123" }, "one id means one file");
        Expect(RolesOf(session.history) == std::vector<std::string>{ "user", "assistant", "tool", "assistant" },
               "the history is unchanged by the chain");
        ExpectEqual(session.turnsReplayed, std::size_t{ 2 }, "the counters are unchanged");
        Expect(!WarnedAbout(session, "assembled from"), "a single file is not described as assembled");
    }

    std::println("Test a retired note leaves the replayed conversation");
    {
        auto const directory = CreateTempDirectory("kern_session_replay_retire_");
        WriteManifest(directory, "abc123", MakeManifest("do the thing", json::array(), "test-model"));

        // Turn 1 notes two thoughts; turn 2 retires the second one by id.
        std::string const notes =
            R"({"kind":"turn","turn":1,"toolCalls":[{"id":"call_1","name":"note","arguments":{"id":"keep","text":"the build is fixed"}},{"id":"call_2","name":"note","arguments":{"id":"drop","text":"the build is broken"}}],"toolResults":[{"tool":"note","result":"kept"},{"tool":"note","result":"kept"}]})";
        std::string const retire =
            R"({"kind":"turn","turn":2,"toolCalls":[{"id":"call_3","name":"note","arguments":{"obsolete":"drop","text":"it was fixed"}}],"toolResults":[{"tool":"note","result":"recorded"}]})";
        WriteTurns(directory, "abc123", UserLine + "\n" + notes + "\n" + retire + "\n");

        ReplayedSession const session = LoadRecordedSession(directory, "abc123");

        Expect(NotedIdsOf(session.history) == std::vector<std::string>{ "keep" }, "only the note that was not retired is left");
        Expect(ToolResultIdsOf(session.history) == std::vector<std::string>{ "call_1", "call_3" },
               "the retired note's result is gone and the retiring call's result stays");
        Expect(RolesOf(session.history) == std::vector<std::string>{ "user", "assistant", "tool", "assistant", "tool" },
               "the assistant message that carried both notes is kept for the call that survives");
        ExpectEqual(session.history.at(1).toolCalls.size(), std::size_t{ 1 }, "only the retired entry came out of the message");
        ExpectEqual(session.turnsReplayed, std::size_t{ 2 }, "retiring a note is not a repair and adds no turn");
        Expect(session.warnings.empty(), "retiring a note warns about nothing");
    }

    std::println("Test a retired note whose arguments were recorded as JSON text");
    {
        auto const directory = CreateTempDirectory("kern_session_replay_retiretext_");
        WriteManifest(directory, "abc123", MakeManifest("do the thing", json::array(), "test-model"));

        // The writer that kept the exact text the model produced stores the arguments as a string; the same rule applies.
        std::string const notes =
            R"({"kind":"turn","turn":1,"assistantText":"noting","toolCalls":[{"id":"call_1","name":"note","arguments":"{\"id\":\"keep\",\"text\":\"the build is fixed\"}"},{"id":"call_2","name":"note","arguments":"{\"id\":\"drop\",\"text\":\"the build is broken\"}"}],"toolResults":[{"tool":"note","result":"kept"},{"tool":"note","result":"kept"}]})";
        std::string const retire =
            R"({"kind":"turn","turn":2,"toolCalls":[{"id":"call_3","name":"note","arguments":"{\"obsolete\":\"drop\"}"}],"toolResults":[{"tool":"note","result":"recorded"}]})";
        WriteTurns(directory, "abc123", UserLine + "\n" + notes + "\n" + retire + "\n");

        ReplayedSession const session = LoadRecordedSession(directory, "abc123");

        Expect(NotedIdsOf(session.history) == std::vector<std::string>{ "keep" },
               "a note recorded as JSON text is retired just the same");
        Expect(ToolResultIdsOf(session.history) == std::vector<std::string>{ "call_1", "call_3" },
               "the result of the retired note is gone in both argument shapes");
        ExpectEqual(session.history.at(1).content, std::string("noting"), "the assistant text of the first turn stays");
        ExpectEqual(session.turnsReplayed, std::size_t{ 2 }, "the turn count is unchanged");
        Expect(session.warnings.empty(), "the JSON text shape warns about nothing");
    }

    std::println("Test a note retired in the same turn that created it");
    {
        auto const directory = CreateTempDirectory("kern_session_replay_retiresame_");
        WriteManifest(directory, "abc123", MakeManifest("do the thing", json::array(), "test-model"));

        std::string const both =
            R"({"kind":"turn","turn":1,"toolCalls":[{"id":"call_1","name":"note","arguments":{"id":"temp","text":"a passing thought"}},{"id":"call_2","name":"note","arguments":{"obsolete":"temp","text":"it no longer applies"}}],"toolResults":[{"tool":"note","result":"kept"},{"tool":"note","result":"recorded"}]})";
        WriteTurns(directory, "abc123", UserLine + "\n" + both + "\n");

        ReplayedSession const session = LoadRecordedSession(directory, "abc123");

        Expect(NotedIdsOf(session.history).empty(), "no note survives its own turn once it is retired there");
        Expect(ToolResultIdsOf(session.history) == std::vector<std::string>{ "call_2" },
               "the retiring call's request and result survive and the retired one's result does not");
        Expect(RolesOf(session.history) == std::vector<std::string>{ "user", "assistant", "tool" },
               "the message stays for the retiring call and no empty husk is left");
        ExpectEqual(session.history.at(1).toolCalls.size(), std::size_t{ 1 }, "the retiring call is the one that is left");
        ExpectEqual(session.warnings.size(), std::size_t{ 0 }, "a note retired in its own turn is normal operation");
    }

    std::println("Test a note that is never retired survives a replay unchanged");
    {
        auto const directory = CreateTempDirectory("kern_session_replay_retirenone_");
        WriteManifest(directory, "abc123", MakeManifest("do the thing", json::array(), "test-model"));

        std::string const notes =
            R"({"kind":"turn","turn":1,"toolCalls":[{"id":"call_1","name":"note","arguments":{"id":"keep","text":"the build is fixed"}}],"toolResults":[{"tool":"note","result":"kept"}]})";
        WriteTurns(directory, "abc123", UserLine + "\n" + notes + "\n" + AnswerTurnLine + "\n");

        ReplayedSession const session = LoadRecordedSession(directory, "abc123");

        Expect(NotedIdsOf(session.history) == std::vector<std::string>{ "keep" }, "the live note is still there");
        Expect(ToolResultIdsOf(session.history) == std::vector<std::string>{ "call_1" }, "its result is still there");
        Expect(RolesOf(session.history) == std::vector<std::string>{ "user", "assistant", "tool", "assistant" },
               "nothing else is touched");
        ExpectEqual(session.turnsReplayed, std::size_t{ 2 }, "the turn count is unchanged");
        Expect(session.warnings.empty(), "a note that is not retired warns about nothing");
    }

    std::println("Test RetireNote removes the note call and its result");
    {
        std::vector<ToolCall> const calls{ NoteCall("call_1", json{ { "id", "resume-plan" }, { "text", "carry on" } }) };
        std::vector<ConversationMessage>  history{ MakeAssistantToolCallsMessage("", calls) };
        history.push_back(MakeToolResultMessage("call_1", R"({"ok":true})"));
        ExpectEqual(history.size(), std::size_t{ 2 }, "the history starts with the request and its result");

        Expect(RetireNote(history, "resume-plan"), "retiring a note that is in the history reports a removal");
        Expect(history.empty(), "both the note call and the result that answered it are gone");
    }

    std::println("Test RetireNote leaves an unknown id alone");
    {
        std::vector<ToolCall> const calls{ NoteCall("call_1", json{ { "id", "resume-plan" }, { "text", "carry on" } }) };
        std::vector<ConversationMessage>  history{ MakeAssistantToolCallsMessage("", calls) };
        history.push_back(MakeToolResultMessage("call_1", R"({"ok":true})"));

        Expect(!RetireNote(history, "some-other-note"), "an unknown id reports nothing removed");
        ExpectEqual(history.size(), std::size_t{ 2 }, "an unknown id changes nothing");
        ExpectEqual(history.at(0).toolCalls.size(), std::size_t{ 1 }, "the note call is untouched");
        ExpectEqual(history.at(1).toolCallId, std::string("call_1"), "the result is untouched");
    }

    std::println("Test RetireNote strips only the noted call from a message with two");
    {
        std::vector<ToolCall> const calls{ NoteCall("call_1", json{ { "id", "keep" }, { "text", "still true" } }),
                                           NoteCall("call_2", json{ { "id", "drop" }, { "text", "no longer true" } }) };
        std::vector<ConversationMessage>  history{ MakeAssistantToolCallsMessage("noting", calls) };
        history.push_back(MakeToolResultMessage("call_1", R"({"ok":true})"));
        history.push_back(MakeToolResultMessage("call_2", R"({"ok":true})"));

        Expect(RetireNote(history, "drop"), "the noted call is found");
        ExpectEqual(history.size(), std::size_t{ 2 }, "the message survives on its own content, and the retired call's result is gone");
        ExpectEqual(history.at(0).toolCalls.size(), std::size_t{ 1 }, "only one entry came out of the message");
        ExpectEqual(history.at(0).toolCalls.at(0).at("id").get<std::string>(), std::string("call_1"), "the other call is kept");
        ExpectEqual(history.at(1).toolCallId, std::string("call_1"), "the kept call keeps its result");
    }

    std::println("Test RetireNote ignores arguments that are not valid JSON");
    {
        std::vector<ToolCall> const calls{ NoteCall("call_1", json{ { "id", "resume-plan" }, { "text", "carry on" } }) };
        std::vector<ConversationMessage>  history{ MakeAssistantToolCallsMessage("", calls) };
        history.push_back(MakeToolResultMessage("call_1", R"({"ok":true})"));
        history.at(0).toolCalls.at(0)["function"]["arguments"] = "this is not json at all";

        Expect(!RetireNote(history, "resume-plan"), "a malformed argument matches nothing and does not throw");
        ExpectEqual(history.size(), std::size_t{ 2 }, "a malformed argument changes nothing");
        ExpectEqual(history.at(0).toolCalls.size(), std::size_t{ 1 }, "the call is untouched");
    }

    std::println("All tests passed!");
    return 0;
}
