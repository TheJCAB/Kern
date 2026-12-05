#pragma once

#include <FileUtilities.h>
#include <JsonUtilities.h>
#include <RuntimePaths.h>
#include <ToolUtilities.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <optional>
#include <regex>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

constexpr std::size_t      TranscriptsMaxFiles        = 50;
constexpr std::size_t      TranscriptsMaxFilesCeiling = 2000;
constexpr std::size_t      TranscriptsMaxMatches      = 200;
constexpr std::size_t      TranscriptsDefaultMatches  = 50;
constexpr std::size_t      TranscriptsExcerptChars    = 200;
constexpr std::string_view TranscriptsFileSuffix      = "_turns.jsonl";
constexpr std::string_view TranscriptsManifestSuffix  = "_session.json";


namespace
{

// The scopes the tool accepts, narrowest first: the logical session (the caller plus every session it was resumed from),
// that session widened by the caller's subagent tree, 'lineage' as an accepted synonym for the first, and every session in
// the directory. A resumption is an accident of the workflow, so 'session' already spans it and 'lineage' adds nothing.
constexpr std::array<std::string_view, 4> TranscriptsScopes{ "session", "subagents", "lineage", "directory" };

// The path of a member one step below `parent`, where "." names the root of a transcript line.
std::string TranscriptsMemberPath(std::string_view parent, std::string_view member)
{
    if (parent.empty() || parent == ".")
    {
        return std::string{ member };
    }
    return std::format("{}.{}", parent, member);
}

// The path of an array element: an index sits in brackets appended to the parent, with no dot, so that
// a path reads "toolResults[0].result".
std::string TranscriptsIndexPath(std::string_view parent, std::size_t index)
{
    if (parent.empty() || parent == ".")
    {
        return std::format("[{}]", index);
    }
    return std::format("{}[{}]", parent, index);
}

// Cuts at most `excerptChars` characters around the match so that the match itself stays visible, and
// reports whether either side was cut. Both cuts are moved onto a UTF-8 character boundary, so an
// excerpt never ends inside a sequence.
std::pair<std::string, bool> TranscriptsExcerpt(std::string_view text, std::size_t matchBegin, std::size_t matchLength, std::size_t excerptChars)
{
    if (text.size() <= excerptChars)
    {
        return { std::string{ text }, false };
    }

    std::size_t const matchEnd = std::min(text.size(), matchBegin + matchLength);

    // Centre the window on the match, then pull it back inside the text where the match sits close to
    // either end, so that the whole budget is used whenever the text allows it.
    std::size_t begin = matchBegin > excerptChars / 2 ? matchBegin - excerptChars / 2 : 0;
    if (matchEnd <= excerptChars)
    {
        begin = 0;
    }
    else if (begin + excerptChars > text.size())
    {
        begin = text.size() - excerptChars;
    }
    std::size_t end = std::min(text.size(), begin + excerptChars);

    auto const isContinuation = [text](std::size_t offset)
    {
        return offset < text.size() && (static_cast<unsigned char>(text[offset]) & 0xC0) == 0x80;
    };

    while (begin > 0 && isContinuation(begin))
    {
        ++begin;
    }
    while (end > begin && isContinuation(end))
    {
        --end;
    }

    // An ellipsis is the only sign that the text around the excerpt was cut, and it is why the
    // excerpt may exceed the requested length by a few characters.
    std::string excerpt;
    if (begin > 0)
    {
        excerpt += "...";
    }
    excerpt.append(text.substr(begin, end - begin));
    if (end < text.size())
    {
        excerpt += "...";
    }
    return { std::move(excerpt), begin > 0 || end < text.size() };
}

// One transcript file the search may open, with the write time that decides how soon it is searched. A file
// whose timestamp cannot be read has none, and then counts as the oldest.
struct TranscriptCandidate
{
    std::string                                    name;
    std::optional<std::filesystem::file_time_type> writeTime;
};
// Newest first, because a session's own transcript is the one that was written last and must fall inside the
// file cap; the name breaks a tie so that an equal timestamp still yields one fixed order.
struct TranscriptCandidateNewestFirst
{
    bool operator()(TranscriptCandidate const& left, TranscriptCandidate const& right) const
    {
        if (left.writeTime.has_value() != right.writeTime.has_value())
        {
            return left.writeTime.has_value();
        }
        if (left.writeTime.has_value() && *left.writeTime != *right.writeTime)
        {
            return *left.writeTime > *right.writeTime;
        }
        return left.name < right.name;
    }
};


// What every match on one transcript line shares: where the line lives and what it says about itself.
struct TranscriptLineContext
{
    std::string_view session;
    std::string_view file;
    std::size_t      lineNumber   = 0;
    std::size_t      excerptChars = TranscriptsExcerptChars;
    json             kind         = nullptr;  // The line's "kind", or null when the line has none.
    json             turn         = nullptr;  // The line's "turn" when it is an unsigned number.
    json             finishReason = nullptr;  // Only filled in for a turn line that has one.
};

// Walks one parsed transcript line and appends one match per string the regex finds in it, until
// `maxMatches` is reached. Only strings are tested; arrays are walked by index and objects by member
// name, and nothing else is descended into.
void CollectTranscriptMatches(json const& value, std::string const& path, std::regex const& regex,
                              TranscriptLineContext const& context, json::array_t& matches, std::size_t maxMatches)
{
    if (matches.size() >= maxMatches)
    {
        return;
    }

    if (value.is_string())
    {
        std::string const& text = value.get_ref<std::string const&>();

        // A read-only search needs to know where the match is, not which groups it captured, so the
        // subexpressions are compiled away and only the whole match is still reported.
        std::smatch positions;
        if (!std::regex_search(text, positions, regex))
        {
            return;
        }

        auto const matchBegin = static_cast<std::size_t>(positions.position(0));
        auto const matchLength = static_cast<std::size_t>(positions.length(0));
        auto [excerpt, excerptTruncated] = TranscriptsExcerpt(text, matchBegin, matchLength, context.excerptChars);

        // Keys are assigned in a fixed order, because a JSON object keeps the insertion order and a
        // caller that greps the payload should not have to care which optional keys are present.
        json match;
        match["session"] = std::string{ context.session };
        match["file"]    = std::string{ context.file };
        match["line"]    = context.lineNumber;
        match["kind"]    = context.kind;
        match["turn"]    = context.turn;
        if (!context.finishReason.is_null())
        {
            match["finishReason"] = context.finishReason;
        }
        match["path"]    = path;
        match["excerpt"] = std::move(excerpt);
        if (excerptTruncated)
        {
            match["excerpt_truncated"] = true;
        }
        matches.push_back(std::move(match));
        return;
    }

    if (value.is_array())
    {
        for (std::size_t index = 0; index < value.size() && matches.size() < maxMatches; ++index)
        {
            CollectTranscriptMatches(value[index], TranscriptsIndexPath(path, index), regex, context, matches, maxMatches);
        }
        return;
    }

    if (value.is_object())
    {
        for (auto const& [name, child] : value.items())
        {
            if (matches.size() >= maxMatches)
            {
                return;
            }
            CollectTranscriptMatches(child, TranscriptsMemberPath(path, name), regex, context, matches, maxMatches);
        }
    }
}

// The two relations a manifest records: the session that created this one and the session this one continued.
// A missing or unparsable manifest yields empty links, which read as a session with no relations rather than as
// an error, because resolving a scope must never fail a search.
struct TranscriptSessionLinks
{
    std::string parentId{};
    std::string resumedFrom{};
};

TranscriptSessionLinks ReadTranscriptSessionLinks(std::filesystem::path const& manifestPath)
{
    std::ifstream file{ manifestPath };
    if (!file.is_open())
    {
        return {};
    }

    std::string const text{ std::istreambuf_iterator<char>{ file }, std::istreambuf_iterator<char>{} };
    json const        parsed = json::parse(text, nullptr, false);
    if (parsed.is_discarded() || !parsed.is_object())
    {
        return {};
    }

    auto const stringMember = [](json const& object, char const* const key)
    {
        if (!object.is_object())
        {
            return std::string{};
        }

        auto const value = object.find(key);
        if (value == object.end() || !value->is_string())
        {
            return std::string{};
        }
        return value->get<std::string>();
    };

    TranscriptSessionLinks links;
    if (auto const identity = parsed.find("identity"); identity != parsed.end())
    {
        links.parentId = stringMember(*identity, "parentId");
    }
    if (auto const provenance = parsed.find("provenance"); provenance != parsed.end())
    {
        links.resumedFrom = stringMember(*provenance, "resumedFrom");
    }
    return links;
}

// Every session the directory holds an artifact for, from the file names alone: the recorder names both the manifest and
// the transcript after the session, so the id is the name without its suffix and no file has to be opened.
std::vector<std::string> TranscriptDirectorySessions(std::filesystem::path const& directory)
{
    std::vector<std::string> sessions;
    for (auto const& entry : std::filesystem::directory_iterator{ directory })
    {
        if (!entry.is_regular_file())
        {
            continue;
        }

        std::string const name = entry.path().filename().generic_string();
        std::string       session;
        if (name.ends_with(TranscriptsFileSuffix))
        {
            session = name.substr(0, name.size() - TranscriptsFileSuffix.size());
        }
        else if (name.ends_with(TranscriptsManifestSuffix))
        {
            session = name.substr(0, name.size() - TranscriptsManifestSuffix.size());
        }
        else
        {
            continue;
        }

        if (!session.empty() && std::ranges::find(sessions, session) == sessions.end())
        {
            sessions.push_back(std::move(session));
        }
    }
    return sessions;
}

// The ids of every session whose chain of parents leads back to `rootId`, transitively, with the root itself first.
// A manifest that cannot be read relates nothing, so such a session has no children and no parent.
std::vector<std::string> TranscriptSubagentSessions(std::filesystem::path const& directory, std::string const& rootId)
{
    struct TranscriptSessionEdge
    {
        std::string id;
        std::string parentId;
    };

    std::vector<TranscriptSessionEdge> edges;
    for (std::string const& session : TranscriptDirectorySessions(directory))
    {
        TranscriptSessionLinks const links = ReadTranscriptSessionLinks(directory / (session + std::string{ TranscriptsManifestSuffix }));
        if (!links.parentId.empty())
        {
            edges.push_back(TranscriptSessionEdge{ .id = session, .parentId = links.parentId });
        }
    }

    // The walk covers the frontier as it grows, so a child of a child is reached without recursing over the tree.
    std::vector<std::string> sessions{ rootId };
    for (std::size_t index = 0; index < sessions.size(); ++index)
    {
        for (auto const& edge : edges)
        {
            if (edge.parentId == sessions[index] && std::ranges::find(sessions, edge.id) == sessions.end())
            {
                sessions.push_back(edge.id);
            }
        }
    }
    return sessions;
}

// The sessions the caller was itself resumed from, newest first, following `provenance.resumedFrom` to the end: every
// resumption is part of the logical session, so there is no link ceiling. The walk still terminates for any well-formed
// record, because each link is a distinct session id drawn from a finite set; the cycle guard below is what stops a
// hand-edited or looped set of manifests from looping forever, and it is a correctness guard, not a lineage limit.
std::vector<std::string> TranscriptResumedAncestors(std::filesystem::path const& directory, std::string const& rootId)
{
    std::vector<std::string> ancestors;
    std::string              currentId = rootId;
    while (true)
    {
        TranscriptSessionLinks const links = ReadTranscriptSessionLinks(directory / (currentId + std::string{ TranscriptsManifestSuffix }));
        if (links.resumedFrom.empty())
        {
            break;
        }
        // The cycle guard: a repeated id, or one that loops back to the root, ends the walk. This is a correctness
        // guard against corrupt data, not a lineage limit: without it a hand-edited manifest would loop forever.
        if (std::ranges::find(ancestors, links.resumedFrom) != ancestors.end() || links.resumedFrom == rootId)
        {
            break;
        }
        ancestors.push_back(links.resumedFrom);
        currentId = links.resumedFrom;
    }
    return ancestors;
}

json SearchTranscriptsTool(json const& arguments, ToolsRuntimeContext const& context, std::string_view callerSessionId)
{
    std::string  const pattern          = GetOrDefault(arguments, "pattern"       , std::string{});
    bool         const caseSensitive    = GetOrDefault(arguments, "case_sensitive", false);
    std::string  const sessionFilter    = GetOrDefault(arguments, "session_id"    , std::string{});
    std::string  const scopeArg         = GetOrDefault(arguments, "scope"         , std::string{ "session" });
    std::string  const kindFilter       = GetOrDefault(arguments, "kind"          , std::string{});
    std::int64_t const maxMatchesArg    = GetOrDefault(arguments, "max_matches"   , std::int64_t{ static_cast<std::int64_t>(TranscriptsDefaultMatches) });
    std::int64_t const excerptCharsArg  = GetOrDefault(arguments, "excerpt_chars" , std::int64_t{ static_cast<std::int64_t>(TranscriptsExcerptChars) });
    std::int64_t const filesArg         = GetOrDefault(arguments, "files"         , std::int64_t{ 0 });
    std::string  const directoryArg     = GetOrDefault(arguments, "directory"     , std::string{});

    // The transcripts normally live outside the workspace root, beside the executable or in the per-user
    // state directory, so they are not read through `context.fs`: that guarded file system refuses every
    // path outside the workspace by design, which would make this tool useless for its one job.
    std::filesystem::path const searchDirectory = !directoryArg.empty()
                                                ? std::filesystem::path{ directoryArg }
                                                : (context.sessionDirectory.empty() ? GetDefaultSessionsDirectory()
                                                                                   : context.sessionDirectory);

    // Every response has the same shape and key order, whatever the outcome: a caller that reads the
    // envelope never has to guess whether a missing payload means failure or emptiness.
    json response
    {
        { "ok"              , true                         },
        { "status"          , "ok"                         },
        { "errorCode"       , nullptr                      },
        { "summary"         , ""                           },
        { "directory"       , searchDirectory.generic_string() },
        { "case_sensitive"  , caseSensitive                },
        { "scope"           , scopeArg                     },
        { "session_id"      , sessionFilter                },
        { "kind"            , kindFilter                   },
        { "max_matches"     , maxMatchesArg                },
        { "excerpt_chars"   , excerptCharsArg              },
        { "files"           , filesArg                     },
        { "files_searched"  , 0                            },
        { "files_truncated" , false                        },
        { "sessions_searched", 0                           },
        { "lines_skipped"   , 0                            },
        { "returned"        , 0                            },
        { "total"           , 0                            },
        { "truncated"       , false                        },
        { "sessions"        , json::array()                },
        { "matches"         , json::array()                },
    };

    auto const fail = [&](std::string const& errorCode, std::string const& summary)
    {
        response["ok"]              = false;
        response["status"]          = "error";
        response["errorCode"]       = errorCode;
        response["summary"]         = summary;
        response["files_searched"]  = 0;
        response["files_truncated"] = false;
        response["sessions_searched"] = 0;
        response["lines_read"]      = 0;
        response["lines_skipped"]   = 0;
        response["returned"]        = 0;
        response["total"]           = 0;
        response["truncated"]       = false;
        response["sessions"]        = json::array();
        response["matches"]         = json::array();
    };

    try
    {
        if (pattern.empty())
        {
            fail("invalid_argument", "parameter 'pattern' is required and must not be empty");
            return response;
        }

        // Only the three kinds the recorder writes are searchable; '*' is the shorthand for any of them.
        std::string lineKindFilter = kindFilter;
        if (lineKindFilter == "*")
        {
            lineKindFilter.clear();
        }
        if (!lineKindFilter.empty() && lineKindFilter != "user" && lineKindFilter != "turn" && lineKindFilter != "compact")
        {
            fail("invalid_argument", "parameter 'kind' must be 'user', 'turn', 'compact' or '*', not '" + kindFilter + "'");
            return response;
        }
        response["kind"] = lineKindFilter;

        // The scope is validated strictly and refused rather than quietly defaulted, because a misspelt widening must
        // never read as the narrow scope and a misspelt narrow scope must never widen the search.
        std::string resolvedScope = scopeArg;
        if (std::ranges::find(TranscriptsScopes, resolvedScope) == TranscriptsScopes.end())
        {
            fail("invalid_argument", std::format("parameter 'scope' must be '{}', '{}', '{}' or '{}', not '{}'",
                                                 TranscriptsScopes[0], TranscriptsScopes[1], TranscriptsScopes[2],
                                                 TranscriptsScopes[3], scopeArg));
            return response;
        }

        // A cap that is out of range narrows nothing and is clamped rather than rejected, because the
        // caller still gets a usable answer and a cap can only ever be lowered.
        std::size_t const maxMatches   = static_cast<std::size_t>(std::clamp<std::int64_t>(maxMatchesArg, 1, static_cast<std::int64_t>(TranscriptsMaxMatches)));
        std::size_t const excerptChars = static_cast<std::size_t>(std::clamp<std::int64_t>(excerptCharsArg, 40, 2000));
        // The file cap, unlike the match cap, widens the scan as well as narrows it, so a value out of range is
        // refused rather than clamped: a caller that asked for more files than it may read must not be told it got them.
        std::size_t fileCap = TranscriptsMaxFiles;
        if (arguments.contains("files") && !arguments["files"].is_null())
        {
            if (filesArg < 1 || filesArg > static_cast<std::int64_t>(TranscriptsMaxFilesCeiling))
            {
                fail("invalid_argument", std::format("parameter 'files' must be a positive integer no greater than {}", TranscriptsMaxFilesCeiling));
                return response;
            }
            fileCap = static_cast<std::size_t>(filesArg);
        }
        response["max_matches"]   = maxMatches;
        response["excerpt_chars"] = excerptChars;
        response["files"]         = fileCap;

        if (!std::filesystem::exists(searchDirectory) || !std::filesystem::is_directory(searchDirectory))
        {
            fail("directory_not_found", "the transcript directory is not an existing directory: " + searchDirectory.generic_string());
            return response;
        }
        response["directory"] = searchDirectory.generic_string();

        // An explicit session_id settles the question on its own: it names exactly one session, so neither the caller's
        // own session nor the scope is consulted. Otherwise the scope decides, and an unknown caller id is refused
        // there rather than widened, because a fallback to the directory is exactly the leak this scope exists to stop.
        std::vector<std::string> scopeSessions;
        if (!sessionFilter.empty())
        {
            resolvedScope = "session_id";
            scopeSessions.push_back(sessionFilter);
        }
        else if (resolvedScope == "directory")
        {
            // The one scope that may read a session related to nobody: logs are workspace-local, but that is a cost the
            // caller has to ask for explicitly.
            scopeSessions = TranscriptDirectorySessions(searchDirectory);
        }
        else if (callerSessionId.empty())
        {
            fail("invalid_argument", "the session scope cannot be determined because the calling session is unknown; "
                                     "pass 'scope' with an explicit value or a 'session_id'");
            return response;
        }
        else
        {
            // The logical session is the session the caller asked for plus every session it was resumed from, walked to the
            // end: a resumption is an accident of the workflow, not a boundary. 'lineage' is accepted as a synonym for
            // 'session' so that an existing call does not break, and 'subagents' additionally widens it by the caller's tree.
            std::string const caller{ callerSessionId };
            scopeSessions.push_back(caller);
            for (std::string const& ancestor : TranscriptResumedAncestors(searchDirectory, caller))
            {
                scopeSessions.push_back(ancestor);
            }
            if (resolvedScope == "subagents")
            {
                // The caller's own subagent tree, every session whose chain of parents leads back to the caller, on top of
                // the whole logical session so that a subagent's work is searched together with what it was asked.
                for (std::string const& session : TranscriptSubagentSessions(searchDirectory, caller))
                {
                    if (std::ranges::find(scopeSessions, session) == scopeSessions.end())
                    {
                        scopeSessions.push_back(session);
                    }
                }
            }
        }
        response["scope"]             = resolvedScope;
        response["sessions_searched"] = scopeSessions.size();

        // egrep syntax, case-insensitive unless asked otherwise, and no subexpressions to capture
        // because only a yes/no answer per string is needed.
        std::regex::flag_type const regexFlags = std::regex_constants::egrep
                                               | (caseSensitive ? std::regex::flag_type{}
                                                                : std::regex_constants::icase)
                                               | std::regex_constants::nosubs;
        std::regex const regex{ pattern, regexFlags };

        // One transcript per session, so the sessions the scope resolved to are the candidates. An id whose transcript
        // is absent is not an error: `last_write_time` fails on it and it simply contributes no matches.
        std::vector<TranscriptCandidate> candidates;
        for (std::string const& session : scopeSessions)
        {
            std::string name = session + std::string{ TranscriptsFileSuffix };

            // A timestamp that cannot be read is not an error either: the file is simply absent here, and every file
            // that is found keeps the write time that puts the newest first.
            std::error_code                writeTimeError;
            std::filesystem::file_time_type const writeTime = std::filesystem::last_write_time(searchDirectory / name, writeTimeError);
            if (writeTimeError)
            {
                continue;
            }
            candidates.push_back(TranscriptCandidate{ .name = std::move(name), .writeTime = writeTime });
        }
        std::sort(candidates.begin(), candidates.end(), TranscriptCandidateNewestFirst{});

        // An explicit session_id pins the scan to that one session whatever the file cap says, because a cap that
        // hides the requested session answers nothing; every other scope honours the cap, newest first.
        std::size_t const filesToSearch  = sessionFilter.empty() ? std::min(candidates.size(), fileCap)
                                                                 : candidates.size();
        bool        const filesTruncated = candidates.size() > filesToSearch;

        json::array_t matchArray;
        std::size_t   filesSearched = 0;
        std::size_t   linesRead     = 0;
        std::size_t   linesSkipped  = 0;
        bool          truncated     = false;

        for (std::size_t index = 0; index < filesToSearch; ++index)
        {
            std::string const& name = candidates[index].name;

            // The recorder names a transcript after the session it holds, so the session id is the file
            // name without the suffix and no manifest has to be read to learn it.
            std::string const session = name.substr(0, name.size() - TranscriptsFileSuffix.size());

            std::ifstream file{ searchDirectory / name };
            if (!file.is_open())
            {
                // One unreadable file must not abort a search that spans sessions: it is simply not
                // counted as searched and the rest of the directory is still read.
                continue;
            }

            ++filesSearched;

            std::string line;
            std::size_t lineNumber = 0;
            while (matchArray.size() < maxMatches && std::getline(file, line))
            {
                ++lineNumber;
                ++linesRead;

                // A half-written last line must not fail the whole search, so a line that does not
                // parse is skipped and only counted.
                json const parsed = json::parse(line, nullptr, false);
                if (parsed.is_discarded() || !parsed.is_object())
                {
                    ++linesSkipped;
                    continue;
                }

                TranscriptLineContext lineContext{ .session = session, .file = name, .lineNumber = lineNumber, .excerptChars = excerptChars };

                if (auto const kind = parsed.find("kind"); kind != parsed.end() && kind->is_string())
                {
                    lineContext.kind = *kind;
                }
                if (!lineKindFilter.empty() && (lineContext.kind.is_null() || lineContext.kind != lineKindFilter))
                {
                    continue;
                }
                if (auto const turn = parsed.find("turn"); turn != parsed.end() && turn->is_number_unsigned())
                {
                    lineContext.turn = *turn;
                }
                if (!lineContext.kind.is_null() && lineContext.kind == "turn")
                {
                    if (auto const finishReason = parsed.find("finishReason"); finishReason != parsed.end() && finishReason->is_string())
                    {
                        lineContext.finishReason = *finishReason;
                    }
                }

                CollectTranscriptMatches(parsed, ".", regex, lineContext, matchArray, maxMatches);
            }

            if (matchArray.size() >= maxMatches)
            {
                // The match cap stops the scan where it stands, and that is an honest truncation only
                // when a line or a file was actually left unread.
                truncated = index + 1 < filesToSearch || file.peek() != std::char_traits<char>::eof();
                break;
            }
        }

        std::vector<std::string> sessions;
        for (json const& match : matchArray)
        {
            if (std::string const session = match["session"].get<std::string>();
                std::find(sessions.begin(), sessions.end(), session) == sessions.end())
            {
                sessions.push_back(session);
            }
        }
        std::sort(sessions.begin(), sessions.end());

        std::size_t const returned = matchArray.size();

        response["files_searched"]  = filesSearched;
        response["files_truncated"] = filesTruncated;
        response["lines_read"]      = linesRead;
        response["lines_skipped"]   = linesSkipped;
        response["returned"]        = returned;
        // The walk stops at the match cap, so everything found is returned; `truncated` says the cap cut
        // the scan short.
        response["total"]           = returned;
        response["truncated"]       = truncated;
        response["sessions"]        = std::move(sessions);
        response["matches"]         = std::move(matchArray);

        std::string summary = std::format("{} matches in {} sessions for '{}'", returned, response["sessions"].size(), pattern);
        // A one-session answer is the default scope, and saying so is what tells the model it may widen the search.
        if (scopeSessions.size() == 1)
        {
            summary += std::format(" (scope '{}': only session {} was searched; widen it with 'scope')", resolvedScope, scopeSessions.front());
        }
        if (truncated)
        {
            summary += std::format(", capped at {} matches", maxMatches);
        }
        if (filesTruncated)
        {
            summary += std::format(", capped at {} files", fileCap);
        }
        response["summary"] = std::move(summary);
    }
    catch (std::filesystem::filesystem_error const& e)
    {
        std::string summary = e.what();
        if (!e.path1().empty())
        {
            summary += " (path: " + e.path1().generic_string() + ")";
        }
        fail("io_error", summary);
    }
    catch (std::regex_error const& e)
    {
        fail("invalid_pattern", "parameter 'pattern': " + std::string{ e.what() });
    }
    catch (ToolArgumentError const& e)
    {
        fail("invalid_argument", e.what());
    }
    catch (std::exception const& e)
    {
        fail("exception", e.what());
    }

    return response;
}

} // namespace

constexpr ToolParameter TranscriptsToolParameters[] =
{
    StringToolParameter{ "pattern", "The regular expression to search for, in egrep format." },
};

constexpr ToolParameter TranscriptsToolOptionalParameters[] =
{
    BoolToolParameter   { "case_sensitive", "Match case sensitively. Defaults to false: matching is case-insensitive." },
    StringToolParameter { "scope", "Which sessions to search: 'session' (the default) searches the whole logical session, this "
                                   "session plus every session it was resumed from; 'subagents' adds every session created from "
                                   "this one, directly or through another subagent; 'lineage' is accepted and means the same as "
                                   "'session', because the session already includes every resumption; 'directory' searches "
                                   "every session in the directory, including unrelated ones, and costs the most." },
    StringToolParameter { "session_id", "Search only the transcript of the session with exactly this id. It takes precedence over "
                                        "'scope', and that one session is searched whatever the file cap says." },
    StringToolParameter { "kind", "Search only lines of this kind: 'user' for a recorded prompt, 'turn' for a recorded assistant "
                                  "turn, 'compact' for a recorded compaction that removed tool calls from the conversation. "
                                  "Defaults to empty, which searches all three; '*' means the same." },
    IntegerToolParameter{ { "max_matches", "Maximum matches to return. Defaults to 50 and is clamped to 1-200." },
                          std::optional<std::int64_t>{ 1 }, std::optional<std::int64_t>{ 200 } },
    IntegerToolParameter{ { "excerpt_chars", "Characters of surrounding text to quote per match. Defaults to 200 and is clamped "
                                             "to 40-2000." },
                          std::optional<std::int64_t>{ 40 }, std::optional<std::int64_t>{ 2000 } },
    IntegerToolParameter{ { "files", "Maximum transcript files to search, newest first. Defaults to 50 and must be 1-2000; "
                                     "a named session_id is searched in full whatever this cap says." },
                          std::optional<std::int64_t>{ 1 }, std::optional<std::int64_t>{ static_cast<std::int64_t>(TranscriptsMaxFilesCeiling) } },
    StringToolParameter { "directory", "The directory holding the transcripts, instead of the log directory this run writes to." },
};

constexpr ToolDefinition transcripts
{
    .name               = "transcripts",
    .description        = "Search Kern's recorded session transcripts, the '<id>_turns.jsonl' files that hold every prompt, "
                          "every assistant response, the model's reasoning and every tool result in full. By default the whole "
                          "logical session is searched, which is scope 'session': this session plus every session it was "
                          "resumed from, all of them, because a resumption is not a boundary. scope 'subagents' widens that to "
                          "every session created from this one, directly or through another subagent; scope 'lineage' is "
                          "accepted and means the same as 'session', because the session already includes every resumption; "
                          "scope 'directory' searches every session in the directory, including sessions unrelated to this one, "
                          "which no other scope reaches, and is the most expensive, so ask for it only when the question is "
                          "genuinely about another session. pattern is an egrep regular expression matched case-insensitively "
                          "against the string values inside each recorded line, and each match reports the session id, file, "
                          "line number, turn number and the JSON path of the string it matched, with a short excerpt around it. "
                          "session_id names exactly one session and overrides scope, and kind narrows lines to 'user', 'turn' or "
                          "'compact'. At most 50 files are searched and 50 matches are returned by default (max_matches raises "
                          "that to 200); files raises the file cap to as much as 2000, and within a scope the most recently "
                          "written transcripts are searched first. scope and sessions_searched in the result say what was "
                          "actually searched; files_truncated and truncated say what was left out.",
    .requiredParameters = TranscriptsToolParameters,
    .optionalParameters = TranscriptsToolOptionalParameters,
    .callTool           = SearchTranscriptsTool,
    .promptFragment     = "Use `transcripts` to recover what was said, decided or read earlier in this session, especially after a "
                          "compaction or when a subagent's report is no longer in the conversation, instead of asking the "
                          "orchestrator to repeat it. By default it searches the whole logical session, this session plus every "
                          "session it was resumed from; `scope` 'subagents' widens that to this session's subagent tree, "
                          "`lineage` is accepted and means the same as 'session', because the session already includes every "
                          "resumption, and 'directory' reads every session and is for deliberate cross-session use only.",
};
