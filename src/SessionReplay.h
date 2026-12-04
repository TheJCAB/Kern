#pragma once

#include "Conversation.h"
#include "JsonUtilities.h"

#include <cstddef>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

// Everything a recorded session can contribute to a new one: the conversation as it stood when the recording
// stopped, plus what the manifest says about the run. Obtaining it is never fatal: a session interrupted mid-write
// (a torn last line, a missing manifest, a missing turn file) still yields everything that could be read, and
// `warnings` says in one user-facing sentence per problem what was dropped and why.
struct ReplayedSession
{
    std::string sessionId{};

    // The messages to seed a new session with, in the order the model saw them. The system message is not among
    // them, because the caller supplies its own prompt.
    std::vector<ConversationMessage> history{};

    // The prompt that started the session, as the manifest recorded it; empty when it could not be recovered.
    std::string userPrompt{};

    // The prompt files of that prompt, as the manifest recorded them.
    json promptFiles{ json::array() };

    // The model the recorded session ran against; empty when it could not be recovered.
    std::string modelName{};

    std::size_t turnsReplayed        = 0; // Turn lines that contributed messages to `history`.
    std::size_t userMessagesReplayed = 0; // User lines that contributed a message to `history`.
    std::size_t linesSkipped         = 0; // Lines that did not parse or could not be used.

    // The session ids this history was assembled from, newest first and ending with the oldest: the id asked for
    // followed by every session it continued. Empty when no manifest named a parent. A single id means the
    // history came from one file only.
    std::vector<std::string> sessionChain{};

    // One human-readable sentence per problem, already phrased for a user.
    std::vector<std::string> warnings{};

    bool manifestRead  = false;
    bool turnsFileRead = false;
};

// Reconstructs the session `sessionId` from the two artifacts in `directory`, `<id>_session.json` and
// `<id>_turns.jsonl`. Never throws for missing or malformed content: whatever could be read is returned, and every
// piece that was dropped is described in `warnings`. The history it returns is always acceptable to an
// OpenAI-style endpoint, so a request left unanswered by an interrupted write is not part of it, and a tool call whose
// recorded id is missing, blank or duplicated is given a deterministic id of this repository's own.
ReplayedSession LoadRecordedSession(std::filesystem::path const& directory, std::string_view sessionId);

// The ids of every recorded session in `directory`, sorted. Only the file names are looked at and no file is
// opened, which makes this the cheap enumeration.
std::vector<std::string> ListRecordedSessionIds(std::filesystem::path const& directory);
