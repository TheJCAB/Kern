#include <LuaRuntime.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <format>
#include <optional>
#include <string>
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
        std::size_t heapBytes = 0;
        std::uint64_t hooks = 0;
    };

    constexpr char InstructionLimitMessage[] = "kern: the script exceeded its instruction budget";
    constexpr int HookEveryInstructions = 1000;

    // Failure with a status that doubles as its error code; the captured output so far is always reported.
    json Failure(std::string const& status, std::string const& error, std::string const& output)
    {
        return {{"ok", false}, {"status", status}, {"error", error}, {"errorCode", status}, {"output", output}};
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
        constexpr char const* removedGlobals[] = {"dofile", "loadfile", "load", "require", "package"};
        for (char const* name : removedGlobals)
        {
            lua_pushnil(state);
            lua_setglobal(state, name);
        }

        lua_pushlightuserdata(state, script);
        lua_pushcclosure(state, &LuaPrint, 1);
        lua_setglobal(state, "print");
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
            unsupportedReason = std::format("the returned value holds more than {} entries", LuaMaxResultValues);
            return std::nullopt;
        }
        if (depth > LuaMaxResultDepth)
        {
            unsupportedReason = std::format("the returned value is nested deeper than {} levels", LuaMaxResultDepth);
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
                unsupportedReason = "the returned table refers to itself";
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

    json UnsupportedResult(std::string const& reason, std::string const& output)
    {
        return Failure(
            "unsupported_result",
            std::format("{}; return a string, number, boolean or table instead", reason),
            output);
    }
}

json RunLuaScript(std::string_view const code)
{
    if (code.empty())
    {
        return Failure("invalid_argument", "code is required: the Lua script to run", "");
    }
    if (code.size() > LuaMaxScriptChars)
    {
        return Failure(
            "too_long",
            std::format("the script is {} characters long, which exceeds the limit of {}", code.size(), LuaMaxScriptChars),
            "");
    }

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
    StateHolder holder;

    try
    {
        holder.state = lua_newstate(&LuaAllocate, &script, 0);
        if (holder.state == nullptr)
        {
            return Failure(
                "memory_limit",
                std::format("the script could not start within the Lua memory budget of {} bytes", LuaMaxHeapBytes),
                script.output);
        }

        *static_cast<Script**>(lua_getextraspace(holder.state)) = &script;
        lua_sethook(holder.state, &LuaInstructionHook, LUA_MASKCOUNT, HookEveryInstructions);
        OpenSandbox(holder.state, &script);

        int const base = lua_gettop(holder.state);
        int const loaded = luaL_loadbufferx(holder.state, code.data(), code.size(), "=script", "t");
        if (loaded != 0)
        {
            return Failure("syntax_error", TopOfStackMessage(holder.state, "syntax error"), script.output);
        }

        int const called = lua_pcall(holder.state, 0, LUA_MULTRET, 0);
        if (called != 0)
        {
            std::string status = "lua_error";
            if (script.instructionLimitHit)
            {
                status = "instruction_limit";
            }
            else if (script.outOfMemory)
            {
                status = "memory_limit";
            }
            return Failure(status, TopOfStackMessage(holder.state, "Lua error"), script.output);
        }

        int const resultCount = lua_gettop(holder.state) - base;
        json result = {{"ok", true}, {"status", "ok"}, {"output", script.output}};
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
                return UnsupportedResult(unsupportedReason, script.output);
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
                    return UnsupportedResult(unsupportedReason, script.output);
                }
                values.push_back(*value);
            }
            result["result"] = std::move(values);
        }

        return result;
    }
    catch (std::exception const& e)
    {
        return Failure("exception", e.what(), script.output);
    }
}
