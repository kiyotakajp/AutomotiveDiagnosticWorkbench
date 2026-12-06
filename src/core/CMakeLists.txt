add_library(adw_core STATIC traffic_analysis.cpp dbc_decoder.cpp time_series.cpp threshold_events.cpp)
target_include_directories(adw_core PUBLIC "${PROJECT_SOURCE_DIR}/include")
target_compile_features(adw_core PUBLIC cxx_std_20)
