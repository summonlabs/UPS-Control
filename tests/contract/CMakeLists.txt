# One program per subject of the README. Each runs in a folder of its own, and every case makes
# its files in a folder nobody else uses (scratch.hpp).
find_package(Threads REQUIRED)
get_target_property(library_type ups_control TYPE)
if(WIN32 AND library_type STREQUAL "SHARED_LIBRARY")
  # Windows looks for the library beside the program.
  add_custom_target(ups_control_beside_contract
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${CMAKE_CURRENT_BINARY_DIR}/$<$<BOOL:${CMAKE_CONFIGURATION_TYPES}>:$<CONFIG>>"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different "$<TARGET_FILE:ups_control>"
      "${CMAKE_CURRENT_BINARY_DIR}/$<$<BOOL:${CMAKE_CONFIGURATION_TYPES}>:$<CONFIG>>"
    DEPENDS ups_control)
endif()
foreach(subject IN ITEMS store recovery publication files layout payload identities units
                         transitions precedence readiness evidence obligations grants attempts
                         verification idempotency sessions state concurrency model tool process
                         examples report)
  set(contract_target test_contract_${subject})
  if(NOT EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/${contract_target}.cpp")
    continue()
  endif()
  if(subject STREQUAL "tool" AND NOT TARGET ups_control_cli)
    continue()
  endif()
  if(subject STREQUAL "examples" AND NOT TARGET example_lifecycle)
    continue()
  endif()
  if(subject STREQUAL "report" AND NOT TARGET ups_control_bench)
    continue()
  endif()
  add_executable(${contract_target} ${contract_target}.cpp end_children.cpp)
  target_link_libraries(${contract_target} PRIVATE uc_test_support Threads::Threads)
  target_include_directories(${contract_target} PRIVATE "${PROJECT_SOURCE_DIR}/src" "${PROJECT_SOURCE_DIR}/tests")
  ups_control_apply_strict_options(${contract_target})
  foreach(program IN ITEMS ups_control_cli uc_probe ups_control_bench example_lifecycle
                           example_bypass_refusal example_stale_evidence example_restart)
    if(TARGET ${program})
      string(REGEX REPLACE "^(ups_control|uc)_" "" program_name "${program}")
      string(TOUPPER "${program_name}" program_name)
      target_compile_definitions(${contract_target} PRIVATE
        "PROGRAM_${program_name}=\"$<TARGET_FILE:${program}>\"")
      add_dependencies(${contract_target} ${program})
    endif()
  endforeach()
  if(TARGET ups_control_beside_contract)
    add_dependencies(${contract_target} ups_control_beside_contract)
  endif()
  file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/run/${subject}")
  add_test(NAME ${contract_target} COMMAND ${contract_target}
           WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/run/${subject}")
endforeach()
