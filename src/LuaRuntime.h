#pragma once

#include <FileValidation.h>
#include <JsonUtilities.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string_view>

// Run a Lua script in a sandbox and report the outcome as a tool-shaped JSON object.
//
// Every call creates a fresh `lua_State` and destroys it before returning, so no script can observe anything a
// previous script left behind. Only the `base`, `table`, `string`, `math`, `utf8` and `coroutine` standard
// libraries are opened, `print` is replaced by a capturing function that feeds the returned `output` field, a
// `json` table offers `encode`/`decode` for exact round-trips, and `dofile`, `loadfile`, `load`, `require`,
// `package`, `io`, `os` and `debug` are unreachable.
//
// On success the returned object is
//     {"ok":true, "status":"ok", "output":<captured print text>, "elapsedMs":<wall-clock ms>,
//      ["outputTruncated":true], ["result":<value>]}
// where `outputTruncated` appears only when the captured output hit its cap and `result` appears only when the
// chunk returned at least one value: one returned value becomes that value, several become a JSON array. The
// value is converted to JSON only when it is a nil, boolean, number, string or table of those; anything else is
// reported as an `unsupported_result` failure. A table whose keys are exactly the consecutive integers 1..n
// becomes a JSON array and any other table becomes a JSON object.
//
// On failure the returned object is
//     {"ok":false, "status":<status>, "error":<message>, "errorCode":<code>, "output":<captured print text>,
//      "elapsedMs":<wall-clock ms>}
// with `status` and `errorCode` both naming the cause ("invalid_argument", "too_long", "memory_limit",
// "syntax_error", "instruction_limit", "timeout", "lua_error", "unsupported_result" or "exception"). Lua-level
// failures are always a returned error pair, never an exception; only C++ allocation failure may throw.

// Fixed sandbox policy: the model never chooses any of these, so every script runs under the same limits.
constexpr std::size_t   LuaMaxScriptChars  = 20'000;
constexpr std::size_t   LuaMaxOutputChars  = 8'000;
constexpr std::size_t   LuaMaxResultDepth  = 32;
constexpr std::size_t   LuaMaxResultValues = 10'000;
constexpr std::uint64_t LuaMaxInstructions = 2'000'000;
constexpr std::size_t   LuaMaxHeapBytes    = 32u * 1024u * 1024u;

// Wall-clock policy: the caller may narrow the deadline for one call but never widen it past the fixed maximum.
constexpr std::chrono::milliseconds LuaDefaultTimeout{ 5000 };
constexpr std::chrono::milliseconds LuaMinTimeout{ 1 };
constexpr std::chrono::milliseconds LuaMaxTimeout{ 60'000 };

// Per-call options. The timeout is a wall-clock budget for the whole call, enforced by running the script on a
// worker thread and asking it to stop cooperatively once the deadline passes.
//
// `files` carries the capabilities the calling agent was itself granted, together with a copy of Kern's guarded
// filesystem: the guard object is copied into the run so that a worker the caller later detaches never reaches
// anything the caller owns. Nothing here is chosen by the model.
struct LuaFileAccess
{
    bool                read  = false;
    bool                write = false;
    ValidatedFileSystem fs{};
};

struct LuaRunOptions
{
    std::chrono::milliseconds timeout{ 5000 };
    LuaFileAccess             files{};
};

// Run one script in a fresh, sandboxed Lua state and return the tool-shaped result object described above.
// Lua-level failures (syntax, runtime, instruction budget, memory budget, timeout, unsupported return value) are
// a returned `error`/`errorCode` pair, never an exception; the only thing that may throw is allocation failure
// on the C++ side.
json RunLuaScript(std::string_view const code, LuaRunOptions const& options = {});
