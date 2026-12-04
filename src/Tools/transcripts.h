#pragma once

#include <FileUtilities.h>
#include <JsonUtilities.h>
#include <RuntimePaths.h>
#include <ToolUtilities.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <optional>
#include <regex>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

constexpr std::size_t      TranscriptsMaxFiles        = 50;
constexpr std::size_t      TranscriptsMaxMatches      = 200;
constexpr std::size_t      TranscriptsDefaultMatches  = 50;
constexpr std::size_t      TranscriptsExcerptChars    = 200;
constexpr std::string_view TranscriptsFileSuffix      = "_turns.jsonl";

namespace
{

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

json SearchTranscriptsTool(json const& arguments, ToolsRuntimeContext const& context, std::string_view /* parentSessionId */)
{
    std::string  const pattern          = GetOrDefault(arguments, "pattern"       , std::string{});
    bool         const caseSensitive    = GetOrDefault(arguments, "case_sensitive", false);
    std::string  const sessionFilter    = GetOrDefault(arguments, "session_id"    , std::string{});
    std::string  const kindFilter       = GetOrDefault(arguments, "kind"          , std::string{});
    std::int64_t const maxMatchesArg    = GetOrDefault(arguments, "max_matches"   , std::int64_t{ static_cast<std::int64_t>(TranscriptsDefaultMatches) });
    std::int64_t const excerptCharsArg  = GetOrDefault(arguments, "excerpt_chars" , std::int64_t{ static_cast<std::int64_t>(TranscriptsExcerptChars) });
    std::string  const directoryArg     = GetOrDefault(arguments, "directory"     , std::string{});

    // The transcripts normally live outside the workspace root, beside the executable or in the per-user
    // state directory, so they are not read through `context.fs`: that guarded file system refuses every
    // path outside the workspace by design, which would make this tool useless for its one job.
    std::filesystem::path const searchDirectory = !directoryArg.empty()
                                                ? std::filesystem::path{ directoryArg }
                                                : (context.sessionDirectory.empty() ? GetDefaultLogDirectory()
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
        { "pattern"         , pattern                      },
        { "case_sensitive"  , caseSensitive                },
        { "session_id"      , sessionFilter                },
        { "kind"            , kindFilter                   },
        { "max_matches"     , maxMatchesArg                },
        { "excerpt_chars"   , excerptCharsArg              },
        { "files_searched"  , 0                            },
        { "files_truncated" , false                        },
        { "lines_read"      , 0                            },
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

        // A cap that is out of range narrows nothing and is clamped rather than rejected, because the
        // caller still gets a usable answer and a cap can only ever be lowered.
        std::size_t const maxMatches   = static_cast<std::size_t>(std::clamp<std::int64_t>(maxMatchesArg, 1, static_cast<std::int64_t>(TranscriptsMaxMatches)));
        std::size_t const excerptChars = static_cast<std::size_t>(std::clamp<std::int64_t>(excerptCharsArg, 40, 2000));
        response["max_matches"]   = maxMatches;
        response["excerpt_chars"] = excerptChars;

        if (!std::filesystem::exists(searchDirectory) || !std::filesystem::is_directory(searchDirectory))
        {
            fail("directory_not_found", "the transcript directory is not an existing directory: " + searchDirectory.generic_string());
            return response;
        }
        response["directory"] = searchDirectory.generic_string();

        // egrep syntax, case-insensitive unless asked otherwise, and no subexpressions to capture
        // because only a yes/no answer per string is needed.
        std::regex::flag_type const regexFlags = std::regex_constants::egrep
                                               | (caseSensitive ? std::regex::flag_type{}
                                                                : std::regex_constants::icase)
                                               | std::regex_constants::nosubs;
        std::regex const regex{ pattern, regexFlags };

        std::vector<std::string> candidates;
        for (auto const& entry : std::filesystem::directory_iterator{ searchDirectory })
        {
            if (!entry.is_regular_file())
            {
                continue;
            }

            std::string name = entry.path().filename().generic_string();
            if (!name.ends_with(TranscriptsFileSuffix))
            {
                continue;
            }
            if (!sessionFilter.empty() && !name.starts_with(sessionFilter))
            {
                continue;
            }
            candidates.push_back(std::move(name));
        }
        std::sort(candidates.begin(), candidates.end());

        // The session filter widens the scan: a caller that named one session gets every file of it,
        // whatever the file cap says, because a cap that hides the requested session answers nothing.
        std::size_t const filesToSearch  = sessionFilter.empty() ? std::min(candidates.size(), TranscriptsMaxFiles)
                                                                 : candidates.size();
        bool        const filesTruncated = candidates.size() > filesToSearch;

        json::array_t matchArray;
        std::size_t   filesSearched = 0;
        std::size_t   linesRead     = 0;
        std::size_t   linesSkipped  = 0;
        bool          truncated     = false;

        for (std::size_t index = 0; index < filesToSearch; ++index)
        {
            std::string const& name = candidates[index];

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
        if (truncated)
        {
            summary += std::format(", capped at {} matches", maxMatches);
        }
        if (filesTruncated)
        {
            summary += std::format(", capped at {} files", TranscriptsMaxFiles);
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
    StringToolParameter { "session_id", "Search only the transcript of the session whose id starts with this value. Every file that "
                                        "matches it is searched, even when the file cap would otherwise leave it out." },
    StringToolParameter { "kind", "Search only lines of this kind: 'user' for a recorded prompt, 'turn' for a recorded assistant "
                                  "turn, 'compact' for a recorded compaction that removed tool calls from the conversation. "
                                  "Defaults to empty, which searches all three; '*' means the same." },
    IntegerToolParameter{ { "max_matches", "Maximum matches to return. Defaults to 50 and is clamped to 1-200." },
                          std::optional<std::int64_t>{ 1 }, std::optional<std::int64_t>{ 200 } },
    IntegerToolParameter{ { "excerpt_chars", "Characters of surrounding text to quote per match. Defaults to 200 and is clamped "
                                             "to 40-2000." },
                          std::optional<std::int64_t>{ 40 }, std::optional<std::int64_t>{ 2000 } },
    StringToolParameter { "directory", "The directory holding the transcripts, instead of the log directory this run writes to." },
};

constexpr ToolDefinition transcripts
{
    .name               = "transcripts",
    .description        = "Search Kern's recorded session transcripts, the '<id>_turns.jsonl' files that hold every prompt, "
                          "every assistant response, the model's reasoning and every tool result in full, for every session "
                          "in the log directory: sessions that have ended, sessions that were compacted and subagent "
                          "sessions are all there. pattern is an egrep regular expression matched case-insensitively "
                          "against the string values inside each recorded line, and each match reports the session id, "
                          "file, line number, turn number and the JSON path of the string it matched, with a short excerpt "
                          "around it. session_id narrows the search to one session and kind narrows it to 'user', 'turn' or "
                          "'compact' lines. At most 50 files are searched and 50 matches are returned by default (max_matches raises "
                          "that to 200); files_truncated and truncated say what was left out.",
    .requiredParameters = TranscriptsToolParameters,
    .optionalParameters = TranscriptsToolOptionalParameters,
    .callTool           = SearchTranscriptsTool,
    .promptFragment     = "Use `transcripts` to recover what was said, decided or read earlier in this session or in any "
                          "other recorded session, especially after a compaction or when a subagent's report is no longer "
                          "in the conversation, instead of asking the orchestrator to repeat it.",
};
