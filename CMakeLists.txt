cmake_minimum_required(VERSION 3.25)
project(Lingxi VERSION 0.1.0 LANGUAGES CXX)

if(NOT WIN32 OR NOT MSVC OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "Lingxi requires Windows x64 and MSVC.")
endif()

option(LINGXI_NATIVE_ONLY "Configure the Qt-independent UI Automation milestone" OFF)
if(NOT LINGXI_NATIVE_ONLY)
    find_package(Qt6 CONFIG REQUIRED COMPONENTS Core Widgets Sql Test)
endif()

include(CTest)
add_library(lingxi_compile_options INTERFACE)
target_compile_features(lingxi_compile_options INTERFACE cxx_std_20)
target_compile_definitions(lingxi_compile_options INTERFACE
    WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE)
target_compile_options(lingxi_compile_options INTERFACE /W4 /permissive- /utf-8 /EHsc)

add_library(lingxi_workflow STATIC src/workflow/workflow.cpp src/workflow/form.cpp
    src/workflow/desktop.cpp src/workflow/visual.cpp)
target_include_directories(lingxi_workflow PUBLIC "${PROJECT_SOURCE_DIR}/src")
target_link_libraries(lingxi_workflow PUBLIC lingxi_compile_options PRIVATE runtimeobject)

add_library(lingxi_window_identity STATIC src/automation/windows/window_identity.cpp)
target_include_directories(lingxi_window_identity PUBLIC "${PROJECT_SOURCE_DIR}/src")
target_link_libraries(lingxi_window_identity PUBLIC lingxi_compile_options user32 advapi32)

add_executable(lingxi-worker
    src/automation/windows/uia.cpp
    src/automation/windows/skill_desktop.cpp
    src/automation/windows/visual.cpp
    src/automation/windows/window_pointer.cpp
    src/worker/artifact.cpp
    src/worker/channel.cpp
    src/worker/desktop_capture.cpp
    src/worker/desktop_inspect.cpp
    src/worker/form_capture.cpp
    src/worker/main.cpp
    src/worker/session.cpp
    src/worker/skill_desktop.cpp
    src/worker/visual_capture.cpp)
target_link_libraries(lingxi-worker PRIVATE
    lingxi_workflow lingxi_window_identity ole32 oleaut32 runtimeobject uiautomationcore user32 d3d11 dwmapi gdi32)

if(BUILD_TESTING OR NOT LINGXI_NATIVE_ONLY)
    find_package(Python3 3.12 REQUIRED COMPONENTS Interpreter)
    # This path is also embedded in C++ string literals for the Qt/Python bridge.
    file(TO_CMAKE_PATH "${Python3_EXECUTABLE}" Python3_EXECUTABLE)
    add_executable(lingxi-resume-fixture WIN32 tests/fixtures/resume_window.cpp)
    target_link_libraries(lingxi-resume-fixture PRIVATE lingxi_workflow runtimeobject user32 gdi32 shell32)
endif()

if(NOT LINGXI_NATIVE_ONLY)
    add_library(lingxi_app STATIC src/app/agent_window.cpp src/app/attachment_plan.cpp
        src/app/desktop_task_dialog.cpp src/app/desktop_window.cpp src/app/local_store.cpp
        src/app/skill_editor.cpp src/app/skill_window.cpp)
    target_include_directories(lingxi_app PUBLIC "${PROJECT_SOURCE_DIR}/src")
    target_compile_definitions(lingxi_app PRIVATE LINGXI_PYTHON_EXECUTABLE="${Python3_EXECUTABLE}")
    target_link_libraries(lingxi_app PUBLIC lingxi_compile_options lingxi_window_identity Qt6::Widgets Qt6::Sql)
    add_executable(lingxi WIN32 src/app/main.cpp)
    target_link_libraries(lingxi PRIVATE lingxi_app)
    add_dependencies(lingxi lingxi-worker lingxi-resume-fixture)
    foreach(reader read_resume read_attachment plan_attachment plan_desktop lingxi_skill_bridge)
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "tools/${reader}.py")
        file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/$<CONFIG>/${reader}.py"
            INPUT "${PROJECT_SOURCE_DIR}/tools/${reader}.py")
    endforeach()
    foreach(module __init__ browser boundary contract desktop engine inputs local_model recording recording_hints store)
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "lingxi_skill/${module}.py")
        file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/$<CONFIG>/lingxi_skill/${module}.py"
            INPUT "${PROJECT_SOURCE_DIR}/lingxi_skill/${module}.py")
    endforeach()
    foreach(module contract suggest_draft)
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "ai/${module}.py")
        file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/$<CONFIG>/ai/${module}.py"
            INPUT "${PROJECT_SOURCE_DIR}/ai/${module}.py")
    endforeach()
    install(TARGETS lingxi lingxi-worker RUNTIME DESTINATION .)
    install(FILES requirements-skills.txt DESTINATION .)
    install(DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/$<CONFIG>/ai"
        "${CMAKE_CURRENT_BINARY_DIR}/$<CONFIG>/lingxi_skill" DESTINATION . FILES_MATCHING PATTERN "*.py")
    foreach(reader read_resume read_attachment plan_attachment plan_desktop lingxi_skill_bridge)
        install(FILES "${CMAKE_CURRENT_BINARY_DIR}/$<CONFIG>/${reader}.py" DESTINATION .)
    endforeach()
endif()

if(BUILD_TESTING)
    add_executable(lingxi-canvas-fixture WIN32 tests/fixtures/canvas_window.cpp)
    target_link_libraries(lingxi-canvas-fixture PRIVATE lingxi_compile_options user32 gdi32)
    add_executable(lingxi-library-fixture WIN32 tests/fixtures/library_window.cpp)
    target_link_libraries(lingxi-library-fixture PRIVATE lingxi_compile_options user32)
    add_executable(lingxi-intake-fixture WIN32 tests/fixtures/intake_window.cpp)
    target_link_libraries(lingxi-intake-fixture PRIVATE lingxi_compile_options user32)
    add_executable(lingxi-report-fixture WIN32 tests/fixtures/report_window.cpp)
    target_include_directories(lingxi-report-fixture PRIVATE "${PROJECT_SOURCE_DIR}/src")
    target_link_libraries(lingxi-report-fixture PRIVATE lingxi_compile_options user32 gdi32 shell32)
    add_test(NAME workflow-contract COMMAND "${Python3_EXECUTABLE}"
        "${PROJECT_SOURCE_DIR}/tests/test_milestone.py" contract
        "$<TARGET_FILE:lingxi-worker>")
    add_test(NAME desktop-contract COMMAND "${Python3_EXECUTABLE}"
        "${PROJECT_SOURCE_DIR}/tests/test_desktop_contract.py" "$<TARGET_FILE:lingxi-worker>")
    add_test(NAME desktop-replay COMMAND "${Python3_EXECUTABLE}"
        "${PROJECT_SOURCE_DIR}/tests/test_desktop_replay.py" "$<TARGET_FILE:lingxi-worker>"
        "$<TARGET_FILE:lingxi-report-fixture>" "$<TARGET_FILE:lingxi-resume-fixture>" "$<TARGET_FILE:lingxi-intake-fixture>"
        "$<TARGET_FILE:lingxi-library-fixture>" "$<TARGET_FILE:lingxi-canvas-fixture>")
    set_tests_properties(desktop-replay PROPERTIES TIMEOUT 90 RUN_SERIAL TRUE)
    add_test(NAME fixture-replay COMMAND "${Python3_EXECUTABLE}"
        "${PROJECT_SOURCE_DIR}/tests/test_milestone.py" replay
        "$<TARGET_FILE:lingxi-worker>"
        "$<TARGET_FILE:lingxi-report-fixture>"
        "${CMAKE_CURRENT_BINARY_DIR}/evidence")
    add_test(NAME suggest-draft-contract
        COMMAND "${Python3_EXECUTABLE}" -m unittest discover -s tests -p test_suggest_draft.py)
    set_tests_properties(suggest-draft-contract PROPERTIES
        TIMEOUT 20 WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}")
    add_test(NAME attachment-plan-contract COMMAND "${Python3_EXECUTABLE}" -m unittest tests.test_plan_attachment)
    set_tests_properties(attachment-plan-contract PROPERTIES TIMEOUT 20 WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}")
    add_test(NAME desktop-plan-contract COMMAND "${Python3_EXECUTABLE}" -m unittest tests.test_desktop_plan)
    set_tests_properties(desktop-plan-contract PROPERTIES TIMEOUT 20 WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}")
    add_test(NAME resume-document COMMAND "${Python3_EXECUTABLE}" -m unittest tests.test_resume_document tests.test_attachment)
    add_test(NAME skill-desktop COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tests/test_skill_desktop.py"
        "$<TARGET_FILE:lingxi-worker>" "$<TARGET_FILE:lingxi-report-fixture>")
    set_tests_properties(skill-desktop PROPERTIES RUN_SERIAL TRUE TIMEOUT 45)
    set_tests_properties(resume-document PROPERTIES TIMEOUT 20 WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}")
    if(NOT LINGXI_NATIVE_ONLY)
        foreach(contract skill_engine skill_privacy skill_browser)
            add_test(NAME ${contract} COMMAND "${Python3_EXECUTABLE}" -m unittest discover -s tests -p test_${contract}.py)
            set_tests_properties(${contract} PROPERTIES TIMEOUT 90 WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}")
        endforeach()
        add_test(NAME skill-cross-app COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tests/skill_cross_app_e2e.py"
            "$<TARGET_FILE:lingxi-worker>" "$<TARGET_FILE:lingxi-report-fixture>" "$<TARGET_FILE:lingxi-resume-fixture>"
            "${CMAKE_CURRENT_BINARY_DIR}/evidence/skill-cross-app.json")
        set_tests_properties(skill-cross-app PROPERTIES RUN_SERIAL TRUE TIMEOUT 90)
        add_executable(lingxi-skill-window-test tests/skill_window_test.cpp)
        set_target_properties(lingxi-skill-window-test PROPERTIES AUTOMOC ON)
        target_compile_definitions(lingxi-skill-window-test PRIVATE LINGXI_PYTHON_EXECUTABLE="${Python3_EXECUTABLE}")
        target_link_libraries(lingxi-skill-window-test PRIVATE lingxi_app Qt6::Test)
        add_test(NAME skill-window COMMAND lingxi-skill-window-test
            -o "${CMAKE_CURRENT_BINARY_DIR}/skill-window.log,txt")
        set_tests_properties(skill-window PROPERTIES TIMEOUT 45 WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}"
            ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
        add_executable(lingxi-qt-smoke tests/qt_smoke.cpp)
        set_target_properties(lingxi-qt-smoke PROPERTIES AUTOMOC ON)
        target_compile_definitions(lingxi-qt-smoke PRIVATE
            LINGXI_PYTHON_EXECUTABLE="${Python3_EXECUTABLE}")
        target_link_libraries(lingxi-qt-smoke PRIVATE lingxi_compile_options Qt6::Widgets Qt6::Sql Qt6::Test)
        add_test(NAME qt-smoke COMMAND lingxi-qt-smoke)
        set_tests_properties(qt-smoke PROPERTIES TIMEOUT 30 WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}"
            ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
        set_tests_properties(skill_engine skill_privacy skill_browser skill-window qt-smoke
            PROPERTIES LABELS "ci")
        add_executable(lingxi-resume-e2e tests/resume_agent_test.cpp)
        set_target_properties(lingxi-resume-e2e PROPERTIES AUTOMOC ON)
        target_compile_definitions(lingxi-resume-e2e PRIVATE LINGXI_PYTHON_EXECUTABLE="${Python3_EXECUTABLE}")
        target_link_libraries(lingxi-resume-e2e PRIVATE lingxi_app Qt6::Test user32)
        add_dependencies(lingxi-resume-e2e lingxi lingxi-intake-fixture lingxi-library-fixture lingxi-canvas-fixture)
        add_test(NAME resume-agent-e2e COMMAND lingxi-resume-e2e
            -o "${CMAKE_CURRENT_BINARY_DIR}/resume-agent-e2e.log,txt")
        set_tests_properties(resume-agent-e2e PROPERTIES TIMEOUT 85 RUN_SERIAL TRUE
            WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}"
            ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
    endif()
    set_tests_properties(workflow-contract PROPERTIES TIMEOUT 30)
    set_tests_properties(workflow-contract desktop-contract suggest-draft-contract
        attachment-plan-contract desktop-plan-contract resume-document PROPERTIES LABELS "ci")
    set_tests_properties(fixture-replay PROPERTIES TIMEOUT 120 RUN_SERIAL TRUE)
endif()
