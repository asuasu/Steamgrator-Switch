# The kaiHEN plugin that holds the Steam logon, app/CMakeLists.txt puts it in the app. Built without
# mimalloc, it doesn't fit a small heap.
set(CMAKE_CXX_STANDARD_LIBRARIES "-lounce_core -lm")   # libounce without mimalloc, which does not fit a small heap
add_executable(session_plugin main.cpp)
target_include_directories(session_plugin PRIVATE $ENV{DEVKITPRO}/portlibs/switch2/include)
target_compile_options(session_plugin PRIVATE -Wall -fno-exceptions)
target_link_libraries(session_plugin PRIVATE steamcore kaihen_plugin)
target_link_options(session_plugin PRIVATE -Wl,--wrap=threadCreate,--wrap=svcSetThreadCoreMask,--wrap=svcGetInfo)   # see main.cpp
set(NSO ${CMAKE_CURRENT_BINARY_DIR}/steamgrator-session.nso)
add_custom_command(OUTPUT ${NSO} COMMAND ${NX_ELF2NSO_EXE} $<TARGET_FILE:session_plugin> ${NSO} DEPENDS session_plugin)
add_custom_target(session_nso DEPENDS ${NSO})
dkp_set_target_file(session_nso ${NSO})
