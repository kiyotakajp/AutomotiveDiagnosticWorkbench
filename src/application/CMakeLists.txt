find_package(Threads REQUIRED)
add_library(adw_application STATIC import_session.cpp analysis_session.cpp export_session.cpp dbc_profile_session.cpp
                                   time_series.cpp time_series_session.cpp threshold_session.cpp comparison_session.cpp interval_session.cpp)
target_link_libraries(adw_application PUBLIC adw_io PRIVATE Threads::Threads)
