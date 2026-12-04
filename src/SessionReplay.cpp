#include "SessionReplay.h"

#include "Conversation.h"
#include "ToolUtilities.h"

#include <algorithm>
#include <fstream>
#include <format>
#include <iterator>
#include <set>
#include <string>
#include <vector>

namespace
{

// The two artifacts the recorder writes, named after the session they belong to.
constexpr std::string_view ManifestFileSuffix = "_session.json";
constexpr std::string_view TurnsFileSuffix    = "_turns.jsonl";

// The string member `key` of `object`, or an empty string when the object does not have it or it is not a string.
std::string ReadStringMember(json const& object, char const* const key)
{
    if (!object.is_object())
    {
        return {};
    }

    auto const value = object.find(key);
    if (value == object.end() || !value->is_string())
    {
        return {};
    }
    return value->get<std::string>();
}

// The text a recorded JSON value stands for: a string as it is, and any other value as the compact JSON text it was
// almost certainly parsed out of on the way in.
std::string TextOf(json const& value)
{
    if (value.is_null())
    {
        return {};
    }
    if (value.is_string())
    {
        return value.get<std::string>();
    }
    return value.dump();
}

// A recorded call id that is absent or blank cannot be replayed as it stands and one already used by this same
// history cannot be replayed as a distinct call, so both are replaced by an id derived from the turn and the
// position of the call, which is deterministic, unique and never collides with an id the record already uses.
std::string ReplayToolCallId(std::string_view recordedId, std::size_t lineNumber, std::size_t callIndex, std::set<std::string>& usedIds)
{
    constexpr std::string_view Whitespace = " \t\n\r\f\v";

    if (std::size_t const first = recordedId.find_first_not_of(Whitespace); first != std::string_view::npos)
    {
        std::size_t const last = recordedId.find_last_not_of(Whitespace);
        std::string const trimmed{ recordedId.substr(first, last - first + 1) };
        if (usedIds.insert(trimmed).second)
        {
            return trimmed;
        }
    }

    std::string const base = std::format("replay-{}-{}", lineNumber, callIndex);
    std::string       id   = base;
    for (std::size_t suffix = 1; usedIds.contains(id); ++suffix)
    {
        id = std::format("{}-{}", base, suffix);
    }
    usedIds.insert(id);
    return id;
}

// One requested call as the turn line recorded it: `arguments` is stored as a JSON value, but a writer that kept
// the exact text the model produced stores it as a string, so both shapes are accepted.
ToolCall ReadToolCall(json const& entry, std::size_t lineNumber, std::size_t callIndex, std::set<std::string>& usedIds)
{
    ToolCall call;
    call.id   = ReplayToolCallId(ReadStringMember(entry, "id"), lineNumber, callIndex, usedIds);
    call.name = ReadStringMember(entry, "name");

    auto const arguments = entry.find("arguments");
    if (arguments == entry.end() || arguments->is_null())
    {
        call.arguments = json::object();
    }
    else if (arguments->is_string())
    {
        json const reparsed = json::parse(arguments->get<std::string>(), nullptr, false);
        call.arguments      = reparsed.is_discarded() ? json{ arguments->get<std::string>() } : reparsed;
    }
    else
    {
        call.arguments = *arguments;
    }
    return call;
}

// The obsolete id a replayed note call carries, or an empty string when the call is not a note or names none. The
// recorded arguments may be a JSON value or the JSON text the model produced, so both shapes are read here.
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

// What a replay of one file did to the history, so that the caller can count what was dropped without threading a
// counter through every helper.
struct TurnFileProgress
{
    std::size_t linesSkipped = 0;
    std::size_t turns        = 0;
    std::size_t userMessages = 0;

    // The tool call ids the history built so far already uses, so that a replayed id is unique across the whole
    // history and not only within one line.
    std::set<std::string> usedIds;
};

// True when the last byte of the file is a newline. An empty or unreadable file reports true: there is no last line
// that could have been cut short.
bool EndsWithNewline(std::filesystem::path const& path)
{
    std::ifstream file{ path, std::ios::binary };
    if (!file.is_open())
    {
        return true;
    }

    file.seekg(0, std::ios::end);
    if (static_cast<std::streamoff>(file.tellg()) <= 0)
    {
        return true;
    }

    file.seekg(-1, std::ios::end);
    char lastByte = '\0';
    file.get(lastByte);
    return lastByte == '\n';
}

// The prompt files of a user line, in the shape BuildPromptFilesJson writes them. Entries that cannot be read are
// reported for the line as a whole, so that the prompt itself still replays.
std::vector<PromptFile> ReadPromptFiles(json const& line, std::size_t& dropped)
{
    std::vector<PromptFile> promptFiles;
    auto const recorded = line.find("promptFiles");
    if (recorded == line.end())
    {
        return promptFiles;
    }
    if (!recorded->is_array())
    {
        ++dropped;
        return promptFiles;
    }

    for (json const& entry : *recorded)
    {
        if (!entry.is_object() || !entry.contains("filename") || !entry.at("filename").is_string()
            || !entry.contains("content") || !entry.at("content").is_string())
        {
            ++dropped;
            continue;
        }
        promptFiles.push_back(PromptFile{ .filename = entry.at("filename").get<std::string>(),
                                          .content  = entry.at("content").get<std::string>() });
    }
    return promptFiles;
}

// The manifest contributes the prompt, its files and the model; anything missing or malformed leaves the defaults in
// place, because the turn file remains the only source of history. `resumedFrom` receives the id of the session this
// one continued, which is empty when the manifest names none, so that the caller can follow the chain.
void ReadManifest(std::filesystem::path const& manifestPath, ReplayedSession& session, std::string& resumedFrom)
{
    std::ifstream file{ manifestPath };
    if (!file.is_open())
    {
        session.warnings.push_back(std::format("the manifest of session {} is missing, so its prompt and model are unknown",
                                               session.sessionId));
        return;
    }

    std::string const text{ std::istreambuf_iterator<char>{ file }, std::istreambuf_iterator<char>{} };
    json const        parsed = json::parse(text, nullptr, false);
    if (parsed.is_discarded() || !parsed.is_object())
    {
        session.warnings.push_back(std::format("the manifest of session {} is unreadable, so its prompt and model are unknown",
                                               session.sessionId));
        return;
    }

    if (auto const provenance = parsed.find("provenance"); provenance != parsed.end() && provenance->is_object())
    {
        session.modelName = ReadStringMember(*provenance, "model");
        resumedFrom       = ReadStringMember(*provenance, "resumedFrom");
    }

    if (auto const inputs = parsed.find("inputs"); inputs != parsed.end() && inputs->is_object())
    {
        session.userPrompt = ReadStringMember(*inputs, "userPrompt");
        if (auto const promptFiles = inputs->find("promptFiles"); promptFiles != inputs->end() && promptFiles->is_array())
        {
            session.promptFiles = *promptFiles;
        }
    }

    session.manifestRead = true;
}

void ReplayUserLine(json const& line, std::size_t const lineNumber, ReplayedSession& session, TurnFileProgress& progress)
{
    auto const text = line.find("text");
    if (text == line.end() || !text->is_string())
    {
        ++progress.linesSkipped;
        session.warnings.push_back(std::format("line {} of the turn file is a user line without text and was dropped", lineNumber));
        return;
    }

    std::size_t             dropped = 0;
    std::vector<PromptFile> promptFiles = ReadPromptFiles(line, dropped);
    if (dropped != 0)
    {
        session.warnings.push_back(std::format("line {} of the turn file has {} prompt file entries that could not be read; "
                                               "the prompt replays without them",
                                               lineNumber, dropped));
    }

    session.history.push_back(MakePromptMessage(text->get<std::string>(), promptFiles));
    ++progress.userMessages;
}

void ReplayTurnLine(json const& line, std::size_t const lineNumber, ReplayedSession& session, TurnFileProgress& progress)
{
    std::string           const assistantText = ReadStringMember(line, "assistantText");
    std::vector<ToolCall>       toolCalls;

    std::size_t callsMalformed = 0;
    if (auto const recorded = line.find("toolCalls"); recorded != line.end() && !recorded->is_null())
    {
        if (!recorded->is_array())
        {
            ++callsMalformed;
        }
        else
        {
            for (json const& entry : *recorded)
            {
                if (!entry.is_object())
                {
                    ++callsMalformed;
                    continue;
                }
                toolCalls.push_back(ReadToolCall(entry, lineNumber, toolCalls.size(), progress.usedIds));
            }
        }
    }

    if (callsMalformed != 0)
    {
        session.warnings.push_back(std::format("line {} of the turn file has {} tool calls that could not be read and were dropped",
                                               lineNumber, callsMalformed));
    }

    // The assistant message comes first, because a tool result may only answer a call the model can see.
    if (!toolCalls.empty())
    {
        session.history.push_back(MakeAssistantToolCallsMessage(assistantText, toolCalls));
    }
    else if (!assistantText.empty())
    {
        session.history.push_back(ConversationMessage{ .role = "assistant", .content = assistantText });
    }

    // Results answer the calls of this line by position, so a torn line pairs what it can and the rest is dropped.
    std::size_t       extraResults     = 0;
    std::size_t       malformedResults = 0;
    std::size_t       index            = 0;
    if (auto const recorded = line.find("toolResults"); recorded != line.end() && recorded->is_array())
    {
        for (json const& entry : *recorded)
        {
            if (index >= toolCalls.size())
            {
                ++extraResults;
                continue;
            }

            std::string text;
            if (entry.is_object())
            {
                if (auto const error = entry.find("error"); error != entry.end())
                {
                    text = std::format("error: {}", TextOf(*error));
                }
                else if (auto const result = entry.find("result"); result != entry.end())
                {
                    text = TextOf(*result);
                }
            }
            else
            {
                ++malformedResults;
            }

            session.history.push_back(MakeToolResultMessage(toolCalls[index].id, text));
            ++index;
        }
    }

    if (extraResults != 0)
    {
        session.warnings.push_back(std::format("line {} of the turn file has {} more tool results than tool calls; "
                                               "the extra results were dropped",
                                               lineNumber, extraResults));
    }
    if (malformedResults != 0)
    {
        session.warnings.push_back(std::format("line {} of the turn file has {} tool results that could not be read; "
                                               "they replay as empty results",
                                               lineNumber, malformedResults));
    }

    // A note call that retires an earlier note removes that note from the replayed history, exactly as the live session
    // removed it after appending the same results. It is normal operation, so it is not a warning and not a repair.
    for (ToolCall const& toolCall : toolCalls)
    {
        if (std::string const obsolete = ObsoleteNoteId(toolCall); !obsolete.empty())
        {
            RetireNote(session.history, obsolete);
        }
    }

    ++progress.turns;
}


// Re-applies a compaction to the history assembled so far, with the same erase semantics the live session used: every
// message answering a removed call goes, the matching entries come out of the assistant messages that asked for them,
// and an assistant message left with neither calls nor text goes too. A compaction line is not a turn, so no turn
// counter is touched.
void ReplayCompactLine(json const& line, std::size_t const lineNumber, ReplayedSession& session, TurnFileProgress& progress)
{
    auto const recorded = line.find("removedCallIds");
    if (recorded == line.end() || !recorded->is_array())
    {
        ++progress.linesSkipped;
        session.warnings.push_back(std::format("line {} of the turn file is a compaction line without a removedCallIds array and was dropped",
                                               lineNumber));
        return;
    }

    std::set<std::string> removed;
    for (json const& entry : *recorded)
    {
        if (entry.is_string())
        {
            removed.insert(entry.get<std::string>());
        }
    }
    if (removed.empty())
    {
        return;
    }

    std::erase_if(session.history,
                  [&removed](ConversationMessage const& message)
                  {
                      return !message.toolCallId.empty() && removed.contains(message.toolCallId);
                  });

    std::size_t index = 0;
    while (index < session.history.size())
    {
        ConversationMessage& message    = session.history[index];
        bool const           hadCalls   = !message.toolCalls.empty();

        json::array_t kept;
        for (json const& toolCall : message.toolCalls)
        {
            if (toolCall.is_object() && removed.contains(toolCall.value("id", std::string{})))
            {
                continue;
            }
            kept.push_back(toolCall);
        }
        message.toolCalls = std::move(kept);

        if (hadCalls && message.toolCalls.empty() && message.content.empty())
        {
            session.history.erase(session.history.begin() + static_cast<std::ptrdiff_t>(index));
            continue;
        }
        ++index;
    }
}

// false only when the file cannot be opened at all.
bool ReplayTurnsFile(std::filesystem::path const& turnsPath, ReplayedSession& session)
{
    std::ifstream file{ turnsPath };
    if (!file.is_open())
    {
        session.warnings.push_back(std::format("the turn file of session {} could not be opened, so there is no history to replay",
                                               session.sessionId));
        return false;
    }

    bool const hasFinalNewline = EndsWithNewline(turnsPath);

    TurnFileProgress progress;
    std::string      line;
    std::size_t      lineNumber = 0;

    while (std::getline(file, line))
    {
        ++lineNumber;
        // Only the last line of a file can lack the newline that ends it, so a line at the end of the stream is the
        // one a torn write would have cut short.
        bool const isLastLine = file.peek() == std::char_traits<char>::eof();

        json const parsed = json::parse(line, nullptr, false);
        if (parsed.is_discarded() || !parsed.is_object())
        {
            ++progress.linesSkipped;
            if (isLastLine && !hasFinalNewline)
            {
                session.warnings.push_back("the last line of the turn file is incomplete and was dropped");
            }
            else
            {
                session.warnings.push_back(std::format("line {} of the turn file is not a JSON object and was dropped", lineNumber));
            }
            continue;
        }

        if (isLastLine && !hasFinalNewline)
        {
            session.warnings.push_back("the turn file does not end with a newline, so its last line may be partial");
        }

        if (std::string const kind = ReadStringMember(parsed, "kind"); kind == "user")
        {
            ReplayUserLine(parsed, lineNumber, session, progress);
        }
        else if (kind == "turn")
        {
            ReplayTurnLine(parsed, lineNumber, session, progress);
        }
        else if (kind == "compact")
        {
            ReplayCompactLine(parsed, lineNumber, session, progress);
        }
        else
        {
            ++progress.linesSkipped;
            session.warnings.push_back(std::format("line {} of the turn file has an unknown kind and was dropped", lineNumber));
        }
    }

    session.turnsReplayed        = progress.turns;
    session.userMessagesReplayed = progress.userMessages;
    session.linesSkipped         = progress.linesSkipped;
    return true;
}

// Drops a request at the end of the history whose results were never recorded, together with any results of it that
// were: an assistant message carrying an unanswered tool call, or a partially answered one, is rejected by an
// OpenAI-style endpoint, so the seeded history must not end with it. Tool messages whose request is gone are dropped
// for the same reason.
void DropUnterminatedTail(ReplayedSession& session)
{
    while (!session.history.empty())
    {
        // A request at the very end has no results at all, so it is the shortest form of the same problem.
        if (ConversationMessage const& last = session.history.back(); last.role == "assistant" && !last.toolCalls.empty())
        {
            std::size_t const calls = last.toolCalls.size();
            session.history.pop_back();
            session.warnings.push_back(std::format("the recording ends with a request for {} tool {} that was never answered, "
                                                   "so that last turn was dropped",
                                                   calls, calls == 1 ? "call" : "calls"));
            continue;
        }

        if (session.history.back().role != "tool")
        {
            return;
        }

        // The run of tool messages at the end, and the message that owns them.
        std::size_t requestIndex = session.history.size();
        while (requestIndex > 0 && session.history[requestIndex - 1].role == "tool")
        {
            --requestIndex;
        }

        std::size_t const answered = session.history.size() - requestIndex;

        if (requestIndex > 0)
        {
            ConversationMessage const& request = session.history[requestIndex - 1];
            if (request.role == "assistant" && !request.toolCalls.empty())
            {
                if (answered >= request.toolCalls.size())
                {
                    return;
                }

                std::size_t const calls = request.toolCalls.size();
                session.history.erase(session.history.begin() + static_cast<std::ptrdiff_t>(requestIndex - 1), session.history.end());
                session.warnings.push_back(std::format("the recording ends with a request for {} tool {} that was never answered, "
                                                       "so that last turn was dropped",
                                                       calls, calls == 1 ? "call" : "calls"));
                continue;
            }
        }

        session.history.erase(session.history.begin() + static_cast<std::ptrdiff_t>(requestIndex), session.history.end());
        session.warnings.push_back(std::format("the recording ends with {} tool {} whose request was not recorded, "
                                               "so {} dropped",
                                               answered, answered == 1 ? "result" : "results",
                                               answered == 1 ? "it was" : "they were"));
    }
}

// The artifacts of one session as its own two files record them, together with the id of the session it continued.
// Following that id is what turns a resumed run's record back into the conversation it inherited.
struct RecordedLink
{
    ReplayedSession session;
    std::string     resumedFrom;
};

RecordedLink ReadRecordedLink(std::filesystem::path const& directory, std::string const& sessionId)
{
    RecordedLink link;
    link.session.sessionId = sessionId;

    ReadManifest(directory / (sessionId + std::string{ ManifestFileSuffix }), link.session, link.resumedFrom);

    // Whether the turn file exists is not probed separately: the replay reports a file it cannot open itself, which is
    // the only place that has to know why there is nothing to read.
    link.session.turnsFileRead = ReplayTurnsFile(directory / (sessionId + std::string{ TurnsFileSuffix }), link.session);
    return link;
}

// True when neither artifact of `sessionId` is in `directory`, which is what makes a named parent unfollowable without
// being a damaged file that the replay would describe on its own.
bool RecordedSessionIsAbsent(std::filesystem::path const& directory, std::string const& sessionId)
{
    std::error_code             error;
    std::filesystem::path const manifestPath = directory / (sessionId + std::string{ ManifestFileSuffix });
    std::filesystem::path const turnsPath    = directory / (sessionId + std::string{ TurnsFileSuffix });

    bool const hasManifest = std::filesystem::exists(manifestPath, error) && !error;
    error.clear();
    bool const hasTurns = std::filesystem::exists(turnsPath, error) && !error;
    return !hasManifest && !hasTurns;
}

// The longest chain of resumed sessions that is followed, so that a hand-edited or looped set of manifests cannot make
// loading a session unbounded.
constexpr std::size_t MaxChainLength = 64;

}  // namespace

ReplayedSession LoadRecordedSession(std::filesystem::path const& directory, std::string_view const sessionId)
{
    // The chain is walked from the id asked for toward the sessions it continued, so `links` and `chain` run newest
    // first; the history is assembled in the opposite order, because the oldest session came first.
    std::vector<ReplayedSession> links;
    std::vector<std::string>     chain;
    std::vector<std::string>     notices;

    std::string currentId{ sessionId };
    while (true)
    {
        RecordedLink link     = ReadRecordedLink(directory, currentId);
        std::string  parentId = std::move(link.resumedFrom);

        chain.push_back(currentId);
        links.push_back(std::move(link.session));

        if (parentId.empty())
        {
            break;
        }

        if (std::ranges::find(chain, parentId) != chain.end())
        {
            notices.push_back(std::format("the chain of resumed sessions loops back to {}, so the walk stopped where it repeats",
                                          parentId));
            break;
        }

        if (chain.size() >= MaxChainLength)
        {
            notices.push_back(std::format("the chain of resumed sessions is longer than {} links, so only the newest {} were read",
                                          MaxChainLength, MaxChainLength));
            break;
        }

        // A parent that left nothing behind is the normal shape of a record whose earliest files were deleted, so the
        // history assembled so far is kept rather than failing the resume.
        if (RecordedSessionIsAbsent(directory, parentId))
        {
            notices.push_back(std::format("the session it continued ({}) is not in this directory, so only the later part of the conversation is available",
                                          parentId));
            break;
        }

        currentId = std::move(parentId);
    }

    ReplayedSession session;
    session.sessionId     = std::string{ sessionId };
    session.userPrompt    = links.front().userPrompt;
    session.promptFiles   = links.front().promptFiles;
    session.modelName     = links.front().modelName;
    session.manifestRead  = links.front().manifestRead;
    session.turnsFileRead = links.front().turnsFileRead;

    // Oldest session first, so the conversation runs in the order the model saw it and the id asked for comes last.
    for (auto link = links.rbegin(); link != links.rend(); ++link)
    {
        session.history.insert(session.history.end(), link->history.begin(), link->history.end());
        session.warnings.insert(session.warnings.end(), link->warnings.begin(), link->warnings.end());
        session.turnsReplayed        += link->turnsReplayed;
        session.userMessagesReplayed += link->userMessagesReplayed;
        session.linesSkipped         += link->linesSkipped;
    }

    if (chain.size() > 1)
    {
        notices.push_back(std::format("this session continued {}, so its history was assembled from {} recorded sessions",
                                      chain.at(1), chain.size()));
    }

    session.sessionChain = std::move(chain);
    session.warnings.insert(session.warnings.end(), notices.begin(), notices.end());

    // A request whose results the newer session never recorded is unacceptable to an endpoint wherever in the chain it
    // sits, so the repair runs once, on the assembled history.
    DropUnterminatedTail(session);
    return session;
}

std::vector<std::string> ListRecordedSessionIds(std::filesystem::path const& directory)
{
    std::vector<std::string> ids;

    std::error_code                      error;
    std::filesystem::directory_iterator  entry{ directory, error };
    if (error)
    {
        return ids;
    }

    for (std::filesystem::directory_iterator const end; entry != end; entry.increment(error))
    {
        if (error)
        {
            break;
        }

        std::error_code statusError;
        if (!entry->is_regular_file(statusError) || statusError)
        {
            continue;
        }

        std::string const name = entry->path().filename().generic_string();
        if (!name.ends_with(ManifestFileSuffix))
        {
            continue;
        }
        ids.push_back(name.substr(0, name.size() - ManifestFileSuffix.size()));
    }

    std::ranges::sort(ids);
    return ids;
}
