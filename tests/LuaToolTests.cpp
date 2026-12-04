#include "Tools/lua.h"

#include "TestUtilities.h"

#include <cstdint>
#include <print>
#include <string>

int main()
{
    ToolsRuntimeContext const context{};

    std::println("a call without code is refused as invalid_argument");
    {
        json const result = LuaTool<LuaFileCapability::ReadWrite>(json::object(), context, std::string_view{});

        ExpectEqual(result["ok"].get<bool>(), false, "a call with no code must not report ok");
        ExpectEqual(result["errorCode"].get<std::string>(), std::string("invalid_argument"), "a call with no code must fail as invalid_argument");
        Expect(ToolResultError(result.dump()).has_value(), "a call with no code must look failed to the harness");
    }

    std::println("a call with an empty code is refused as invalid_argument");
    {
        json const result = LuaTool<LuaFileCapability::ReadWrite>(json{ { "code", "" } }, context, std::string_view{});

        ExpectEqual(result["ok"].get<bool>(), false, "a call with an empty code must not report ok");
        ExpectEqual(result["errorCode"].get<std::string>(), std::string("invalid_argument"), "a call with an empty code must fail as invalid_argument");
        Expect(ToolResultError(result.dump()).has_value(), "a call with an empty code must look failed to the harness");
    }

    std::println("a non-string code is refused as invalid_argument");
    {
        json const result = LuaTool<LuaFileCapability::ReadWrite>(json{ { "code", 42 } }, context, std::string_view{});

        ExpectEqual(result["ok"].get<bool>(), false, "a numeric code must not be accepted as a script");
        ExpectEqual(result["errorCode"].get<std::string>(), std::string("invalid_argument"), "a numeric code must fail as invalid_argument");
        Expect(ToolResultError(result.dump()).has_value(), "a numeric code must look failed to the harness");
    }

    std::println("a successful call returns the value of the script");
    {
        json const result = LuaTool<LuaFileCapability::ReadWrite>(json{ { "code", "return 6 * 7" } }, context, std::string_view{});

        ExpectEqual(result["ok"].get<bool>(), true, "a valid script must report ok");
        ExpectEqual(result["result"].get<std::int64_t>(), std::int64_t{ 42 }, "the script result must arrive in result");
        Expect(!ToolResultError(result.dump()).has_value(), "a successful call must not look failed to the harness");
    }

    std::println("a lua failure is passed through unchanged");
    {
        json const syntaxError = LuaTool<LuaFileCapability::ReadWrite>(json{ { "code", "return +" } }, context, std::string_view{});

        ExpectEqual(syntaxError["ok"].get<bool>(), false, "an unparsable script must not report ok");
        ExpectEqual(syntaxError["errorCode"].get<std::string>(), std::string("syntax_error"), "an unparsable script must keep its syntax_error code");
        Expect(ToolResultError(syntaxError.dump()).has_value(), "an unparsable script must look failed to the harness");

        json const endless = LuaTool<LuaFileCapability::ReadWrite>(json{ { "code", "while true do end" } }, context, std::string_view{});

        ExpectEqual(endless["ok"].get<bool>(), false, "an endless script must not report ok");
        ExpectEqual(endless["errorCode"].get<std::string>(), std::string("instruction_limit"), "an endless script must keep its instruction_limit code");
        Expect(ToolResultError(endless.dump()).has_value(), "an endless script must look failed to the harness");
    }

    std::println("unknown arguments are ignored because the sandbox policy is fixed");
    {
        json const result = LuaTool<LuaFileCapability::ReadWrite>(json{ { "code", "return 1" }, { "timeout", 5 }, { "path", "C:/x" } }, context, std::string_view{});

        ExpectEqual(result["ok"].get<bool>(), true, "extra arguments must not break a valid script");
        ExpectEqual(result["result"].get<std::int64_t>(), std::int64_t{ 1 }, "extra arguments must not change the result");
        Expect(!result.contains("timeout"), "an extra timeout argument must leave no trace in the result");
        Expect(!result.contains("path"), "an extra path argument must leave no trace in the result");
    }

    std::println("the definition declares one required and one optional parameter");
    {
        ExpectEqual(lua.name, std::string("lua"), "the tool must be named lua");
        ExpectEqual(lua.requiredParameters.size(), std::size_t{ 1 }, "lua must require exactly one parameter");
        ExpectEqual(std::get<StringToolParameter>(lua.requiredParameters.front()).name, std::string("code"),
                    "the required parameter must be the script itself");
        ExpectEqual(lua.optionalParameters.size(), std::size_t{ 1 }, "lua must declare exactly one optional parameter");
        ExpectEqual(std::get<IntegerToolParameter>(lua.optionalParameters.front()).name, std::string("timeoutMs"),
                    "the optional parameter must be the wall-clock limit");
        Expect(!lua.description.empty(), "lua must describe what it does");
        Expect(!lua.promptFragment.empty(), "lua must state where it belongs in the workflow");
    }

    std::println("the variant a session holds decides which file capabilities a script holds");
    {
        ExpectEqual(lua.name, std::string("lua"), "the read-write variant must be named lua");
        ExpectEqual(luaReadOnly.name, std::string("lua"), "the read-only variant must be named lua too, so the model sees one tool");

        // The read-only variant grants `file.read` only: the write functions do not exist in the table at all.
        json const refused = luaReadOnly.callTool(json{ { "code", "local ok, message = pcall(file.write, \"kern.txt\", \"x\") "
                                                                   "return type(file), type(file.read), type(file.write), type(file.append), ok, message" } },
                                                 context, std::string_view{});

        ExpectEqual(refused["ok"].get<bool>(), true, "a script under the read-only variant must be ok");
        ExpectEqual(refused["result"][0].get<std::string>(), std::string("table"), "the read-only variant must make the file table exist");
        ExpectEqual(refused["result"][1].get<std::string>(), std::string("function"), "the read-only variant must grant file.read");
        ExpectEqual(refused["result"][2].get<std::string>(), std::string("nil"), "the read-only variant must not expose file.write");
        ExpectEqual(refused["result"][3].get<std::string>(), std::string("nil"), "the read-only variant must not expose file.append");
        ExpectEqual(refused["result"][4].get<bool>(), false, "a read-only agent must not be able to write");
        Expect(refused["result"][5].is_string() && !refused["result"][5].get<std::string>().empty(),
               "the refused call must explain itself");

        // The read-write variant exposes all four file functions.
        json const granted = lua.callTool(json{ { "code", "return type(file), type(file.read), type(file.write), type(file.append)" } },
                                          context, std::string_view{});

        ExpectEqual(granted["ok"].get<bool>(), true, "a script under the read-write variant must be ok");
        ExpectEqual(granted["result"][0].get<std::string>(), std::string("table"), "the read-write variant must make the file table exist");
        ExpectEqual(granted["result"][1].get<std::string>(), std::string("function"), "the read-write variant must grant file.read");
        ExpectEqual(granted["result"][2].get<std::string>(), std::string("function"), "the read-write variant must grant file.write");
        ExpectEqual(granted["result"][3].get<std::string>(), std::string("function"), "the read-write variant must grant file.append");

        // The third instantiation proves the capability is the definition's, not the context's: it exposes no file table.
        json const absent = LuaTool<LuaFileCapability::None>(json{ { "code", "return type(file)" } }, context, std::string_view{});

        ExpectEqual(absent["ok"].get<bool>(), true, "a script under the no-capability variant must be ok");
        ExpectEqual(absent["result"].get<std::string>(), std::string("nil"), "no file capability must leave the file table absent");
    }

    std::println("All tests passed!");
    return 0;
}
