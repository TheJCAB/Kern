#pragma once

#include "Endpoint.h"
#include "JsonUtilities.h"
#include "SessionId.h"

#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

// Identifier of the running build, used to correlate transcripts with the binary that produced them.
inline constexpr std::string_view KernBuildId = __DATE__ " " __TIME__;

// Version of the transcript layout written by SessionRecorder; bumped when the manifest or turn-line keys change.
inline constexpr int SessionTranscriptSchemaVersion = 5;

// What produced the session: build, model, decoding parameters, endpoint and caps.
struct SessionProvenance
{
    std::string buildId{ KernBuildId };
    std::string modelName{};
    json        decoding{ json::object() };
    Endpoint    endpoint{};
    unsigned    maxTokens = 0;
    unsigned    maxTurns  = 0;
    // The id of the session this one continued, empty when it continued nothing.
    std::string resumedFrom{};
};

// What was fed into the session before the first turn.
struct SessionInputs
{
    std::string systemPrompt{};                  // Stored in full; no hashes are written.
    json        toolDefinitions{ json::array() };
    std::string userPrompt{};
    json        promptFiles{ json::array() };
};

// Writes two artifacts per session into one directory: <id>_session.json (the manifest, rewritten at
// start and at end) and <id>_turns.jsonl (append-only, one JSON object per line, each line carrying a
// `kind` of "user", "turn" or "compact"; assistant text, reasoning and tool results are stored in full, never
// truncated). Every write is best effort: a failure is logged as a warning, disables the recorder and
// never propagates.
class SessionRecorder
{
public:
    // `enabled` false makes every method a no-op; used by `--record off`.
    SessionRecorder(SessionIdentity identity,
                    SessionProvenance provenance,
                    SessionInputs inputs,
                    std::filesystem::path directory,
                    bool enabled = true);
    // Sets the decoding-parameters row of the manifest provenance. Must be called
    // before BeginSession; calls after BeginSession are ignored.
    void SetDecoding(json const& decoding);

    // Writes the manifest for the first time with "complete": false and no outcome. A second call is
    // ignored, so only the first user prompt and turn budget are recorded.
    void BeginSession(unsigned maxTurns, std::string_view userPrompt, json promptFiles = json::array());

    // Appends the prompt that started this run as its own line, so that the turns file records what the user asked
    // without anyone having to consult the manifest. Called for every prompt, not only the first.
    void RecordUserMessage(std::string_view prompt, json promptFiles = json::array());

    // Appends one line to the jsonl file; usage counters are normalised onto the line before it is written.
    void RecordTurn(json const& turn);

    // Records that the session compacted tool calls out of its conversation, so that replaying this transcript
    // reproduces the compacted conversation rather than the one before it. Ignored when recording is disabled.
    void RecordCompaction(json const& removedCallIds);

    // Rewrites the manifest with "complete": true and the supplied outcome object.
    void EndSession(json const& outcome);

    // Copies prompt, completion and total token counts out of "usage" onto "promptTokens",
    // "completionTokens" and "totalTokens", omitting any count that is not known.
    static void NormaliseTokenUsage(json& turn);

    // Reads one unsigned token count; returns nothing for missing members or for values that are not
    // non-negative integers that fit an unsigned.
    static std::optional<unsigned> ReadTokenCount(json const& usage, std::string_view key);

    // Returns the first known count over the half-open range of keys, skipping empty keys.
    static std::optional<unsigned> ReadAnyTokenCount(json const& usage, std::string_view const* begin, std::string_view const* end);

    // False once a write has failed; further calls then do nothing.
    bool Enabled() const;

    // Full path of the manifest, <directory>/<id>_session.json.
    std::filesystem::path const& ManifestPath() const;

private:
    // Builds and writes the manifest atomically; returns false (and disables the recorder) on failure.
    bool WriteManifest(bool complete, json const& outcome);

    // Logs a warning naming the artifact and the error, then stops all further writes.
    void Disable(std::string_view artifact, std::string_view error);

    SessionIdentity       m_identity;
    SessionProvenance     m_provenance;
    SessionInputs         m_inputs;
    std::filesystem::path m_directory;
    std::filesystem::path m_manifestPath;
    std::filesystem::path m_turnsPath;
    bool                  m_enabled = true;
    bool                  m_started = false;
};
