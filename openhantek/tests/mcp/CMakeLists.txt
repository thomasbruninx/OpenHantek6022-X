# SPDX-License-Identifier: GPL-2.0-or-later
# Automated tests for the MCP server (no hardware needed): ctest / `ninja test`
find_package(Qt6 REQUIRED COMPONENTS Test Network Gui)

add_executable(mcp_tests test_mcp.cpp mockinstrument.h synth.h)
set_target_properties(mcp_tests PROPERTIES AUTOMOC ON)
target_link_libraries(mcp_tests PRIVATE OpenHantekMcp Qt6::Test Qt6::Network Qt6::Gui)
target_compile_features(mcp_tests PRIVATE cxx_std_17)
add_test(NAME mcp_tests COMMAND mcp_tests)
set_tests_properties(mcp_tests PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 300)
