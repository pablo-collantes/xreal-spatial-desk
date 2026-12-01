# xvio: OpenVINS (external/open_vins, GPL-3) built in without ROS, plus libavcodec for the Eye's HEVC.
#     tools/linux/vio/build.sh
cmake_minimum_required(VERSION 3.16)
project(xvio CXX)
if(POLICY CMP0167)
  cmake_policy(SET CMP0167 NEW) # Boost 1.70+ ships its own config
endif()

set(CMAKE_CXX_STANDARD 17) # Ceres 2.2 and OpenCV 5 want it; OpenVINS asks for 14
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()
set(CMAKE_CXX_FLAGS_RELEASE "-O3 -march=native -g")

set(OPENVINS "${CMAKE_CURRENT_SOURCE_DIR}/../../../external/open_vins" CACHE PATH "OpenVINS's source tree")
if(NOT EXISTS "${OPENVINS}/ov_msckf/src/core/VioManager.cpp")
  message(FATAL_ERROR "no OpenVINS at ${OPENVINS}: git clone https://github.com/rpng/open_vins external/open_vins")
endif()

find_package(Eigen3 REQUIRED)
# Only the modules OpenVINS and xvio use: all of them would bring opencv_viz, whose VTK may not match.
find_package(OpenCV REQUIRED COMPONENTS core imgproc imgcodecs video features geometry calib highgui flann)
find_package(Boost REQUIRED COMPONENTS system filesystem thread date_time)
find_package(Ceres REQUIRED)
find_package(PkgConfig REQUIRED)
pkg_check_modules(AV REQUIRED IMPORTED_TARGET libavcodec libavutil)
message(STATUS "OpenCV ${OpenCV_VERSION}, Boost ${Boost_VERSION}, Ceres ${Ceres_VERSION}, Eigen ${Eigen3_VERSION}")

# ov_core and ov_init as ov_msckf's ROS1.cmake takes them without ROS, less the tests, the simulators
# and the ROS visualisers.
file(GLOB_RECURSE OV_SOURCES "${OPENVINS}/ov_core/src/*.cpp" "${OPENVINS}/ov_init/src/*.cpp")
list(FILTER OV_SOURCES EXCLUDE REGEX ".*/test_[^/]*\\.cpp$")
list(FILTER OV_SOURCES EXCLUDE REGEX ".*/dummy\\.cpp$")
list(FILTER OV_SOURCES EXCLUDE REGEX ".*/ov_init/src/sim/.*")
list(APPEND OV_SOURCES
  "${OPENVINS}/ov_msckf/src/state/State.cpp"
  "${OPENVINS}/ov_msckf/src/state/StateHelper.cpp"
  "${OPENVINS}/ov_msckf/src/state/Propagator.cpp"
  "${OPENVINS}/ov_msckf/src/core/VioManager.cpp"
  "${OPENVINS}/ov_msckf/src/core/VioManagerHelper.cpp"
  "${OPENVINS}/ov_msckf/src/update/UpdaterHelper.cpp"
  "${OPENVINS}/ov_msckf/src/update/UpdaterMSCKF.cpp"
  "${OPENVINS}/ov_msckf/src/update/UpdaterSLAM.cpp"
  "${OPENVINS}/ov_msckf/src/update/UpdaterZeroVelocity.cpp")

add_library(openvins STATIC ${OV_SOURCES})
target_compile_definitions(openvins PUBLIC ROS_AVAILABLE=0 ENABLE_ARUCO_TAGS=0)
target_compile_options(openvins PRIVATE -w) # third-party; its warnings aren't ours to fix
target_include_directories(openvins PUBLIC
  "${OPENVINS}/ov_core/src" "${OPENVINS}/ov_init/src" "${OPENVINS}/ov_msckf/src"
  ${OpenCV_INCLUDE_DIRS} ${Boost_INCLUDE_DIRS})
target_link_libraries(openvins PUBLIC Eigen3::Eigen ${OpenCV_LIBS} ${Boost_LIBRARIES} Ceres::ceres)
if(OpenCV_VERSION_MAJOR GREATER_EQUAL 5)
  # OpenCV 5 moved undistortPoints and findFundamentalMat to the geometry module, which opencv.hpp
  # (all OpenVINS includes) doesn't pull in; included here rather than patched into OpenVINS.
  target_compile_options(openvins PUBLIC -include opencv2/geometry.hpp)
endif()

add_executable(xvio xvio.cpp)
target_compile_options(xvio PRIVATE -Wall -Wextra)
target_link_libraries(xvio PRIVATE openvins PkgConfig::AV)
