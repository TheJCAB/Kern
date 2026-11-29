cmake_minimum_required(VERSION 3.30 FATAL_ERROR)

add_library(TestUtilities STATIC
    TestUtilities.cpp
)

add_executable(string_utils_tests
    StringUtilitiesTests.cpp
    ../src/StringUtilities.cpp
)

target_include_directories(string_utils_tests PRIVATE ../src)
target_link_libraries(string_utils_tests PRIVATE TestUtilities)

add_test(NAME string_utils_tests COMMAND string_utils_tests)

add_executable(file_utils_tests
    FileUtilitiesTests.cpp
    ../src/FileUtilities.cpp
)

target_include_directories(file_utils_tests PRIVATE ../src)
target_link_libraries(file_utils_tests PRIVATE TestUtilities)

add_test(NAME file_utils_tests COMMAND file_utils_tests)

add_executable(file_validation_tests
    FileValidationTests.cpp
    ../src/FileUtilities.cpp
    ../src/FileValidation.cpp
)

target_include_directories(file_validation_tests PRIVATE ../src)
target_link_libraries(file_validation_tests PRIVATE TestUtilities)

add_test(NAME file_validation_tests COMMAND file_validation_tests)

add_executable(services_tests
    ServicesTests.cpp
    ../src/Credentials.cpp
    ../src/Endpoint.cpp
    ../src/FileUtilities.cpp
    ../src/Services.cpp
)

target_include_directories(services_tests PRIVATE ../src)
target_link_libraries(services_tests PRIVATE TestUtilities nlohmann_json::nlohmann_json)

add_test(NAME services_tests COMMAND services_tests)

add_executable(logging_tests
    LoggingTests.cpp
    ../src/Logging.cpp
)

target_include_directories(logging_tests PRIVATE ../src)
target_link_libraries(logging_tests PRIVATE TestUtilities)

add_test(NAME logging_tests COMMAND logging_tests)

add_executable(command_line_tests
    CommandLineTests.cpp
    ../src/CommandLine.cpp
    ../src/Credentials.cpp
    ../src/Endpoint.cpp
    ../src/FileUtilities.cpp
    ../src/Logging.cpp
    ../src/Services.cpp
)

target_include_directories(command_line_tests PRIVATE ../src)
target_link_libraries(command_line_tests PRIVATE TestUtilities nlohmann_json::nlohmann_json)

add_test(NAME command_line_tests COMMAND command_line_tests)

add_executable(build_command_tests
    BuildCommandTests.cpp
    ../src/BuildCommand.cpp
    ../src/FileUtilities.cpp
    ../src/FileValidation.cpp
    ../src/RunProcess.cpp
)

target_include_directories(build_command_tests PRIVATE ../src)
target_link_libraries(build_command_tests PRIVATE TestUtilities nlohmann_json::nlohmann_json)

add_test(NAME build_command_tests COMMAND build_command_tests)

add_executable(tool_feedback_tests
    ToolFeedbackTests.cpp
    ../src/FileUtilities.cpp
    ../src/FileValidation.cpp
    ../src/StringUtilities.cpp
)

target_include_directories(tool_feedback_tests PRIVATE ../src)
target_link_libraries(tool_feedback_tests PRIVATE TestUtilities nlohmann_json::nlohmann_json)

add_test(NAME tool_feedback_tests COMMAND tool_feedback_tests)

add_executable(session_recorder_tests
    SessionRecorderTests.cpp
    ../src/SessionRecorder.cpp
    ../src/FileUtilities.cpp
    ../src/Logging.cpp
)

target_include_directories(session_recorder_tests PRIVATE ../src)
target_link_libraries(session_recorder_tests PRIVATE TestUtilities nlohmann_json::nlohmann_json)

add_test(NAME session_recorder_tests COMMAND session_recorder_tests)

add_executable(turn_record_tests
    TurnRecordTests.cpp
    ../src/TurnRecord.cpp
    ../src/SessionRecorder.cpp
    ../src/FileUtilities.cpp
    ../src/Logging.cpp
)

target_include_directories(turn_record_tests PRIVATE ../src)
target_link_libraries(turn_record_tests PRIVATE TestUtilities nlohmann_json::nlohmann_json)

add_test(NAME turn_record_tests COMMAND turn_record_tests)

add_executable(token_limit_recovery_tests
    TokenLimitRecoveryTests.cpp
    ../src/TokenLimitRecovery.cpp
)

target_include_directories(token_limit_recovery_tests PRIVATE ../src)
target_link_libraries(token_limit_recovery_tests PRIVATE TestUtilities nlohmann_json::nlohmann_json)

add_test(NAME token_limit_recovery_tests COMMAND token_limit_recovery_tests)

add_executable(runtime_paths_tests
    RuntimePathsTests.cpp
    ../src/Credentials.cpp
    ../src/Endpoint.cpp
    ../src/FileUtilities.cpp
    ../src/RuntimePaths.cpp
    ../src/Services.cpp
)

target_include_directories(runtime_paths_tests PRIVATE ../src)
target_link_libraries(runtime_paths_tests PRIVATE TestUtilities nlohmann_json::nlohmann_json)

add_test(NAME runtime_paths_tests COMMAND runtime_paths_tests)

add_executable(prompt_command_tests
    PromptCommandTests.cpp
    ../src/PromptCommand.cpp
)

target_include_directories(prompt_command_tests PRIVATE ../src)
target_link_libraries(prompt_command_tests PRIVATE TestUtilities)

add_test(NAME prompt_command_tests COMMAND prompt_command_tests)

add_executable(prompt_file_staging_tests
    PromptFileStagingTests.cpp
    ../src/PromptFileStaging.cpp
    ../src/FileUtilities.cpp
)

target_include_directories(prompt_file_staging_tests PRIVATE ../src)
target_link_libraries(prompt_file_staging_tests PRIVATE TestUtilities nlohmann_json::nlohmann_json)

add_test(NAME prompt_file_staging_tests COMMAND prompt_file_staging_tests)
add_executable(token_usage_tests
    TokenUsageTests.cpp
    ../src/TokenUsage.cpp
)

target_include_directories(token_usage_tests PRIVATE ../src)
target_link_libraries(token_usage_tests PRIVATE TestUtilities nlohmann_json::nlohmann_json)

add_test(NAME token_usage_tests COMMAND token_usage_tests)

add_executable(error_recovery_tests
    ErrorRecoveryTests.cpp
    ../src/ErrorRecovery.cpp
    ../src/StringUtilities.cpp
)

target_include_directories(error_recovery_tests PRIVATE ../src)
target_link_libraries(error_recovery_tests PRIVATE TestUtilities nlohmann_json::nlohmann_json)

add_test(NAME error_recovery_tests COMMAND error_recovery_tests)

add_executable(turn_limit_recovery_tests
    TurnLimitRecoveryTests.cpp
    ../src/TurnLimitRecovery.cpp
)

target_include_directories(turn_limit_recovery_tests PRIVATE ../src)
target_link_libraries(turn_limit_recovery_tests PRIVATE TestUtilities nlohmann_json::nlohmann_json)

add_test(NAME turn_limit_recovery_tests COMMAND turn_limit_recovery_tests)

add_executable(note_tool_tests
    NoteToolTests.cpp
)

target_include_directories(note_tool_tests PRIVATE ../src)
target_link_libraries(note_tool_tests PRIVATE TestUtilities nlohmann_json::nlohmann_json)

add_test(NAME note_tool_tests COMMAND note_tool_tests)

add_executable(prompt_assembly_tests
    PromptAssemblyTests.cpp
    ../src/Conversation.cpp
    ../src/ToolUtilities.cpp
)

target_include_directories(prompt_assembly_tests PRIVATE ../src)
target_link_libraries(prompt_assembly_tests PRIVATE TestUtilities nlohmann_json::nlohmann_json)

add_test(NAME prompt_assembly_tests COMMAND prompt_assembly_tests)

add_executable(tool_definition_tests
    ToolDefinitionTests.cpp
    ../src/ToolUtilities.cpp
    ../src/FileUtilities.cpp
    ../src/FileValidation.cpp
    ../src/StringUtilities.cpp
    ../src/RunProcess.cpp
)

target_include_directories(tool_definition_tests PRIVATE ../src)
target_link_libraries(tool_definition_tests PRIVATE TestUtilities nlohmann_json::nlohmann_json)

add_test(NAME tool_definition_tests COMMAND tool_definition_tests)

add_executable(subagent_session_tests
    SubagentSessionTests.cpp
)

target_include_directories(subagent_session_tests PRIVATE ../src)
target_link_libraries(subagent_session_tests PRIVATE TestUtilities nlohmann_json::nlohmann_json)

add_test(NAME subagent_session_tests COMMAND subagent_session_tests)

add_executable(session_tests
    SessionTests.cpp
    ../src/Session.cpp
    ../src/SessionId.cpp
    ../src/SessionRecorder.cpp
    ../src/FileUtilities.cpp
    ../src/Logging.cpp
    ../src/LogFile.cpp
    ../src/RuntimePaths.cpp
    ../src/TurnRecord.cpp
    ../src/Conversation.cpp
    ../src/ToolUtilities.cpp
    ../src/ModelResponse.cpp
    ../src/TokenUsage.cpp
    ../src/TokenLimitRecovery.cpp
    ../src/ErrorRecovery.cpp
    ../src/StringUtilities.cpp
    ../src/TurnLimitRecovery.cpp
    ../src/XmlToolCallParser.cpp
    ../src/Credentials.cpp
    ../src/Endpoint.cpp
)

target_include_directories(session_tests PRIVATE ../src)
target_link_libraries(session_tests PRIVATE TestUtilities nlohmann_json::nlohmann_json)

add_test(NAME session_tests COMMAND session_tests)

add_executable(chat_transport_tests
    ChatTransportTests.cpp
    ../src/ChatTransport.cpp
    ../src/ModelResponse.cpp
    ../src/ToolUtilities.cpp
    ../src/Logging.cpp
    ../src/LogFile.cpp
    ../src/RuntimePaths.cpp
    ../src/Credentials.cpp
    ../src/FileUtilities.cpp
    ../src/StringUtilities.cpp
)

target_include_directories(chat_transport_tests PRIVATE ../src)
target_link_libraries(chat_transport_tests PRIVATE TestUtilities nlohmann_json::nlohmann_json)

add_test(NAME chat_transport_tests COMMAND chat_transport_tests)