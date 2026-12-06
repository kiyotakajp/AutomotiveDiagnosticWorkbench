include(bolt_fixture.cmake)
configure_file(bolt_fixture_paths.hpp.in bolt_fixture_paths.hpp @ONLY)
add_library(adw_bolt_fixture_check STATIC bolt_fixture.cpp)
target_include_directories(adw_bolt_fixture_check PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
set_target_properties(adw_bolt_fixture_check PROPERTIES AUTOMOC OFF AUTOUIC OFF)

add_executable(adw_dbc_test dbc_decoder_test.cpp)
target_link_libraries(adw_dbc_test PRIVATE adw_io adw_bolt_fixture_check)
set_target_properties(adw_dbc_test PROPERTIES AUTOMOC OFF AUTOUIC OFF)
if(WIN32)
    target_link_libraries(adw_dbc_test PRIVATE psapi)
endif()
if(MINGW)
    target_link_options(adw_dbc_test PRIVATE -municode)
endif()
add_test(NAME dbc.core COMMAND adw_dbc_test)
add_test(NAME dbc.limits COMMAND adw_dbc_test --limits)
set_tests_properties(dbc.core dbc.limits PROPERTIES TIMEOUT 30)

add_executable(adw_dbc_profile_test dbc_profile_session_test.cpp)
target_link_libraries(adw_dbc_profile_test PRIVATE adw_application)
set_target_properties(adw_dbc_profile_test PROPERTIES AUTOMOC OFF AUTOUIC OFF)
add_test(NAME dbc.profile COMMAND adw_dbc_profile_test)
set_tests_properties(dbc.profile PROPERTIES TIMEOUT 25)

add_executable(adw_time_series_test time_series_test.cpp)
target_link_libraries(adw_time_series_test PRIVATE adw_application adw_bolt_fixture_check)
set_target_properties(adw_time_series_test PROPERTIES AUTOMOC OFF AUTOUIC OFF)
if(WIN32)
    target_link_libraries(adw_time_series_test PRIVATE psapi)
endif()
if(MINGW)
    target_link_options(adw_time_series_test PRIVATE -municode)
endif()
add_test(NAME time_series.core COMMAND adw_time_series_test)

add_executable(adw_threshold_events_test threshold_events_test.cpp)
target_link_libraries(adw_threshold_events_test PRIVATE adw_application)
set_target_properties(adw_threshold_events_test PROPERTIES AUTOMOC OFF AUTOUIC OFF)
add_test(NAME threshold.events COMMAND adw_threshold_events_test)
set_tests_properties(threshold.events PROPERTIES TIMEOUT 30)

add_executable(adw_time_series_session_test time_series_session_test.cpp)
target_link_libraries(adw_time_series_session_test PRIVATE adw_application)
set_target_properties(adw_time_series_session_test PROPERTIES AUTOMOC OFF AUTOUIC OFF)
add_test(NAME time_series.session COMMAND adw_time_series_session_test)
set_tests_properties(time_series.session PROPERTIES TIMEOUT 30)
set_tests_properties(time_series.core PROPERTIES TIMEOUT 25 WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}/samples")

set(ADW_DBC_BOLT_PROFILE "" CACHE FILEPATH "Optional pinned opendbc GM profile for dbc.bolt")
set(ADW_DBC_BOLT_CANDUMP "" CACHE FILEPATH "Optional pinned local Bolt EUV candump for dbc.bolt")
function(adw_add_bolt_acceptance name target kind profile capture)
    add_test(NAME "${name}" COMMAND "${CMAKE_COMMAND}"
        "-Daccept_exe=$<TARGET_FILE:${target}>" "-Daccept_kind=${kind}" "-Dprofile=${profile}" "-Dcapture=${capture}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/bolt_numerical_acceptance.cmake")
    set_tests_properties("${name}" PROPERTIES TIMEOUT 30)
endfunction()

if(ADW_DBC_BOLT_PROFILE OR ADW_DBC_BOLT_CANDUMP)
    adw_check_bolt_fixture("${ADW_DBC_BOLT_PROFILE}" "${ADW_DBC_BOLT_CANDUMP}")
    adw_add_bolt_acceptance(dbc.bolt adw_dbc_test dbc "${ADW_DBC_BOLT_PROFILE}" "${ADW_DBC_BOLT_CANDUMP}")
    adw_add_bolt_acceptance(time_series.bolt adw_time_series_test series "${ADW_DBC_BOLT_PROFILE}" "${ADW_DBC_BOLT_CANDUMP}")
    if(WIN32)
        function(adw_add_bolt_unicode_case language directory)
            file(MAKE_DIRECTORY "${directory}")
            file(COPY_FILE "${ADW_DBC_BOLT_PROFILE}" "${directory}/profile.dbc" ONLY_IF_DIFFERENT)
            file(COPY_FILE "${ADW_DBC_BOLT_CANDUMP}" "${directory}/capture.candump" ONLY_IF_DIFFERENT)
            adw_add_bolt_acceptance(time_series.bolt.unicode.${language} adw_time_series_test series
                "${directory}/profile.dbc" "${directory}/capture.candump")
        endfunction()
        set(adw_bolt_unicode_dir "${CMAKE_CURRENT_BINARY_DIR}/time-series-paths")
        set(adw_bolt_mixed_dir "${adw_bolt_unicode_dir}/Данные 検証 🚘")
        adw_add_bolt_unicode_case(cyrillic "${adw_bolt_unicode_dir}/Данные")
        adw_add_bolt_unicode_case(japanese "${adw_bolt_unicode_dir}/検証")
        adw_add_bolt_unicode_case(mixed "${adw_bolt_mixed_dir}")
    endif()
endif()

add_executable(adw_export_test candump_export_test.cpp)
target_link_libraries(adw_export_test PRIVATE adw_io)
target_include_directories(adw_export_test PRIVATE "${PROJECT_SOURCE_DIR}/src/io")
set_target_properties(adw_export_test PROPERTIES AUTOMOC OFF AUTOUIC OFF)
if(WIN32)
    target_link_libraries(adw_export_test PRIVATE psapi)
endif()
add_test(NAME export.files COMMAND adw_export_test)
add_test(NAME export.load COMMAND adw_export_test --load)
set_tests_properties(export.files export.load PROPERTIES TIMEOUT 45
                     WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}/samples")

# Link the gated export entry only into the two lifecycle test executables.
add_library(adw_active_export_fixture OBJECT active_export_fixture.cpp)
target_link_libraries(adw_active_export_fixture PRIVATE adw_io)
target_include_directories(adw_active_export_fixture PRIVATE "${PROJECT_SOURCE_DIR}/src/io")
set_target_properties(adw_active_export_fixture PROPERTIES AUTOMOC OFF AUTOUIC OFF)

add_executable(adw_export_session_test export_session_test.cpp)
target_link_libraries(adw_export_session_test PRIVATE adw_application adw_active_export_fixture)
set_target_properties(adw_export_session_test PROPERTIES AUTOMOC OFF AUTOUIC OFF)
add_test(NAME export.session COMMAND adw_export_session_test)
set_tests_properties(export.session PROPERTIES WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}/samples" TIMEOUT 30)

add_executable(adw_traffic_comparison_test traffic_comparison_test.cpp)
target_link_libraries(adw_traffic_comparison_test PRIVATE adw_io)
set_target_properties(adw_traffic_comparison_test PROPERTIES AUTOMOC OFF AUTOUIC OFF)
if(WIN32)
    target_link_libraries(adw_traffic_comparison_test PRIVATE psapi)
endif()
add_test(NAME traffic.comparison COMMAND adw_traffic_comparison_test)
add_test(NAME traffic.comparison.load COMMAND adw_traffic_comparison_test --load)
set_tests_properties(traffic.comparison traffic.comparison.load PROPERTIES TIMEOUT 45
                     WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}/samples")

add_executable(adw_comparison_session_test comparison_session_test.cpp)
target_link_libraries(adw_comparison_session_test PRIVATE adw_application)
set_target_properties(adw_comparison_session_test PROPERTIES AUTOMOC OFF AUTOUIC OFF)
add_test(NAME traffic.comparison.session COMMAND adw_comparison_session_test)
set_tests_properties(traffic.comparison.session PROPERTIES TIMEOUT 40
                     WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}/samples")

add_executable(adw_observed_interval_test observed_interval_test.cpp)
target_link_libraries(adw_observed_interval_test PRIVATE adw_application)
set_target_properties(adw_observed_interval_test PROPERTIES AUTOMOC OFF AUTOUIC OFF)
add_test(NAME traffic.interval COMMAND adw_observed_interval_test)
add_test(NAME traffic.interval.session COMMAND adw_observed_interval_test --session)
set_tests_properties(traffic.interval traffic.interval.session PROPERTIES TIMEOUT 30
                     WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}/samples")

add_executable(adw_traffic_test traffic_analysis_test.cpp)
target_link_libraries(adw_traffic_test PRIVATE adw_core)
set_target_properties(adw_traffic_test PROPERTIES AUTOMOC OFF AUTOUIC OFF)
if(WIN32)
    target_link_libraries(adw_traffic_test PRIVATE psapi)
endif()
add_test(NAME traffic.core COMMAND adw_traffic_test)
add_test(NAME traffic.load COMMAND adw_traffic_test --load)
set_tests_properties(traffic.load PROPERTIES TIMEOUT 45)

add_executable(adw_analysis_session_test analysis_session_test.cpp)
target_link_libraries(adw_analysis_session_test PRIVATE adw_application)
set_target_properties(adw_analysis_session_test PROPERTIES AUTOMOC OFF AUTOUIC OFF)
add_test(NAME traffic.session COMMAND adw_analysis_session_test)
set_tests_properties(traffic.session PROPERTIES WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}/samples" TIMEOUT 15)

add_executable(adw_candump_test candump_parser_test.cpp)
target_link_libraries(adw_candump_test PRIVATE adw_io)
set_target_properties(adw_candump_test PROPERTIES AUTOMOC OFF AUTOUIC OFF)
add_test(NAME candump.lines COMMAND adw_candump_test)
add_test(NAME candump.fixtures COMMAND adw_candump_test --fixtures)
set_tests_properties(candump.fixtures PROPERTIES WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}/samples")

add_executable(adw_import_test candump_import_test.cpp)
target_link_libraries(adw_import_test PRIVATE adw_application)
set_target_properties(adw_import_test PROPERTIES AUTOMOC OFF AUTOUIC OFF)
if(WIN32)
    target_link_libraries(adw_import_test PRIVATE psapi)
endif()
add_test(NAME import.files COMMAND adw_import_test)
add_test(NAME import.load COMMAND adw_import_test --load)
set_tests_properties(import.files import.load PROPERTIES TIMEOUT 30)

if(ADW_BUILD_DESKTOP)
    find_package(Qt6 6.12.0 EXACT CONFIG REQUIRED COMPONENTS Test)
    qt_add_executable(adw_desktop_language_test desktop_language_test.cpp)
    target_link_libraries(adw_desktop_language_test PRIVATE adw_desktop Qt6::Test)
    add_test(NAME desktop.language_workflow COMMAND adw_desktop_language_test -platform windows
             -o "${CMAKE_CURRENT_BINARY_DIR}/desktop-language-workflow.txt,txt")
    set_tests_properties(desktop.language_workflow PROPERTIES TIMEOUT 90 RUN_SERIAL TRUE)

    qt_add_executable(adw_desktop_dbc_profile_test desktop_dbc_profile_test.cpp)
    target_link_libraries(adw_desktop_dbc_profile_test PRIVATE adw_desktop Qt6::Test)
    add_test(NAME desktop.dbc_profile COMMAND adw_desktop_dbc_profile_test -platform windows
             -o "${CMAKE_CURRENT_BINARY_DIR}/desktop-dbc-profile.txt,txt")
    set_tests_properties(desktop.dbc_profile PROPERTIES TIMEOUT 40 RUN_SERIAL TRUE)

    qt_add_executable(adw_dbc_unicode_latency_probe dbc_unicode_latency_probe.cpp)
    target_link_libraries(adw_dbc_unicode_latency_probe PRIVATE adw_desktop Qt6::Test)
    add_test(NAME desktop.dbc_unicode_latency COMMAND adw_dbc_unicode_latency_probe -platform windows)
    set_tests_properties(desktop.dbc_unicode_latency PROPERTIES TIMEOUT 35 RUN_SERIAL TRUE)

    qt_add_executable(adw_desktop_signal_inspector_test desktop_signal_inspector_test.cpp)
    target_link_libraries(adw_desktop_signal_inspector_test PRIVATE adw_desktop Qt6::Test psapi adw_bolt_fixture_check)
    add_test(NAME desktop.signal_inspector COMMAND adw_desktop_signal_inspector_test -platform windows
             selectionAndStatuses filteredPagesAndSelectionReset largeLogWithNativeAccessibility
             -o "${CMAKE_CURRENT_BINARY_DIR}/desktop-signal-inspector.txt,txt")
    set_tests_properties(desktop.signal_inspector PROPERTIES TIMEOUT 55 RUN_SERIAL TRUE)
    add_test(NAME desktop.signal_inspector.review COMMAND adw_desktop_signal_inspector_test -platform windows
             bindingMnemonics provenanceDoesNotTruncate
             -o "${CMAKE_CURRENT_BINARY_DIR}/desktop-signal-inspector-review.txt,txt")
    set_tests_properties(desktop.signal_inspector.review PROPERTIES TIMEOUT 60 RUN_SERIAL TRUE)
    add_test(NAME desktop.inspector_workspace COMMAND adw_desktop_signal_inspector_test -platform windows
             workspaceLayoutAndSignalSearch compactSourceHeader focusedSourceAfterResize cardFollowsSelection longSignalSearch workspacePaginationShortcuts
             -o "${CMAKE_CURRENT_BINARY_DIR}/desktop-inspector-workspace.txt,txt")
    set_tests_properties(desktop.inspector_workspace PROPERTIES TIMEOUT 35 RUN_SERIAL TRUE)

    # Build explicitly for the isolated Windows Sandbox package. Never register with CTest.
    qt_add_executable(adw_native_clipboard_acceptance EXCLUDE_FROM_ALL native_clipboard_acceptance.cpp)
    target_link_libraries(adw_native_clipboard_acceptance PRIVATE adw_desktop Qt6::Test advapi32 user32)
    add_executable(adw_native_clipboard_probe EXCLUDE_FROM_ALL native_clipboard_probe.cpp)
    set_target_properties(adw_native_clipboard_probe PROPERTIES AUTOMOC OFF AUTOUIC OFF)
    target_link_libraries(adw_native_clipboard_probe PRIVATE advapi32 user32)
    add_dependencies(adw_native_clipboard_acceptance adw_native_clipboard_probe)
    if(ADW_DBC_BOLT_PROFILE AND ADW_DBC_BOLT_CANDUMP)
        add_test(NAME desktop.signal_inspector.bolt COMMAND adw_desktop_signal_inspector_test -platform windows boltEuv
                 -o "${CMAKE_CURRENT_BINARY_DIR}/desktop-signal-inspector-bolt.txt,txt")
        set_tests_properties(desktop.signal_inspector.bolt PROPERTIES TIMEOUT 35 RUN_SERIAL TRUE
            ENVIRONMENT "ADW_INSPECTOR_BOLT_DBC=${ADW_DBC_BOLT_PROFILE};ADW_INSPECTOR_BOLT_CANDUMP=${ADW_DBC_BOLT_CANDUMP}")
    endif()

    qt_add_executable(adw_desktop_smoke_test desktop_smoke_test.cpp)
    target_link_libraries(adw_desktop_smoke_test PRIVATE adw_desktop Qt6::Test)

    add_test(NAME desktop.opens_and_exits COMMAND adw_desktop_smoke_test -platform windows)
    set_tests_properties(desktop.opens_and_exits PROPERTIES TIMEOUT 20)

    qt_add_executable(adw_desktop_monitor_test desktop_monitor_test.cpp)
    target_link_libraries(adw_desktop_monitor_test PRIVATE adw_desktop Qt6::Test)

    qt_add_executable(adw_desktop_interval_test desktop_interval_test.cpp)
    target_link_libraries(adw_desktop_interval_test PRIVATE adw_desktop Qt6::Test)
    add_test(NAME desktop.observed_interval COMMAND adw_desktop_interval_test -platform windows
             selectionAndFilter replacementDuringScan destroyOwnerWithResultOpen statusDuringLateScan recordings:synthetic languageAndKeyboard translatedFieldVisibility
             -o "${CMAKE_CURRENT_BINARY_DIR}/desktop-interval.xml,xml")
    add_test(NAME desktop.observed_interval.load COMMAND adw_desktop_interval_test -platform windows millionFrames
             -o "${CMAKE_CURRENT_BINARY_DIR}/desktop-interval-load.xml,xml")
    set_tests_properties(desktop.observed_interval desktop.observed_interval.load PROPERTIES
                         RUN_SERIAL TRUE TIMEOUT 90 WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}/samples")

    foreach(vehicle IN ITEMS toyota kenworth)
        string(TOUPPER "${vehicle}" vehicle_upper)
        set(input_var "ADW_INTERVAL_${vehicle_upper}_LOG")
        set(${input_var} "" CACHE FILEPATH "Optional §30 ${vehicle} capture for observed interval acceptance")
        if(${input_var})
            add_test(NAME desktop.observed_interval.${vehicle} COMMAND adw_desktop_interval_test -platform windows
                     "recordings:${vehicle}" -o "${CMAKE_CURRENT_BINARY_DIR}/desktop-interval-${vehicle}.xml,xml")
            set_tests_properties(desktop.observed_interval.${vehicle} PROPERTIES RUN_SERIAL TRUE TIMEOUT 90
                                 ENVIRONMENT "${input_var}=${${input_var}}")
        endif()
    endforeach()

    qt_add_executable(adw_desktop_comparison_test desktop_comparison_test.cpp)
    target_link_libraries(adw_desktop_comparison_test PRIVATE adw_desktop Qt6::Test psapi)
    add_test(NAME desktop.traffic_comparison COMMAND adw_desktop_comparison_test -platform windows
             compareThroughWindow replacementAndEmpty cancelledAfterCompletion
             -o "${CMAKE_CURRENT_BINARY_DIR}/desktop-traffic-comparison.txt,txt")
    add_test(NAME desktop.traffic_comparison.load COMMAND adw_desktop_comparison_test -platform windows
             millionFrames -o "${CMAKE_CURRENT_BINARY_DIR}/desktop-traffic-comparison-load.txt,txt")
    add_test(NAME desktop.traffic_comparison.accessibility COMMAND adw_desktop_comparison_test -platform windows
             pagedAccessibility -o "${CMAKE_CURRENT_BINARY_DIR}/desktop-traffic-comparison-accessibility.txt,txt")
    set_tests_properties(desktop.traffic_comparison desktop.traffic_comparison.load desktop.traffic_comparison.accessibility PROPERTIES
                         RUN_SERIAL TRUE TIMEOUT 90 WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}/samples")
    add_test(NAME desktop.monitor COMMAND adw_desktop_monitor_test -platform windows
             openFromMenuAndKeepPriorData paginationBoundaries paginationAccessibility shortcutFocusRecovery loadAndClose
             -o "${CMAKE_CURRENT_BINARY_DIR}/desktop-monitor.txt,txt")
    add_test(NAME desktop.appearance COMMAND adw_desktop_monitor_test -platform windows
             appearancePreservesWorkspace sourceFrameVisibility typographyAndInterfaceWidth hoverAfterScrolling
             openLogFocusGap semanticThemeStatuses compactAppearanceLayout
             -o "${CMAKE_CURRENT_BINARY_DIR}/desktop-appearance.txt,txt")
    set_tests_properties(desktop.appearance PROPERTIES TIMEOUT 60 RUN_SERIAL TRUE)
    add_test(NAME desktop.traffic COMMAND adw_desktop_monitor_test -platform windows
             trafficControls statisticsPagination trafficLoad
             -o "${CMAKE_CURRENT_BINARY_DIR}/desktop-traffic.txt,txt")
    add_test(NAME desktop.export COMMAND adw_desktop_monitor_test -platform windows
             exportControls exportNativeDialog exportLoad
             -o "${CMAKE_CURRENT_BINARY_DIR}/desktop-export.txt,txt")
    set_tests_properties(desktop.monitor PROPERTIES TIMEOUT 30 RUN_SERIAL TRUE)
    add_test(NAME desktop.monitor.capture_evidence COMMAND adw_desktop_monitor_test -platform windows
             captureEvidence -o "${CMAKE_CURRENT_BINARY_DIR}/desktop-capture-evidence.txt,txt")
    add_test(NAME desktop.monitor.capture_evidence.languages COMMAND adw_desktop_monitor_test -platform windows
             diagnosticReading -o "${CMAKE_CURRENT_BINARY_DIR}/desktop-capture-languages.txt,txt")
    set_tests_properties(desktop.monitor.capture_evidence PROPERTIES TIMEOUT 30 RUN_SERIAL TRUE)
    set_tests_properties(desktop.monitor.capture_evidence.languages PROPERTIES TIMEOUT 90 RUN_SERIAL TRUE)
    set_tests_properties(desktop.traffic PROPERTIES TIMEOUT 45 RUN_SERIAL TRUE
                         WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}/samples")
    set_tests_properties(desktop.export PROPERTIES TIMEOUT 45 RUN_SERIAL TRUE
                         WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}/samples")

    qt_add_executable(adw_desktop_export_active_test desktop_export_active_test.cpp)
    target_link_libraries(adw_desktop_export_active_test PRIVATE adw_desktop Qt6::Test adw_active_export_fixture)
    add_test(NAME desktop.export.active COMMAND adw_desktop_export_active_test -platform windows
             -o "${CMAKE_CURRENT_BINARY_DIR}/desktop-export-active.txt,txt")
    set_tests_properties(desktop.export.active PROPERTIES TIMEOUT 60 RUN_SERIAL TRUE)

    add_executable(adw_windows_uia_probe windows_uia_probe.cpp)
    target_link_options(adw_windows_uia_probe PRIVATE -municode)
    set_target_properties(adw_windows_uia_probe PROPERTIES AUTOMOC OFF AUTOUIC OFF)
    target_link_libraries(adw_windows_uia_probe PRIVATE ole32 oleaut32)
    add_dependencies(adw_desktop_interval_test adw_windows_uia_probe)
    add_dependencies(adw_desktop_language_test adw_windows_uia_probe)
    add_dependencies(adw_desktop_monitor_test adw_windows_uia_probe)
    add_dependencies(adw_desktop_comparison_test adw_windows_uia_probe)
    add_dependencies(adw_desktop_signal_inspector_test adw_windows_uia_probe)
    add_dependencies(adw_desktop_dbc_profile_test adw_windows_uia_probe)
    qt_add_executable(adw_desktop_signal_plot_test desktop_signal_plot_test.cpp)
    target_link_libraries(adw_desktop_signal_plot_test PRIVATE adw_desktop Qt6::Test adw_bolt_fixture_check psapi)
    add_dependencies(adw_desktop_signal_plot_test adw_windows_uia_probe)
    add_test(NAME desktop.signal_plot COMMAND adw_desktop_signal_plot_test -platform windows
             timeAxisCaption navigation emptyAndSegments gapMarkersAndZoom cancelsAndCloses invalidationReleasesSnapshots
             -o "${CMAKE_CURRENT_BINARY_DIR}/desktop-signal-plot.txt,txt")
    set_tests_properties(desktop.signal_plot PROPERTIES TIMEOUT 45 RUN_SERIAL TRUE)
    add_test(NAME desktop.threshold_events COMMAND adw_desktop_signal_plot_test -platform windows thresholdLifecycle thresholdPages thresholdRuleLabel
             -o "${CMAKE_CURRENT_BINARY_DIR}/desktop-threshold-events.txt,txt")
    add_test(NAME desktop.threshold_events.languages COMMAND adw_desktop_signal_plot_test -platform windows thresholdLanguages
             -o "${CMAKE_CURRENT_BINARY_DIR}/desktop-threshold-languages.txt,txt")
    set_tests_properties(desktop.threshold_events.languages PROPERTIES TIMEOUT 120 RUN_SERIAL TRUE
                         WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}/samples")
    set_tests_properties(desktop.threshold_events PROPERTIES TIMEOUT 40 RUN_SERIAL TRUE)
    add_test(NAME desktop.signal_plot.gaps COMMAND adw_desktop_signal_plot_test -platform windows
             denseGaps -o "${CMAKE_CURRENT_BINARY_DIR}/desktop-signal-plot-gaps.txt,txt")
    set_tests_properties(desktop.signal_plot.gaps PROPERTIES TIMEOUT 40 RUN_SERIAL TRUE)
    add_test(NAME desktop.signal_plot.fragmented_fit COMMAND adw_desktop_signal_plot_test -platform windows
             singletonRaster fragmentRaster fragmentedFit -o "${CMAKE_CURRENT_BINARY_DIR}/desktop-fragmented-fit.txt,txt")
    set_tests_properties(desktop.signal_plot.fragmented_fit PROPERTIES TIMEOUT 120 RUN_SERIAL TRUE)
    add_test(NAME desktop.signal_plot.comparison COMMAND adw_desktop_signal_plot_test -platform windows
             compareDense -o "${CMAKE_CURRENT_BINARY_DIR}/desktop-signal-comparison.txt,txt")
    set_tests_properties(desktop.signal_plot.comparison PROPERTIES TIMEOUT 150 RUN_SERIAL TRUE)
    if(ADW_DBC_BOLT_PROFILE AND ADW_DBC_BOLT_CANDUMP)
        add_test(NAME desktop.threshold_events.bolt COMMAND adw_desktop_signal_plot_test -platform windows thresholdBolt
                 -o "${CMAKE_CURRENT_BINARY_DIR}/desktop-threshold-bolt.txt,txt")
        set_tests_properties(desktop.threshold_events.bolt PROPERTIES TIMEOUT 45 RUN_SERIAL TRUE
            ENVIRONMENT "ADW_INSPECTOR_BOLT_DBC=${ADW_DBC_BOLT_PROFILE};ADW_INSPECTOR_BOLT_CANDUMP=${ADW_DBC_BOLT_CANDUMP}")
        add_test(NAME desktop.signal_plot.bolt COMMAND adw_desktop_signal_plot_test -platform windows bolt compareBolt
                 -o "${CMAKE_CURRENT_BINARY_DIR}/desktop-signal-plot-bolt.txt,txt")
        set_tests_properties(desktop.signal_plot.bolt PROPERTIES TIMEOUT 35 RUN_SERIAL TRUE
            ENVIRONMENT "ADW_INSPECTOR_BOLT_DBC=${ADW_DBC_BOLT_PROFILE};ADW_INSPECTOR_BOLT_CANDUMP=${ADW_DBC_BOLT_CANDUMP}")
    endif()
    target_link_libraries(adw_desktop_monitor_test PRIVATE psapi)
endif()

if(ADW_DBC_BOLT_PROFILE AND ADW_DBC_BOLT_CANDUMP)
    if(ADW_BUILD_DESKTOP)
        set(adw_bolt_inspector "$<TARGET_FILE:adw_desktop_signal_inspector_test>")
    endif()
    add_test(NAME bolt.fixture_integrity
        COMMAND "${CMAKE_COMMAND}"
            "-Ddbc_exe=$<TARGET_FILE:adw_dbc_test>"
            "-Dseries_exe=$<TARGET_FILE:adw_time_series_test>"
            "-Dinspector_exe=${adw_bolt_inspector}"
            "-Dsource_profile=${ADW_DBC_BOLT_PROFILE}" "-Dsource_capture=${ADW_DBC_BOLT_CANDUMP}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/bolt_fixture_integrity_test.cmake")
    set_tests_properties(bolt.fixture_integrity PROPERTIES TIMEOUT 60 RUN_SERIAL TRUE)
endif()
