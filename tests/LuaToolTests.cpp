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
        json const result = LuaTool(json::object(), context, std::string_view{});

        ExpectEqual(result["ok"].get<bool>(), false, "a call with no code must not report ok");
        ExpectEqual(result["errorCode"].get<std::string>(), std::string("invalid_argument"), "a call with no code must fail as invalid_argument");
        Expect(ToolResultError(result.dump()).has_value(), "a call with no code must look failed to the harness");
    }

    std::println("a call with an empty code is refused as invalid_argument");
    {
        json const result = LuaTool(json{ { "code", "" } }, context, std::string_view{});

        ExpectEqual(result["ok"].get<bool>(), false, "a call with an empty code must not report ok");
        ExpectEqual(result["errorCode"].get<std::string>(), std::string("invalid_argument"), "a call with an empty code must fail as invalid_argument");
        Expect(ToolResultError(result.dump()).has_value(), "a call with an empty code must look failed to the harness");
    }

    std::println("a non-string code is refused as invalid_argument");
    {
        json const result = LuaTool(json{ { "code", 42 } }, context, std::string_view{});

        ExpectEqual(result["ok"].get<bool>(), false, "a numeric code must not be accepted as a script");
        ExpectEqual(result["errorCode"].get<std::string>(), std::string("invalid_argument"), "a numeric code must fail as invalid_argument");
        Expect(ToolResultError(result.dump()).has_value(), "a numeric code must look failed to the harness");
    }

    std::println("a successful call returns the value of the script");
    {
        json const result = LuaTool(json{ { "code", "return 6 * 7" } }, context, std::string_view{});

        ExpectEqual(result["ok"].get<bool>(), true, "a valid script must report ok");
        ExpectEqual(result["result"].get<std::int64_t>(), std::int64_t{ 42 }, "the script result must arrive in result");
        Expect(!ToolResultError(result.dump()).has_value(), "a successful call must not look failed to the harness");
    }

    std::println("a lua failure is passed through unchanged");
    {
        json const syntaxError = LuaTool(json{ { "code", "return +" } }, context, std::string_view{});

        ExpectEqual(syntaxError["ok"].get<bool>(), false, "an unparsable script must not report ok");
        ExpectEqual(syntaxError["errorCode"].get<std::string>(), std::string("syntax_error"), "an unparsable script must keep its syntax_error code");
        Expect(ToolResultError(syntaxError.dump()).has_value(), "an unparsable script must look failed to the harness");

        json const endless = LuaTool(json{ { "code", "while true do end" } }, context, std::string_view{});

        ExpectEqual(endless["ok"].get<bool>(), false, "an endless script must not report ok");
        ExpectEqual(endless["errorCode"].get<std::string>(), std::string("instruction_limit"), "an endless script must keep its instruction_limit code");
        Expect(ToolResultError(endless.dump()).has_value(), "an endless script must look failed to the harness");
    }

    std::println("unknown arguments are ignored because the sandbox policy is fixed");
    {
        json const result = LuaTool(json{ { "code", "return 1" }, { "timeout", 5 }, { "path", "C:/x" } }, context, std::string_view{});

        ExpectEqual(result["ok"].get<bool>(), true, "extra arguments must not break a valid script");
        ExpectEqual(result["result"].get<std::int64_t>(), std::int64_t{ 1 }, "extra arguments must not change the result");
        Expect(!result.contains("timeout"), "an extra timeout argument must leave no trace in the result");
        Expect(!result.contains("path"), "an extra path argument must leave no trace in the result");
    }

    std::println("the definition declares exactly one required parameter");
    {
        ExpectEqual(lua.name, std::string("lua"), "the tool must be named lua");
        ExpectEqual(lua.requiredParameters.size(), std::size_t{ 1 }, "lua must require exactly one parameter");
        Expect(lua.optionalParameters.empty(), "lua must declare no optional parameter");
        ExpectEqual(std::get<StringToolParameter>(lua.requiredParameters.front()).name, std::string("code"),
                    "the required parameter must be the script itself");
        Expect(!lua.description.empty(), "lua must describe what it does");
        Expect(!lua.promptFragment.empty(), "lua must state where it belongs in the workflow");
    }

    std::println("All tests passed!");
    return 0;
}
