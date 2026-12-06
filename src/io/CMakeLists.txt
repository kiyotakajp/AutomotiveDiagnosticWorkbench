add_library(adw_io STATIC candump_parser.cpp candump_importer.cpp candump_exporter.cpp
            candump_export_entry.cpp export_file.cpp dbc_parser.cpp)
target_link_libraries(adw_io PUBLIC adw_core)
