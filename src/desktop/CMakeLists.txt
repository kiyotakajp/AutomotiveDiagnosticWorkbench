find_package(Qt6 REQUIRED COMPONENTS LinguistTools)

add_library(adw_desktop STATIC diagnostic_text.cpp diagnostic_text.hpp desktop_language.cpp desktop_language.hpp main_window.cpp main_window.hpp main_window_export.cpp can_frame_table_model.cpp can_frame_table_model.hpp
            analysis_widgets.cpp analysis_widgets.hpp traffic_table_view.hpp dbc_profile_panel.cpp dbc_profile_panel.hpp
            signal_inspector.cpp signal_inspector.hpp desktop_theme.cpp desktop_theme.hpp
            signal_plot_panel.cpp signal_plot_panel.hpp signal_plot_view.cpp signal_plot_view.hpp
            threshold_dialog.cpp threshold_dialog.hpp comparison_panel.cpp comparison_panel.hpp
            interval_dialog.cpp interval_dialog.hpp localized_result_dialog.cpp localized_result_dialog.hpp)
target_include_directories(adw_desktop PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(adw_desktop PUBLIC Qt6::Widgets adw_application)
# Preserve identifiers such as DbcMessageDefinition::signals in Qt translation units.
target_compile_definitions(adw_desktop PUBLIC QT_NO_KEYWORDS)

set(adw_ts_files translations/adw_en.ts translations/adw_ru.ts translations/adw_ja.ts)
# Include the desktop workflows covered by the language catalogs.
set(adw_workflow_sources main_window.cpp main_window_export.cpp analysis_widgets.cpp can_frame_table_model.cpp
    dbc_profile_panel.cpp signal_inspector.cpp signal_plot_panel.cpp signal_plot_view.cpp comparison_panel.cpp interval_dialog.cpp threshold_dialog.cpp)
set(adw_workflow_headers main_window.hpp analysis_widgets.hpp can_frame_table_model.hpp dbc_profile_panel.hpp
    signal_inspector.hpp signal_plot_panel.hpp signal_plot_view.hpp comparison_panel.hpp interval_dialog.hpp threshold_dialog.hpp)
add_custom_target(adw_update_translations
    COMMAND Qt6::lupdate ${adw_workflow_sources} ${adw_workflow_headers} -no-obsolete -locations none
            -ts translations/adw_ru.ts translations/adw_ja.ts
    COMMAND Qt6::lupdate ${adw_workflow_sources} ${adw_workflow_headers} -pluralonly -no-obsolete -locations none
            -ts translations/adw_en.ts
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}" VERBATIM)
qt_add_lrelease(TS_FILES ${adw_ts_files} QM_FILES_OUTPUT_VARIABLE adw_qm_files OPTIONS -nounfinished)
get_target_property(qmake Qt6::qmake IMPORTED_LOCATION)
execute_process(COMMAND "${qmake}" -query QT_INSTALL_TRANSLATIONS OUTPUT_VARIABLE qt_translations
                OUTPUT_STRIP_TRAILING_WHITESPACE COMMAND_ERROR_IS_FATAL ANY)
foreach(lang IN ITEMS ru ja)
    list(APPEND adw_qm_files "${qt_translations}/qtbase_${lang}.qm")
endforeach()
foreach(catalog IN LISTS adw_qm_files)
    get_filename_component(name "${catalog}" NAME)
    set_source_files_properties("${catalog}" PROPERTIES QT_RESOURCE_ALIAS "${name}")
endforeach()
qt_add_resources(adw_desktop adw_catalogs PREFIX "/i18n" FILES ${adw_qm_files})

qt_add_executable(adw WIN32 main.cpp)
target_link_libraries(adw PRIVATE adw_desktop)
target_compile_definitions(adw PRIVATE ADW_VERSION="${PROJECT_VERSION}")
set_target_properties(adw PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
