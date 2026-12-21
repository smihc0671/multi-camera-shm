cmake_minimum_required(VERSION 3.16)

project(MultiCameraShm LANGUAGES C CXX)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)

find_package(Threads REQUIRED)
find_package(Qt5 5.15 REQUIRED COMPONENTS Core Gui Widgets)
find_package(OpenCV 4 REQUIRED COMPONENTS core imgproc)

# -----------------------------------------------------------------------------
# Ortak shared-memory katmani
# -----------------------------------------------------------------------------
add_library(shm_core STATIC
    src/common/transport_sysv.c
    src/common/ring_buffer.c
    src/common/debug_tap.c
)
target_include_directories(shm_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(shm_core PUBLIC Threads::Threads)

# -----------------------------------------------------------------------------
# Writer
# Sadece iki ana C++ dosyasi var:
#   camera_source.cpp -> V4L2 + auto format secimi + gerekiyorsa conversion
#   writer.cpp        -> kamera thread'leri + grouping + shared memory write
# -----------------------------------------------------------------------------
add_executable(writer
    src/writer/writer.cpp
    src/writer/camera_source.cpp
    src/common/app_config.cpp
)
target_include_directories(writer PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${OpenCV_INCLUDE_DIRS}
)
target_link_libraries(writer PRIVATE
    shm_core
    Threads::Threads
    ${OpenCV_LIBS}
)

# -----------------------------------------------------------------------------
# Reader core + terminal test reader
# -----------------------------------------------------------------------------
add_library(reader_core STATIC
    src/reader/reader_core.c
)
target_include_directories(reader_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(reader_core PUBLIC shm_core)

add_executable(terminal_reader src/reader/reader.c)
target_link_libraries(terminal_reader PRIVATE reader_core)

# -----------------------------------------------------------------------------
# Qt viewer
# -----------------------------------------------------------------------------
add_executable(qt_reader
    src/display/main.cpp
    src/display/main_window.cpp
    src/display/main_window.h
    src/display/reader_thread.cpp
    src/display/reader_thread.h
    src/common/app_config.cpp
)
target_include_directories(qt_reader PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}/src/display
)
target_link_libraries(qt_reader PRIVATE
    reader_core
    Qt5::Core
    Qt5::Gui
    Qt5::Widgets
)

# -----------------------------------------------------------------------------
# Raw Frame Inspector
# Ana reader'i etkilemeden son UYVY snapshot'ini inceler.
# -----------------------------------------------------------------------------
add_executable(raw_monitor
    src/raw_monitor/main.cpp
    src/raw_monitor/raw_monitor_window.cpp
    src/raw_monitor/raw_monitor_window.h
)
target_include_directories(raw_monitor PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}/src/raw_monitor
)
target_link_libraries(raw_monitor PRIVATE
    shm_core
    Qt5::Core
    Qt5::Gui
    Qt5::Widgets
)
