add_library(schgen_model_failure_observed OBJECT
    src/core/stage_precision.cpp src/placement/placement_precision.cpp src/core/precision_ops.cpp
    src/placement/pack_geometry_precision.cpp src/placement/pack_precision.cpp src/core/output_precision.cpp)
target_include_directories(schgen_model_failure_observed PRIVATE include)
target_compile_options(schgen_model_failure_observed PRIVATE -Wall -Wextra -Wpedantic -Werror)
schgen_disable_target_lto(schgen_model_failure_observed)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    target_compile_options(schgen_model_failure_observed PRIVATE -finstrument-functions-after-inlining)
else()
    target_compile_options(schgen_model_failure_observed PRIVATE -finstrument-functions -fno-inline)
endif()
add_executable(schgen_model_failure_receipt_contracts tests/model_failure_receipt_contracts.cpp
    $<TARGET_OBJECTS:schgen_model_failure_observed>)
target_include_directories(schgen_model_failure_receipt_contracts PRIVATE ${SCHGEN_SRC_INCLUDE_DIRS})
target_compile_options(schgen_model_failure_receipt_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
target_link_libraries(schgen_model_failure_receipt_contracts PRIVATE schgen_core)
schgen_disable_target_lto(schgen_model_failure_receipt_contracts)
add_test(NAME native_model_failure_receipt_contracts COMMAND schgen_model_failure_receipt_contracts
    "${CMAKE_CURRENT_SOURCE_DIR}/..")
