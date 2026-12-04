cmake_minimum_required(VERSION 3.30 FATAL_ERROR)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

project(kern LANGUAGES CXX C)

enable_testing()

include(GNUInstallDirs)

# Kern's own code is held to warnings-as-errors. This is deliberately NOT add_compile_options: that is directory
# scoped, so it would also land on third-party targets compiled in this directory (lua_engine), whose /W0 /WX-
# cannot remove it and instead produces a D9025 "overriding" warning for every one of their source files. The
# policy is applied instead as a PUBLIC usage requirement on the library targets Kern owns, so it reaches their
# own sources and every consumer of them, and reaches no third-party target.
if(MSVC)
    set(KERN_WARNING_OPTIONS /W4 /WX)
elseif(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU|AppleClang")
    set(KERN_WARNING_OPTIONS -Wall -Wextra -Wpedantic -Werror)
endif()

# download CPM.cmake
file(
    DOWNLOAD
        https://github.com/cpm-cmake/CPM.cmake/releases/download/v0.43.1/CPM.cmake
        ${CMAKE_CURRENT_BINARY_DIR}/cmake/CPM.cmake
    EXPECTED_HASH SHA256=1c40fc102ce9625d7de7eb14f541cab30cc3138dca627f0b0ec40293ce6c2934
)
include(${CMAKE_CURRENT_BINARY_DIR}/cmake/CPM.cmake)

CPMAddPackage(URI "gh:nlohmann/json@3.12.0" OPTIONS "JSON_BuildTests OFF")

# HTTPS is mandatory: API keys must never travel over unencrypted connections to remote services.
CPMAddPackage(NAME httplib GITHUB_REPOSITORY yhirose/cpp-httplib VERSION 0.51.0 OPTIONS "HTTPLIB_REQUIRE_OPENSSL ON" "HTTPLIB_INSTALL OFF")

CPMAddPackage(
    NAME lua
    URL https://www.lua.org/ftp/lua-5.5.1.tar.gz
    URL_HASH SHA256=1c4b4068d67061f2a2231ad2b5422e77acea1487ea9890f6320af614f4373dce
    DOWNLOAD_ONLY YES
)

if(NOT TARGET lua_engine)
    # A glob is acceptable here and only here: the file set differs between Lua releases, and the tree is third party.
    file(GLOB lua_engine_sources CONFIGURE_DEPENDS ${lua_SOURCE_DIR}/src/*.c)
    list(REMOVE_ITEM lua_engine_sources
         ${lua_SOURCE_DIR}/src/lua.c
         ${lua_SOURCE_DIR}/src/luac.c
         ${lua_SOURCE_DIR}/src/onelua.c
         ${lua_SOURCE_DIR}/src/ltests.c)

    add_library(lua_engine STATIC ${lua_engine_sources})

    target_include_directories(lua_engine SYSTEM PUBLIC ${lua_SOURCE_DIR}/src)

    # Third-party code must not be held to this workspace's warnings-as-errors policy.
    if(MSVC)
        target_compile_options(lua_engine PRIVATE /W0 /WX-)
    else()
        target_compile_options(lua_engine PRIVATE -w -Wno-error)
    endif()

endif()

# Everything the program does lives in this static library, so that the tests link the same translation units
# instead of compiling them a second time.
add_library(kern_core STATIC
    src/BuildCommand.cpp        src/BuildCommand.h
    src/Credentials.cpp         src/Credentials.h
    src/CommandLine.cpp         src/CommandLine.h
    src/Endpoint.cpp            src/Endpoint.h
    src/FileUtilities.cpp       src/FileUtilities.h
    src/FileValidation.cpp      src/FileValidation.h
    src/Logging.cpp             src/Logging.h
    src/LuaRuntime.cpp          src/LuaRuntime.h
    src/NetworkUtilities.cpp    src/NetworkUtilities.h
    src/PromptCommand.cpp       src/PromptCommand.h
    src/PromptFileStaging.cpp   src/PromptFileStaging.h
    src/RunProcess.cpp          src/RunProcess.h
    src/RuntimePaths.cpp        src/RuntimePaths.h
    src/Services.cpp            src/Services.h
    src/SleepInhibitor.cpp      src/SleepInhibitor.h
    src/StringUtilities.cpp     src/StringUtilities.h
    src/ToolUtilities.cpp       src/ToolUtilities.h
    src/XmlToolCallParser.cpp   src/XmlToolCallParser.h

    src/ChatTransport.cpp       src/ChatTransport.h
    src/Conversation.cpp        src/Conversation.h
    src/LogFile.cpp             src/LogFile.h
    src/ModelResponse.cpp       src/ModelResponse.h
    src/Session.cpp             src/Session.h
    src/SessionReplay.cpp       src/SessionReplay.h
    src/SessionId.cpp           src/SessionId.h
    src/SessionRecorder.cpp     src/SessionRecorder.h
    src/TokenUsage.cpp          src/TokenUsage.h
    src/TokenLimitRecovery.cpp  src/TokenLimitRecovery.h
    src/ErrorRecovery.cpp       src/ErrorRecovery.h
    src/TurnLimitRecovery.cpp   src/TurnLimitRecovery.h
    src/TurnRecord.cpp          src/TurnRecord.h

    src/Tools/build.h
    src/Tools/compact.h
    src/Tools/delete_file.h
    src/Tools/edit_file_lines.h
    src/Tools/git.h
    src/Tools/glob.h
    src/Tools/grep.h
    src/Tools/historian.h
    src/Tools/implement.h
    src/Tools/lua.h
    src/Tools/note.h
    src/Tools/read_file_chunk.h
    src/Tools/research.h
    src/Tools/write_file.h
)

target_compile_features(kern_core PUBLIC cxx_std_23)

target_compile_options(kern_core PUBLIC ${KERN_WARNING_OPTIONS})

target_include_directories(kern_core PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src>)

target_link_libraries(kern_core PUBLIC nlohmann_json::nlohmann_json httplib::httplib lua_engine)

# Where the installed program keeps its runtime data (system prompts), under the install prefix.
set(KERN_INSTALL_DATA_SUBDIRECTORY ${CMAKE_INSTALL_DATADIR}/kern/data)

# The same directory expressed relative to the directory that holds the installed executable, so that no
# install prefix is ever compiled into the program and an installed tree can be moved or copied freely.
if(IS_ABSOLUTE "${CMAKE_INSTALL_BINDIR}" OR IS_ABSOLUTE "${CMAKE_INSTALL_DATADIR}")
    set(KERN_INSTALL_DATA_DIR_RELATIVE "")
else()
    file(RELATIVE_PATH KERN_INSTALL_DATA_DIR_RELATIVE
         "/kern-install-prefix/${CMAKE_INSTALL_BINDIR}"
         "/kern-install-prefix/${KERN_INSTALL_DATA_SUBDIRECTORY}")
endif()

target_compile_definitions(kern_core PRIVATE KERN_INSTALL_DATA_DIR_RELATIVE="${KERN_INSTALL_DATA_DIR_RELATIVE}")

# The executable is only the entry point; all of its behaviour comes from the library.
add_executable(kern src/main.cpp)

target_link_libraries(kern PRIVATE kern_core)

set(RUNTIME_DATA_DESTINATION $<TARGET_FILE_DIR:kern>/data)

add_custom_target(copy_runtime_data ALL
    COMMAND ${CMAKE_COMMAND} -E copy_directory
            ${CMAKE_SOURCE_DIR}/data
            ${RUNTIME_DATA_DESTINATION}
    COMMENT "Copying runtime data into the build output directory"
)

add_dependencies(kern copy_runtime_data)

# `cmake --install . --prefix DIR` puts the program in DIR/bin and its data in DIR/share/kern/data, which is
# exactly the layout the program resolves at startup; DIR is chosen at install time and never recorded here.
install(TARGETS kern RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})

install(DIRECTORY ${CMAKE_SOURCE_DIR}/data/ DESTINATION ${KERN_INSTALL_DATA_SUBDIRECTORY})

install(FILES ${CMAKE_SOURCE_DIR}/README.md DESTINATION ${CMAKE_INSTALL_DOCDIR})

add_subdirectory(tests)
