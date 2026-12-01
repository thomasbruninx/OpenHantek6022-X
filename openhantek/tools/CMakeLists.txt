# SPDX-License-Identifier: GPL-2.0-or-later
# stdio <-> Streamable HTTP bridge for MCP clients that cannot talk HTTP directly.
find_package(Qt6 REQUIRED COMPONENTS Core Network)
add_executable(openhantek-mcp-bridge mcp_bridge.cpp)
target_link_libraries(openhantek-mcp-bridge Qt6::Core Qt6::Network)
target_compile_features(openhantek-mcp-bridge PRIVATE cxx_std_17)
install(TARGETS openhantek-mcp-bridge RUNTIME DESTINATION "bin")
