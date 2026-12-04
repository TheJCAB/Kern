#include <LuaRuntime.h>

#include <algorithm>
#include <atomic>
#include <charconv>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <format>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

// The Lua headers are C, so they must be included with C linkage.
extern "C"
{
#include <lauxlib.h>
#include <lua.h>
#include <lualib.h>
}

namespace
{
    // Per-call bookkeeping, pointed at by the Lua allocator and the instruction hook for the lifetime of the state.
    struct Script
    {
        std::string output;
        bool outputTruncated = false;
        bool outOfMemory = false;
        bool instructionLimitHit = false;
        bool timeoutHit = false;
        // Written by the watchdog on the caller thread and read only by the hook, which runs on the worker thread.
        std::atomic<bool> const* stopRequested = nullptr;
        // The capabilities of the calling agent and a copy of the guarded filesystem, owned by the worker itself.
        LuaFileAccess const* files = nullptr;
        std::size_t heapBytes = 0;
        std::uint64_t hooks = 0;
    };

    // The handshake between the caller, which owns the deadline, and the worker, which owns the Lua state.
    struct SharedRunState
    {
        std::atomic<bool>       stopRequested{ false };
        std::mutex              mutex;
        std::condition_variable ready;
        json                    result;
        bool                    finished = false;
    };

    constexpr char InstructionLimitMessage[] = "kern: the script exceeded its instruction budget";
    constexpr char TimeoutMessage[] = "kern: the script was stopped at the wall-clock deadline";
    constexpr int HookEveryInstructions = 1000;

    // How long the caller waits for a worker it asked to stop before it gives up on joining that worker.
    constexpr std::chrono::milliseconds StopGracePeriod{ 100 };

    std::int64_t ElapsedMs(std::chrono::steady_clock::time_point const start)
    {
        return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
    }

    // Failure with a status that doubles as its error code; the captured output so far is always reported.
    json Failure(std::string const& status,
                 std::string const& error,
                 std::string const& output,
                 std::int64_t const elapsedMs)
    {
        return { { "ok", false },
                 { "status", status },
                 { "error", error },
                 { "errorCode", status },
                 { "output", output },
                 { "elapsedMs", elapsedMs } };
    }

    std::string TopOfStackMessage(lua_State* state, char const* kind)
    {
        if (lua_type(state, -1) == LUA_TSTRING)
        {
            std::size_t length = 0;
            char const* text = lua_tolstring(state, -1, &length);
            return std::string(text, length);
        }
        return std::format("{} ({})", kind, luaL_typename(state, -1));
    }

    // Accounting allocator: it enforces the heap cap on the Lua side and refuses to grow past it, which makes Lua
    // raise a normal memory error that the pcall turns into a returned failure.
    void* LuaAllocate(void* userData, void* block, std::size_t oldSize, std::size_t newSize)
    {
        Script* script = static_cast<Script*>(userData);
        if (newSize == 0)
        {
            std::free(block);
            script->heapBytes -= std::min(oldSize, script->heapBytes);
            return nullptr;
        }

        std::size_t const base = script->heapBytes - std::min(oldSize, script->heapBytes);
        if (base + newSize > LuaMaxHeapBytes)
        {
            script->outOfMemory = true;
            return nullptr;
        }

        void* const resized = std::realloc(block, newSize);
        if (resized == nullptr)
        {
            script->outOfMemory = true;
            return nullptr;
        }

        script->heapBytes = base + newSize;
        return resized;
    }

    void LuaInstructionHook(lua_State* state, lua_Debug* /* debug */)
    {
        Script* script = static_cast<Script*>(*static_cast<Script**>(lua_getextraspace(state)));
        // A wall-clock stop is checked first, so that a script the watchdog interrupted is reported as a timeout
        // rather than as an instruction overrun.
        if (script->stopRequested != nullptr && script->stopRequested->load(std::memory_order_relaxed))
        {
            script->timeoutHit = true;
            luaL_error(state, "%s", TimeoutMessage);
        }
        ++script->hooks;
        if (script->hooks * static_cast<std::uint64_t>(HookEveryInstructions) > LuaMaxInstructions)
        {
            script->instructionLimitHit = true;
            luaL_error(state, "%s", InstructionLimitMessage);
        }
    }

    // Replacement for the global `print`: it captures the text instead of writing it anywhere.
    int LuaPrint(lua_State* state)
    {
        Script* script = static_cast<Script*>(lua_touserdata(state, lua_upvalueindex(1)));

        std::string line;
        int const arguments = lua_gettop(state);
        for (int i = 1; i <= arguments; ++i)
        {
            if (i > 1)
            {
                line.push_back('\t');
            }
            std::size_t length = 0;
            char const* text = luaL_tolstring(state, i, &length);
            if (text != nullptr)
            {
                line.append(text, length);
            }
            lua_pop(state, 1);
        }
        line.push_back('\n');

        std::size_t const room = LuaMaxOutputChars > script->output.size() ? LuaMaxOutputChars - script->output.size() : 0;
        if (line.size() <= room)
        {
            script->output.append(line);
        }
        else
        {
            script->output.append(line, 0, room);
            script->outputTruncated = true;
        }
        return 0;
    }

    // Defined after the converters they use, but registered by OpenSandbox, which therefore needs them declared.
    int LuaJsonEncode(lua_State* state);
    int LuaJsonDecode(lua_State* state);
    int LuaFileRead(lua_State* state);
    int LuaFileExists(lua_State* state);
    int LuaFileWrite(lua_State* state);
    int LuaFileAppend(lua_State* state);

    // The guarded filesystem and capabilities of the run, reached through the closure upvalue of each `file` function.
    LuaFileAccess const* FileAccessFromUpvalue(lua_State* state)
    {
        return static_cast<LuaFileAccess const*>(lua_touserdata(state, lua_upvalueindex(1)));
    }

    // Sets one `file` function, with the run's guarded filesystem and capabilities as its closure upvalue.
    void SetFileFunction(lua_State* state, char const* name, lua_CFunction function, LuaFileAccess const* files)
    {
        lua_pushlightuserdata(state, const_cast<LuaFileAccess*>(files));
        lua_pushcclosure(state, function, 1);
        lua_setfield(state, -2, name);
    }

    void OpenSandbox(lua_State* state, Script* script)
    {
        luaL_requiref(state, LUA_GNAME, luaopen_base, 1);
        lua_pop(state, 1);
        luaL_requiref(state, LUA_TABLIBNAME, luaopen_table, 1);
        lua_pop(state, 1);
        luaL_requiref(state, LUA_STRLIBNAME, luaopen_string, 1);
        lua_pop(state, 1);
        luaL_requiref(state, LUA_MATHLIBNAME, luaopen_math, 1);
        lua_pop(state, 1);
        luaL_requiref(state, LUA_UTF8LIBNAME, luaopen_utf8, 1);
        lua_pop(state, 1);
        luaL_requiref(state, LUA_COLIBNAME, luaopen_coroutine, 1);
        lua_pop(state, 1);

        // Defensive: base already omits these, but an upstream release could add one of them back.
        constexpr char const* removedGlobals[] = { "dofile", "loadfile", "load", "require", "package", "arg" };
        for (char const* name : removedGlobals)
        {
            lua_pushnil(state);
            lua_setglobal(state, name);
        }

        lua_pushlightuserdata(state, script);
        lua_pushcclosure(state, &LuaPrint, 1);
        lua_setglobal(state, "print");

        // `json.encode` and `json.decode` are the exact inverse of the tool's own conversion, so a value can make a
        // lossless round trip through JSON text.
        lua_createtable(state, 0, 2);
        lua_pushcclosure(state, &LuaJsonEncode, 0);
        lua_setfield(state, -2, "encode");
        lua_pushcclosure(state, &LuaJsonDecode, 0);
        lua_setfield(state, -2, "decode");
        lua_setglobal(state, "json");

        // The capability the tool variant fixes decides which functions exist at all, so a read-only agent has no
        // `file.write` to call rather than a `file.write` that refuses. Every path still goes through Kern's guarded
        // filesystem, and each function re-checks its own capability as defence in depth.
        if (script->files != nullptr && (script->files->read || script->files->write))
        {
            constexpr std::pair<char const*, lua_CFunction> readFunctions[] = {
                { "read", &LuaFileRead },
                { "exists", &LuaFileExists },
            };
            constexpr std::pair<char const*, lua_CFunction> writeFunctions[] = {
                { "write", &LuaFileWrite },
                { "append", &LuaFileAppend },
            };

            lua_createtable(state, 0, std::size(readFunctions) + std::size(writeFunctions));
            if (script->files->read)
            {
                for (auto const& [name, function] : readFunctions)
                {
                    SetFileFunction(state, name, function, script->files);
                }
            }
            if (script->files->write)
            {
                for (auto const& [name, function] : writeFunctions)
                {
                    SetFileFunction(state, name, function, script->files);
                }
            }
            lua_setglobal(state, "file");
        }
    }

    // Restores the Lua stack depth on every exit path, so a refused conversion cannot leave a caller's lua_next
    // iteration holding stale key and value slots.
    struct StackGuard
    {
        lua_State* state;
        int        top;

        explicit StackGuard(lua_State* const s) : state(s), top(lua_gettop(s)) {}

        StackGuard(StackGuard const&) = delete;
        StackGuard& operator=(StackGuard const&) = delete;

        ~StackGuard() { lua_settop(state, top); }
    };

    std::optional<json> ConvertLuaValue(lua_State*      state,
                                        int             index,
                                        std::size_t     depth,
                                        std::size_t&    nodes,
                                        std::string&    unsupportedReason,
                                        std::vector<void const*> const& path)
    {
        StackGuard const guard{ state };
        int const at = lua_absindex(state, index);

        ++nodes;
        if (nodes > LuaMaxResultValues)
        {
            unsupportedReason = std::format("the value holds more than {} entries", LuaMaxResultValues);
            return std::nullopt;
        }
        if (depth > LuaMaxResultDepth)
        {
            unsupportedReason = std::format("the value is nested deeper than {} levels", LuaMaxResultDepth);
            return std::nullopt;
        }

        switch (lua_type(state, at))
        {
        case LUA_TNIL:
            return json(nullptr);

        case LUA_TBOOLEAN:
            return json(lua_toboolean(state, at) != 0);

        case LUA_TNUMBER:
            if (lua_isinteger(state, at) != 0)
            {
                return json(static_cast<std::int64_t>(lua_tointeger(state, at)));
            }
            return json(static_cast<double>(lua_tonumber(state, at)));

        case LUA_TSTRING:
        {
            std::size_t length = 0;
            char const* text = lua_tolstring(state, at, &length);
            return json(std::string(text, length));
        }

        case LUA_TTABLE:
        {
            int const   table    = lua_absindex(state, at);
            void const* identity = lua_topointer(state, table);
            if (std::ranges::find(path, identity) != path.end())
            {
                unsupportedReason = "the table refers to itself";
                return std::nullopt;
            }

            std::vector<void const*> nested = path;
            nested.push_back(identity);

            std::vector<std::pair<json, json>> entries;
            lua_pushnil(state);
            while (lua_next(state, table) != 0)
            {
                // Convert from copies, because a conversion must never disturb the key lua_next is iterating on.
                lua_pushvalue(state, -2);
                lua_pushvalue(state, -2);
                auto key = ConvertLuaValue(state, lua_gettop(state) - 1, depth + 1, nodes, unsupportedReason, nested);
                if (!key)
                {
                    return std::nullopt;
                }
                auto value = ConvertLuaValue(state, lua_gettop(state), depth + 1, nodes, unsupportedReason, nested);
                if (!value)
                {
                    return std::nullopt;
                }
                entries.emplace_back(std::move(*key), std::move(*value));
                lua_pop(state, 3);
            }

            bool integerKeys = true;
            for (auto const& entry : entries)
            {
                if (!entry.first.is_number_integer())
                {
                    integerKeys = false;
                    break;
                }
            }
            if (integerKeys)
            {
                std::ranges::sort(entries, [](auto const& left, auto const& right) {
                    return left.first.template get<std::int64_t>() < right.first.template get<std::int64_t>();
                });

                bool sequence = true;
                for (std::size_t i = 0; i < entries.size(); ++i)
                {
                    if (entries[i].first.template get<std::int64_t>() != static_cast<std::int64_t>(i + 1))
                    {
                        sequence = false;
                        break;
                    }
                }
                if (sequence)
                {
                    json array = json::array();
                    for (auto& entry : entries)
                    {
                        array.push_back(std::move(entry.second));
                    }
                    return array;
                }
            }

            std::vector<std::pair<std::string, json>> members;
            members.reserve(entries.size());
            for (auto& entry : entries)
            {
                std::string name = entry.first.is_string() ? entry.first.get<std::string>() : entry.first.dump();
                members.emplace_back(std::move(name), std::move(entry.second));
            }
            if (!integerKeys)
            {
                std::ranges::sort(members, {}, &std::pair<std::string, json>::first);
            }

            json object = json::object();
            for (auto& member : members)
            {
                object[member.first] = std::move(member.second);
            }
            return object;
        }

        default:
            unsupportedReason = std::format("unsupported Lua value of type {}", luaL_typename(state, at));
            return std::nullopt;
        }
    }

    // Whether an object key is exactly a canonical non-negative decimal integer, which is what a Lua integer key
    // turns into when a table is read as a JSON object: digits only, no sign, no exponent and no leading zero.
    bool IntegerKeyValue(std::string_view const key, std::int64_t& value)
    {
        if (key.empty() || (key.size() > 1 && key.front() == '0'))
        {
            return false;
        }
        if (!std::ranges::all_of(key, [](char const digit) { return digit >= '0' && digit <= '9'; }))
        {
            return false;
        }
        char const* const first = key.data();
        char const* const last  = first + key.size();
        auto const        parsed = std::from_chars(first, last, value);
        return parsed.ec == std::errc{} && parsed.ptr == last;
    }

    // Pushes a JSON value as the Lua value it was converted from: a JSON array becomes a 1-based sequence and an
    // object key that is a canonical non-negative decimal integer becomes an integer key again, so that a mixed-key
    // table survives a JSON round trip with the key types it had.
    void PushJsonValue(lua_State* state, json const& value, std::size_t const depth = 0)
    {
        if (depth > LuaMaxResultDepth)
        {
            luaL_error(state, "the JSON value is nested deeper than %d levels", static_cast<int>(LuaMaxResultDepth));
            return;
        }
        luaL_checkstack(state, 2, "the JSON value is too large to push");

        if (value.is_null())
        {
            lua_pushnil(state);
        }
        else if (value.is_boolean())
        {
            lua_pushboolean(state, value.get<bool>() ? 1 : 0);
        }
        else if (value.is_number_unsigned())
        {
            auto const number = value.get<std::uint64_t>();
            if (number <= static_cast<std::uint64_t>(std::numeric_limits<lua_Integer>::max()))
            {
                lua_pushinteger(state, static_cast<lua_Integer>(number));
            }
            else
            {
                // Beyond the integer range Lua keeps the nearest float rather than wrapping around.
                lua_pushnumber(state, static_cast<lua_Number>(number));
            }
        }
        else if (value.is_number_integer())
        {
            lua_pushinteger(state, static_cast<lua_Integer>(value.get<std::int64_t>()));
        }
        else if (value.is_number_float())
        {
            lua_pushnumber(state, static_cast<lua_Number>(value.get<double>()));
        }
        else if (value.is_string())
        {
            auto const text = value.get<std::string>();
            lua_pushlstring(state, text.data(), text.size());
        }
        else if (value.is_array())
        {
            lua_createtable(state, static_cast<int>(value.size()), 0);
            std::size_t index = 0;
            for (auto const& element : value)
            {
                PushJsonValue(state, element, depth + 1);
                lua_rawseti(state, -2, static_cast<lua_Integer>(++index));
            }
        }
        else if (value.is_object())
        {
            lua_createtable(state, 0, static_cast<int>(value.size()));
            for (auto const& [key, member] : value.items())
            {
                std::int64_t integerKey = 0;
                PushJsonValue(state, member, depth + 1);
                if (IntegerKeyValue(key, integerKey))
                {
                    lua_pushinteger(state, static_cast<lua_Integer>(integerKey));
                    lua_insert(state, -2);
                    lua_rawset(state, -3);
                }
                else
                {
                    lua_setfield(state, -2, key.c_str());
                }
            }
        }
        else
        {
            luaL_error(state, "cannot push a JSON value of type %s into Lua", value.type_name());
        }
    }

    // json.encode(value): the JSON text of a Lua value, using the same conversion the tool itself returns.
    int LuaJsonEncode(lua_State* state)
    {
        luaL_checkany(state, 1);

        std::size_t nodes = 0;
        std::string unsupportedReason;
        auto const value = ConvertLuaValue(state, 1, 0, nodes, unsupportedReason, std::vector<void const*>{});
        if (!value)
        {
            return luaL_error(state, "json.encode: %s", unsupportedReason.c_str());
        }

        std::string const text = value->dump();
        lua_pushlstring(state, text.data(), text.size());
        return 1;
    }

    // json.decode(text): the Lua value a JSON text describes, as the exact inverse of the tool's conversion.
    int LuaJsonDecode(lua_State* state)
    {
        std::size_t length = 0;
        char const* text = luaL_checklstring(state, 1, &length);

        json parsed;
        try
        {
            parsed = json::parse(text, text + length);
        }
        catch (json::exception const& e)
        {
            return luaL_error(state, "json.decode: invalid JSON: %s", e.what());
        }

        PushJsonValue(state, parsed);
        return 1;
    }

    // A refused path or a failed read becomes `nil, message`, so a guardrail never throws inside the Lua worker.
    void PushFailureMessage(lua_State* state, std::string const& message)
    {
        lua_pushnil(state);
        lua_pushlstring(state, message.data(), message.size());
    }

    // The path argument, as the other tools take it: a plain string handed to the guarded filesystem, which is what
    // resolves a relative path against its own roots.
    std::filesystem::path CheckedPathArgument(lua_State* state)
    {
        std::size_t length = 0;
        char const* text = luaL_checklstring(state, 1, &length);
        return std::filesystem::path(std::string(text, length));
    }

    // file.read(path): the text of a file, or nil, message. Read capability only.
    int LuaFileRead(lua_State* state)
    {
        LuaFileAccess const* files = FileAccessFromUpvalue(state);
        if (files == nullptr || !files->read)
        {
            return luaL_error(state, "file.read is not available to this agent");
        }

        try
        {
            std::string const text = files->fs.ReadTextFile(CheckedPathArgument(state));
            lua_pushlstring(state, text.data(), text.size());
            return 1;
        }
        catch (std::exception const& e)
        {
            PushFailureMessage(state, e.what());
            return 2;
        }
    }

    // file.exists(path): whether a file exists, or nil, message. Guarded by the read capability and by the same
    // path validation the reading functions use, so a rejected path is reported rather than thrown.
    int LuaFileExists(lua_State* state)
    {
        LuaFileAccess const* files = FileAccessFromUpvalue(state);
        if (files == nullptr || !files->read)
        {
            return luaL_error(state, "file.exists is not available to this agent");
        }

        try
        {
            std::filesystem::path const path = files->fs.ValidatePath(CheckedPathArgument(state));
            lua_pushboolean(state, std::filesystem::exists(path) ? 1 : 0);
            return 1;
        }
        catch (std::exception const& e)
        {
            PushFailureMessage(state, e.what());
            return 2;
        }
    }

    // file.write(path, content): true, or nil, message. Write capability only, and the guarded filesystem decides
    // whether the path may be written at all.
    int LuaFileWrite(lua_State* state)
    {
        LuaFileAccess const* files = FileAccessFromUpvalue(state);
        if (files == nullptr || !files->write)
        {
            return luaL_error(state, "file.write is not available to this agent");
        }

        std::size_t length = 0;
        char const* content = luaL_checklstring(state, 2, &length);
        std::string const text(content, length);

        try
        {
            files->fs.WriteTextFile(CheckedPathArgument(state), text);
            lua_pushboolean(state, 1);
            return 1;
        }
        catch (std::exception const& e)
        {
            PushFailureMessage(state, e.what());
            return 2;
        }
    }

    // file.append(path, content): true, or nil, message. Implemented as read-then-write through the guarded
    // filesystem, so the same guard makes both decisions and no write ever bypasses it.
    int LuaFileAppend(lua_State* state)
    {
        LuaFileAccess const* files = FileAccessFromUpvalue(state);
        if (files == nullptr || !files->write)
        {
            return luaL_error(state, "file.append is not available to this agent");
        }

        std::size_t length = 0;
        char const* content = luaL_checklstring(state, 2, &length);
        std::string const added(content, length);

        try
        {
            std::filesystem::path const path = CheckedPathArgument(state);
            std::string combined;
            std::filesystem::path const resolved = files->fs.ValidatePath(path);
            if (std::filesystem::exists(resolved))
            {
                combined = files->fs.ReadTextFile(path);
            }
            combined.append(added);
            files->fs.WriteTextFile(path, combined);
            lua_pushboolean(state, 1);
            return 1;
        }
        catch (std::exception const& e)
        {
            PushFailureMessage(state, e.what());
            return 2;
        }
    }

    json UnsupportedResult(std::string const& reason, std::string const& output, std::int64_t const elapsedMs)
    {
        return Failure(
            "unsupported_result",
            std::format("{}; return a string, number, boolean or table instead", reason),
            output,
            elapsedMs);
    }

    // The whole sandboxed run. It creates and destroys its own lua_State, so unwinding and reclamation are
    // single-threaded, and it never lets an exception escape to the caller's thread.
    void RunLuaScriptOnWorker(std::string_view const code, LuaRunOptions const* options, SharedRunState& shared, json& outResult)
    {
        auto const start = std::chrono::steady_clock::now();

        // Declared before the state holder so that the state is closed before the bookkeeping it points into dies.
        Script script;

        struct StateHolder
        {
            lua_State* state = nullptr;

            StateHolder() = default;
            StateHolder(StateHolder const&) = delete;
            StateHolder(StateHolder&&) = delete;
            StateHolder& operator=(StateHolder const&) = delete;
            StateHolder& operator=(StateHolder&&) = delete;

            ~StateHolder()
            {
                if (state != nullptr)
                {
                    lua_close(state);
                }
            }
        };

        try
        {
            StateHolder holder;
            script.stopRequested = &shared.stopRequested;
            script.files = &options->files;

            holder.state = lua_newstate(&LuaAllocate, &script, 0);
            if (holder.state == nullptr)
            {
                outResult = Failure(
                    "memory_limit",
                    std::format("the script could not start within the Lua memory budget of {} bytes", LuaMaxHeapBytes),
                    script.output,
                    ElapsedMs(start));
                return;
            }

            *static_cast<Script**>(lua_getextraspace(holder.state)) = &script;
            lua_sethook(holder.state, &LuaInstructionHook, LUA_MASKCOUNT, HookEveryInstructions);
            OpenSandbox(holder.state, &script);

            int const base = lua_gettop(holder.state);
            int const loaded = luaL_loadbufferx(holder.state, code.data(), code.size(), "=script", "t");
            if (loaded != 0)
            {
                outResult = Failure("syntax_error", TopOfStackMessage(holder.state, "syntax error"), script.output, ElapsedMs(start));
                return;
            }

            int const called = lua_pcall(holder.state, 0, LUA_MULTRET, 0);
            if (called != 0)
            {
                std::string status = "lua_error";
                std::string error = TopOfStackMessage(holder.state, "Lua error");
                if (script.timeoutHit)
                {
                    // The watchdog's stop wins over every budget, which the hook may have tripped in the same step.
                    status = "timeout";
                    error = TimeoutMessage;
                }
                else if (script.instructionLimitHit)
                {
                    status = "instruction_limit";
                }
                else if (script.outOfMemory)
                {
                    status = "memory_limit";
                }
                outResult = Failure(status, error, script.output, ElapsedMs(start));
                return;
            }

            int const resultCount = lua_gettop(holder.state) - base;
            json result = { { "ok", true }, { "status", "ok" }, { "output", script.output }, { "elapsedMs", ElapsedMs(start) } };
            if (script.outputTruncated)
            {
                result["outputTruncated"] = true;
            }

            if (resultCount == 1)
            {
                std::size_t nodes = 0;
                std::string unsupportedReason;
                auto const value =
                    ConvertLuaValue(holder.state, base + 1, 0, nodes, unsupportedReason, std::vector<void const*>{});
                if (!value)
                {
                    outResult = UnsupportedResult(unsupportedReason, script.output, ElapsedMs(start));
                    return;
                }
                result["result"] = *value;
            }
            else if (resultCount > 1)
            {
                std::size_t nodes = 0;
                std::string unsupportedReason;
                json values = json::array();
                for (int i = base + 1; i <= base + resultCount; ++i)
                {
                    auto const value =
                        ConvertLuaValue(holder.state, i, 0, nodes, unsupportedReason, std::vector<void const*>{});
                    if (!value)
                    {
                        outResult = UnsupportedResult(unsupportedReason, script.output, ElapsedMs(start));
                        return;
                    }
                    values.push_back(*value);
                }
                result["result"] = std::move(values);
            }

            outResult = std::move(result);
        }
        catch (std::exception const& e)
        {
            outResult = Failure("exception", e.what(), script.output, ElapsedMs(start));
        }
        catch (...)
        {
            outResult = Failure("exception", "an unknown error escaped the Lua worker", script.output, ElapsedMs(start));
        }
    }
}

// Called from the patched Lua C string library (lstrlib.c) at the entry of its pattern matcher, which can
// backtrack for a very long time inside one C call and so never gives the instruction hook a chance to run.
extern "C" void kern_lua_check_abort(lua_State* state)
{
    Script* script = static_cast<Script*>(*static_cast<Script**>(lua_getextraspace(state)));
    if (script == nullptr)
    {
        return;
    }
    // Mirrors the wall-clock branch of the instruction hook, so an interrupted matcher is reported as a timeout.
    if (script->stopRequested != nullptr && script->stopRequested->load(std::memory_order_relaxed))
    {
        script->timeoutHit = true;
        luaL_error(state, "%s", TimeoutMessage);
    }
}
json RunLuaScript(std::string_view const code, LuaRunOptions const& options)
{
    auto const start = std::chrono::steady_clock::now();

    if (code.empty())
    {
        return Failure("invalid_argument", "code is required: the Lua script to run", "", ElapsedMs(start));
    }
    if (code.size() > LuaMaxScriptChars)
    {
        return Failure(
            "too_long",
            std::format("the script is {} characters long, which exceeds the limit of {}", code.size(), LuaMaxScriptChars),
            "",
            ElapsedMs(start));
    }

    std::chrono::milliseconds const timeout = std::clamp(options.timeout, LuaMinTimeout, LuaMaxTimeout);

    // Owned by the shared pointer and by the thread object, so the worker keeps everything it reads alive even when
    // the caller gives up on it and detaches.
    auto const shared = std::make_shared<SharedRunState>();
    auto const source = std::make_shared<std::string const>(code);
    // Copied by value so that a worker the caller later detaches never reaches the caller's own options object.
    auto const settings = std::make_shared<LuaRunOptions const>(options);

    std::thread worker{ [shared, source, settings]
    {
        json result;
        RunLuaScriptOnWorker(*source, settings.get(), *shared, result);
        {
            std::lock_guard const lock{ shared->mutex };
            shared->result = std::move(result);
            shared->finished = true;
        }
        shared->ready.notify_all();
    } };

    // Measured from just before the worker starts, so a timeout reports the deadline it waited for.
    std::int64_t const deadlineMs = std::chrono::duration_cast<std::chrono::milliseconds>(timeout).count();
    bool              timedOut = false;
    json              answer;

    {
        std::unique_lock lock{ shared->mutex };
        auto const       deadline = start + timeout;
        if (shared->ready.wait_until(lock, deadline, [&shared] { return shared->finished; }))
        {
            answer = shared->result;
        }
        else
        {
            // The deadline passed: ask the worker to stop and give it a short grace period to report on its own.
            shared->stopRequested = true;
            if (shared->ready.wait_for(lock, StopGracePeriod, [&shared] { return shared->finished; }))
            {
                // A call that completes inside the grace period is reported as the completed call it is.
                answer = shared->result;
            }
            else
            {
                timedOut = true;
            }
        }
    }

    if (timedOut)
    {
        // Never join a thread that is still running: it owns the state and finishes on its own.
        worker.detach();
        return Failure("timeout", std::format("the script did not finish within {} ms", deadlineMs), "", deadlineMs);
    }

    worker.join();
    return answer;
}
