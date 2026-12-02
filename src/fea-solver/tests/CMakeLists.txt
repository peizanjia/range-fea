find_package(Qt6 REQUIRED COMPONENTS Test)

qt_add_executable(tst_native_piezo_accepted_trace
    tst_native_piezo_accepted_trace.cpp ../src/native_accepted_checkpoint.cpp)
target_include_directories(tst_native_piezo_accepted_trace PRIVATE ../src)
target_link_libraries(tst_native_piezo_accepted_trace PRIVATE range-application-lib Qt6::Test)
add_test(NAME tst_native_piezo_accepted_trace COMMAND tst_native_piezo_accepted_trace
    -o "${CMAKE_CURRENT_BINARY_DIR}/native-piezo-trace-detail.txt,txt" -o -,txt)
set_tests_properties(tst_native_piezo_accepted_trace PROPERTIES TIMEOUT 600)
if(WIN32)
    set_tests_properties(tst_native_piezo_accepted_trace PROPERTIES
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
endif()

qt_add_executable(tst_native_accepted_checkpoint
    tst_native_accepted_checkpoint.cpp ../src/native_accepted_checkpoint.cpp)
target_include_directories(tst_native_accepted_checkpoint PRIVATE ../src)
target_link_libraries(tst_native_accepted_checkpoint PRIVATE range-application-lib Qt6::Test)
target_compile_definitions(tst_native_accepted_checkpoint PRIVATE RANGE_NATIVE_CHECKPOINT_TEST_HOOKS=1)
add_test(NAME tst_native_accepted_checkpoint COMMAND tst_native_accepted_checkpoint)
if(WIN32)
    set_tests_properties(tst_native_accepted_checkpoint PROPERTIES
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
endif()

qt_add_executable(tst_runtime_control_bridge
    tst_runtime_control_bridge.cpp ../src/runtime_control_bridge.cpp
    ../src/runtime_parameter_gate.cpp ../src/native_execution_gate.cpp
    ../src/native_accepted_checkpoint.cpp)
target_include_directories(tst_runtime_control_bridge PRIVATE ../src)
target_link_libraries(tst_runtime_control_bridge PRIVATE range-application-lib Qt6::Test Qt6::Network)
add_test(NAME tst_runtime_control_bridge COMMAND tst_runtime_control_bridge)
set_tests_properties(tst_runtime_control_bridge PROPERTIES TIMEOUT 60)
if(WIN32)
    set_tests_properties(tst_runtime_control_bridge PROPERTIES
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
endif()

qt_add_executable(tst_runtime_parameter_gate
    tst_runtime_parameter_gate.cpp ../src/runtime_parameter_gate.cpp)
target_include_directories(tst_runtime_parameter_gate PRIVATE ../src)
target_link_libraries(tst_runtime_parameter_gate PRIVATE range-solver-lib Qt6::Test)
add_test(NAME tst_runtime_parameter_gate COMMAND tst_runtime_parameter_gate)
if(WIN32)
    set_tests_properties(tst_runtime_parameter_gate PROPERTIES
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
endif()

qt_add_executable(tst_native_result_journal tst_native_result_journal.cpp ../src/native_result_journal.cpp)
target_include_directories(tst_native_result_journal PRIVATE ../src)
target_link_libraries(tst_native_result_journal PRIVATE range-solver-lib Qt6::Test)
add_test(NAME tst_native_result_journal COMMAND tst_native_result_journal)
if(WIN32)
    set_tests_properties(tst_native_result_journal PROPERTIES
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
endif()

qt_add_executable(tst_native_progress_journal
    tst_native_progress_journal.cpp ../src/native_progress_journal.cpp)
target_include_directories(tst_native_progress_journal PRIVATE ../src)
target_link_libraries(tst_native_progress_journal PRIVATE range-base-lib Qt6::Test)
add_test(NAME tst_native_progress_journal COMMAND tst_native_progress_journal)
if(WIN32)
    set_tests_properties(tst_native_progress_journal PROPERTIES
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
endif()

if(WIN32 AND CMAKE_VERSION VERSION_LESS 3.22)
    message(FATAL_ERROR "Windows QTest execution requires CMake 3.22 or newer for ENVIRONMENT_MODIFICATION")
endif()

set(CMAKE_AUTOMOC ON)

if(RANGE_REQUIRE_NUMERIC_TESTS)
    find_package(Python3 3.10 REQUIRED COMPONENTS Interpreter)
else()
    find_package(Python3 3.10 QUIET COMPONENTS Interpreter)
endif()
file(TO_CMAKE_PATH "${Python3_EXECUTABLE}" _range_python3_executable_cmake)
if(Python3_Interpreter_FOUND)
    add_test(NAME tst_stage9_runtime_startup COMMAND "${Python3_EXECUTABLE}" -B
        "${CMAKE_CURRENT_SOURCE_DIR}/test_stage9_runtime_startup.py" -v)
    set_tests_properties(tst_stage9_runtime_startup PROPERTIES TIMEOUT 60)
    add_test(NAME tst_control_tcp_bridge COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/test_control_tcp_bridge.py")
    add_test(NAME tst_control_learned COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/test_control_learned.py")
    add_test(NAME tst_control_velocity_cpp COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/test_control_velocity_cpp.py" "$<TARGET_FILE:range-control-velocity>")
    if(WIN32)
        set_tests_properties(tst_control_velocity_cpp PROPERTIES
            ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
    endif()
    execute_process(COMMAND "${Python3_EXECUTABLE}" -c "import numpy,scipy"
        RESULT_VARIABLE stage9_python_dependencies OUTPUT_QUIET ERROR_VARIABLE stage9_python_dependency_error)
    if(stage9_python_dependencies EQUAL 0)
        qt_add_executable(tst_controller_adapters_cli tst_controller_adapters_cli.cpp)
        target_include_directories(tst_controller_adapters_cli PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../../range-solver-lib/tests")
        target_link_libraries(tst_controller_adapters_cli PRIVATE range-solver-lib Qt6::Test)
        target_compile_definitions(tst_controller_adapters_cli PRIVATE
            RANGE_CONTROL_PYTHON="${_range_python3_executable_cmake}"
            RANGE_CONTROL_EXAMPLES="${CMAKE_CURRENT_SOURCE_DIR}/../examples")
        execute_process(COMMAND "${Python3_EXECUTABLE}" -c "import torch"
            RESULT_VARIABLE control_torch_available OUTPUT_QUIET ERROR_QUIET)
        if(control_torch_available EQUAL 0)
            target_compile_definitions(tst_controller_adapters_cli PRIVATE RANGE_CONTROL_TORCH_AVAILABLE=1)
        else()
            message(STATUS "PyTorch unavailable: learned policy training/FE integration not registered")
        endif()
        add_dependencies(tst_controller_adapters_cli fea-solver range-control-velocity)
        add_test(NAME tst_controller_adapters_cli COMMAND tst_controller_adapters_cli)
        if(WIN32)
            set_tests_properties(tst_controller_adapters_cli PROPERTIES
                ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
        endif()
        add_test(NAME tst_stage9_analysis COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/test_stage9_analysis.py")
        add_test(NAME tst_stage9_velocity_controller COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/test_stage9_velocity_controller.py")
        qt_add_executable(tst_stage9_cli tst_stage9_cli.cpp)
        target_include_directories(tst_stage9_cli PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../../range-solver-lib/tests")
        target_link_libraries(tst_stage9_cli PRIVATE range-solver-lib Qt6::Test)
        target_compile_definitions(tst_stage9_cli PRIVATE
            RANGE_STAGE9_PYTHON="${_range_python3_executable_cmake}"
            RANGE_STAGE9_EXAMPLES="${CMAKE_CURRENT_SOURCE_DIR}/../examples/stage9")
        add_dependencies(tst_stage9_cli fea-solver)
        add_test(NAME tst_stage9_cli COMMAND tst_stage9_cli)
        if(WIN32)
            set_tests_properties(tst_stage9_cli PROPERTIES
                ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
        endif()
    else()
        if(RANGE_REQUIRE_NUMERIC_TESTS)
            message(FATAL_ERROR
                "RANGE_REQUIRE_NUMERIC_TESTS=ON, but Python could not import NumPy and SciPy. "
                "Install examples/stage9/stage9-requirements.txt for ${Python3_EXECUTABLE}. "
                "Python reported: ${stage9_python_dependency_error}")
        endif()
        message(WARNING "Stage 9 Python tests require NumPy and SciPy; install examples/stage9/stage9-requirements.txt")
    endif()
else()
    message(WARNING "Stage 9 analysis/controller workflow requires Python 3.10+; integration tests not registered")
endif()

qt_add_executable(tst_fea_solver_input
    tst_solver_input.cpp
    ../src/solver_input.cpp
)
target_include_directories(tst_fea_solver_input PRIVATE ../src)
target_link_libraries(tst_fea_solver_input PRIVATE Qt6::Test)

add_test(NAME tst_fea_solver_input COMMAND tst_fea_solver_input)
if(WIN32)
    set_tests_properties(tst_fea_solver_input PROPERTIES
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
endif()

qt_add_executable(tst_execution_event_journal
    tst_execution_event_journal.cpp
    ../src/execution_event_journal.cpp
)
target_include_directories(tst_execution_event_journal PRIVATE ../src)
target_link_libraries(tst_execution_event_journal PRIVATE Qt6::Test)
add_test(NAME tst_execution_event_journal COMMAND tst_execution_event_journal)
if(WIN32)
    set_tests_properties(tst_execution_event_journal PROPERTIES
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
endif()

qt_add_executable(control_ndjson_fixture control_ndjson_fixture.cpp)
qt_add_executable(tst_native_mixed_run
    tst_native_mixed_run.cpp
    ../src/native_accepted_checkpoint.cpp)
target_include_directories(tst_native_mixed_run PRIVATE ../src)
target_link_libraries(tst_native_mixed_run PRIVATE range-application-lib Qt6::Test)
target_compile_definitions(tst_native_mixed_run PRIVATE
    RANGE_FEA_SOLVER_EXECUTABLE="$<TARGET_FILE:fea-solver>")
add_dependencies(tst_native_mixed_run fea-solver)
add_test(NAME tst_native_mixed_run COMMAND tst_native_mixed_run
    -o "${CMAKE_CURRENT_BINARY_DIR}/native-mixed-detail.txt,txt" -o -,txt)
if(WIN32)
    set_tests_properties(tst_native_mixed_run PROPERTIES
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
endif()

qt_add_executable(tst_native_control_run
    tst_native_control_run.cpp
    ../src/native_accepted_checkpoint.cpp)
target_include_directories(tst_native_control_run PRIVATE ../src)
target_link_libraries(tst_native_control_run PRIVATE range-application-lib Qt6::Test)
target_compile_definitions(tst_native_control_run PRIVATE
    RANGE_FEA_SOLVER_EXECUTABLE="$<TARGET_FILE:fea-solver>")
add_dependencies(tst_native_control_run fea-solver)
add_test(NAME tst_native_control_run COMMAND tst_native_control_run
    -o "${CMAKE_CURRENT_BINARY_DIR}/native-control-detail.txt,txt" -o -,txt)
if(WIN32)
    set_tests_properties(tst_native_control_run PROPERTIES
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
endif()
target_link_libraries(control_ndjson_fixture PRIVATE Qt6::Core)
qt_add_executable(tst_piezo_native_backend_bridge
    tst_piezo_native_backend_bridge.cpp)
target_include_directories(tst_piezo_native_backend_bridge PRIVATE ../src)
target_link_libraries(tst_piezo_native_backend_bridge PRIVATE range-application-lib Qt6::Test)
target_compile_definitions(tst_piezo_native_backend_bridge PRIVATE
    RANGE_PIEZO_BACKEND_PYTHON="${RANGE_PIEZO_BACKEND_PYTHON_CMAKE}"
    RANGE_PIEZO_BACKEND_MODULE_ROOT="${CMAKE_SOURCE_DIR}/range-workflow/python")
add_test(NAME tst_piezo_native_backend_bridge COMMAND tst_piezo_native_backend_bridge
    -o "${CMAKE_CURRENT_BINARY_DIR}/piezo-backend-bridge-detail.txt,txt" -o -,txt)
# Includes real beam/plate observer and MPC restart at every multirate phase.
set_tests_properties(tst_piezo_native_backend_bridge PROPERTIES TIMEOUT 1800)
if(WIN32)
    set_tests_properties(tst_piezo_native_backend_bridge PROPERTIES
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
endif()

qt_add_executable(tst_native_layered_run
    tst_native_layered_run.cpp
    ../src/native_accepted_checkpoint.cpp)
target_include_directories(tst_native_layered_run PRIVATE ../src)
target_link_libraries(tst_native_layered_run PRIVATE range-application-lib Qt6::Test)
target_compile_definitions(tst_native_layered_run PRIVATE
    RANGE_FEA_SOLVER_EXECUTABLE="$<TARGET_FILE:fea-solver>")
add_dependencies(tst_native_layered_run fea-solver)
add_test(NAME tst_native_layered_run COMMAND tst_native_layered_run
    -o "${CMAKE_CURRENT_BINARY_DIR}/native-layered-detail.txt,txt" -o -,txt)
if(WIN32)
    set_tests_properties(tst_native_layered_run PROPERTIES
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
endif()

qt_add_executable(tst_native_axial_run tst_native_axial_run.cpp ../src/native_accepted_checkpoint.cpp)
target_include_directories(tst_native_axial_run PRIVATE ../src)
target_link_libraries(tst_native_axial_run PRIVATE range-application-lib Qt6::Test Qt6::Network)
target_compile_definitions(tst_native_axial_run PRIVATE RANGE_FEA_SOLVER_EXECUTABLE="$<TARGET_FILE:fea-solver>")
add_dependencies(tst_native_axial_run fea-solver)
add_test(NAME tst_native_axial_run COMMAND tst_native_axial_run
    -o "${CMAKE_CURRENT_BINARY_DIR}/native-axial-detail.txt,txt" -o -,txt)
set_tests_properties(tst_native_axial_run PROPERTIES TIMEOUT 900)
if(WIN32)
    set_tests_properties(tst_native_axial_run PROPERTIES ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
endif()

qt_add_executable(tst_control_ndjson_transport
    tst_control_ndjson_transport.cpp
    ../src/control_ndjson_transport.cpp
)
target_include_directories(tst_control_ndjson_transport PRIVATE ../src)
target_link_libraries(tst_control_ndjson_transport PRIVATE Qt6::Test)
add_dependencies(tst_control_ndjson_transport control_ndjson_fixture)
add_test(NAME tst_control_ndjson_transport COMMAND tst_control_ndjson_transport)
if(WIN32)
    set_tests_properties(tst_control_ndjson_transport PROPERTIES
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
endif()

qt_add_executable(tst_solver_audit_cli
    tst_solver_audit_cli.cpp
    ../src/execution_event_journal.cpp
)
target_include_directories(tst_solver_audit_cli PRIVATE ../src)
target_compile_definitions(tst_solver_audit_cli PRIVATE
    RANGE_PID_EXAMPLE_PATH="${CMAKE_CURRENT_SOURCE_DIR}/../examples/control_pid_python.py"
    RANGE_TYPED_CONTROL_EXAMPLE_PATH="${CMAKE_CURRENT_SOURCE_DIR}/../examples/control_typed_ndjson_python.py")
target_link_libraries(tst_solver_audit_cli PRIVATE range-solver-lib Qt6::Test Qt6::Network)
add_dependencies(tst_solver_audit_cli fea-solver control_ndjson_fixture)
# Qt's Windows default logger can omit assertion text from CTest's pipe.
# Keep a per-case file as well so a full-run failure remains diagnosable.
add_test(NAME tst_solver_audit_cli COMMAND tst_solver_audit_cli
    -o "${CMAKE_CURRENT_BINARY_DIR}/solver-audit-detail.txt,txt" -o -,txt)
if(WIN32)
    set_tests_properties(tst_solver_audit_cli PROPERTIES
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
endif()

qt_add_executable(tst_control_typed_ndjson_transport
    tst_control_typed_ndjson_transport.cpp
    ../src/control_typed_ndjson_transport.cpp)
target_include_directories(tst_control_typed_ndjson_transport PRIVATE ../src)
target_compile_definitions(tst_control_typed_ndjson_transport PRIVATE
    RANGE_TYPED_CONTROL_EXAMPLE_PATH="${CMAKE_CURRENT_SOURCE_DIR}/../examples/control_typed_ndjson_python.py")
target_link_libraries(tst_control_typed_ndjson_transport PRIVATE range-solver-lib Qt6::Test)
add_test(NAME tst_control_typed_ndjson_transport COMMAND tst_control_typed_ndjson_transport)
if(WIN32)
    set_tests_properties(tst_control_typed_ndjson_transport PROPERTIES
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
endif()

qt_add_executable(tst_static_continuation_cli tst_static_continuation_cli.cpp)
target_include_directories(tst_static_continuation_cli PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/../../range-solver-lib/tests")
target_link_libraries(tst_static_continuation_cli PRIVATE range-application-lib range-solver-lib Qt6::Test)
target_compile_definitions(tst_static_continuation_cli PRIVATE
    RANGE_FEA_SOLVER_EXECUTABLE="$<TARGET_FILE:fea-solver>"
    RANGE_MODEL_COMMAND_EXECUTABLE="$<TARGET_FILE:range-model-command>")
add_dependencies(tst_static_continuation_cli fea-solver range-model-command)
set(_continuation_test_artifacts "${CMAKE_SOURCE_DIR}/../artifacts/static-continuation-cli")
file(MAKE_DIRECTORY "${_continuation_test_artifacts}")
add_test(NAME tst_static_continuation_cli COMMAND tst_static_continuation_cli
    -o "${CMAKE_CURRENT_BINARY_DIR}/static-continuation-cli-detail.txt,txt" -o -,txt)
set_tests_properties(tst_static_continuation_cli PROPERTIES TIMEOUT 600
    ENVIRONMENT "RANGE_CONTINUATION_TEST_ARTIFACTS=${_continuation_test_artifacts};HOME=${_continuation_test_artifacts};USERPROFILE=${_continuation_test_artifacts};TMPDIR=${_continuation_test_artifacts};TMP=${_continuation_test_artifacts};TEMP=${_continuation_test_artifacts};XDG_CONFIG_HOME=${_continuation_test_artifacts};XDG_CACHE_HOME=${_continuation_test_artifacts};XDG_DATA_HOME=${_continuation_test_artifacts};XDG_RUNTIME_DIR=${_continuation_test_artifacts};APPDATA=${_continuation_test_artifacts};LOCALAPPDATA=${_continuation_test_artifacts};LC_ALL=C;QT_HASH_SEED=0;OMP_NUM_THREADS=1;OPENBLAS_NUM_THREADS=1")
if(WIN32)
    set_tests_properties(tst_static_continuation_cli PROPERTIES
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
endif()
