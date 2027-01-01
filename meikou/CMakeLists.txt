cmake_minimum_required(VERSION 3.28...3.30)

# Meikou Live Studio：以 libobs 為核心的導播軟體（Windows／macOS）。
# 這個目錄由 CI 掛進 OBS 的建置樹（obs-studio/CMakeLists.txt 加一行 add_subdirectory），
# 沿用 OBS 的相依套件、輸出目錄、DLL／Framework 與核心模組打包流程。
# 目標名稱刻意叫 obs-studio：OBS 的 set_target_properties_obs 只對這個名稱做
# 「複製所有相依函式庫與核心模組、產生 .app」的處理；實際輸出名稱在下面改掉。

if(NOT MEIKOU_VERSION)
  set(MEIKOU_VERSION "2.0.0-dev")
endif()
string(REGEX MATCH "^[0-9]+\\.[0-9]+\\.[0-9]+" MEIKOU_VERSION_NUMERIC "${MEIKOU_VERSION}")
string(REGEX MATCH "[0-9]+$" MEIKOU_BUILD_NUMBER "${MEIKOU_VERSION}")

find_package(Qt6 REQUIRED Widgets Network)

add_executable(obs-studio WIN32)

target_sources(
  obs-studio
  PRIVATE
    src/main.cpp
    src/Log.cpp
    src/Log.hpp
    src/FfmpegLog.cpp
    src/FfmpegLog.hpp
    src/Platform.hpp
    src/Engine.cpp
    src/Engine.hpp
    src/Display.cpp
    src/Display.hpp
    src/AudioMixer.cpp
    src/AudioMixer.hpp
    src/MixButton.hpp
    src/RowButton.hpp
    src/RowDrag.hpp
    src/PropertiesDialog.cpp
    src/PropertiesDialog.hpp
    src/MainWindow.cpp
    src/MainWindow.hpp
    src/GraphicsRender.cpp
    src/GraphicsRender.hpp
    src/GraphicSource.cpp
    src/GraphicSource.hpp
    src/OverlayDialog.cpp
    src/OverlayDialog.hpp
    src/SelfTest.cpp
    src/SelfTest.hpp
    src/UiAudit.cpp
    src/DialogFit.hpp
    src/ButtonStyle.hpp
    src/UiAudit.hpp
    src/FlowLayout.cpp
    src/FlowLayout.hpp
    src/MediaControl.hpp
    src/NetMedia.cpp
    src/NetMedia.hpp
    src/Updater.cpp
    src/Updater.hpp
    src/StoreEdition.cpp
    src/StoreEdition.hpp
    src/PhoneLink.cpp
    src/PhoneLink.hpp
    src/PhoneDialog.cpp
    src/PhoneDialog.hpp
    src/BackupCover.cpp
    src/BackupCover.hpp
    src/RemoteAccess.cpp
    src/RemoteAccess.hpp
    src/Tailnet.cpp
    src/Tailnet.hpp
    src/AudioEffects.cpp
    src/AudioEffects.hpp
    src/Projector.cpp
    src/Projector.hpp
    src/VideoEffects.cpp
    src/VirtualCam.cpp
    src/Gpu.cpp
    src/VirtualCam.hpp
    src/VideoEffects.hpp
    src/VideoEffectsDialog.cpp
    src/VideoEffectsDialog.hpp
    src/MeetingDialog.cpp
    src/MeetingDialog.hpp
    src/NdiRuntime.cpp
    src/NdiRuntime.hpp
    src/NdiSource.cpp
    src/NdiSource.hpp
    src/NdiOutput.cpp
    src/NdiOutput.hpp
    src/third_party/qrcodegen/qrcodegen.cpp
    src/third_party/qrcodegen/qrcodegen.hpp
    resources/meikou.qrc
)

# 內建字型：思源黑體 Noto Sans TC（Black／Bold，SIL Open Font License）
set(
  MEIKOU_FONTS
  "${CMAKE_CURRENT_SOURCE_DIR}/resources/fonts/NotoSansTC-Black.ttf"
  "${CMAKE_CURRENT_SOURCE_DIR}/resources/fonts/NotoSansTC-Bold.ttf"
  "${CMAKE_CURRENT_SOURCE_DIR}/resources/fonts/OFL.txt"
)

if(OS_WINDOWS)
  # 程式的版本資訊與安裝檔相同（產品名稱、版本字串、2.0.0.<編譯編號>）
  if(MEIKOU_BUILD_NUMBER STREQUAL "")
    set(MEIKOU_BUILD_NUMBER 0)
  endif()
  string(REPLACE "." "," MEIKOU_RC_NUMERIC "${MEIKOU_VERSION_NUMERIC},${MEIKOU_BUILD_NUMBER}")
  if(DEFINED ENV{MEIKOU_VIVERSION})
    string(REPLACE "." "," MEIKOU_RC_NUMERIC "$ENV{MEIKOU_VIVERSION}")
  endif()
  set(MEIKOU_RC_ICON "${CMAKE_CURRENT_SOURCE_DIR}/resources/meikou.ico")
  configure_file(resources/meikou.rc.in "${CMAKE_CURRENT_BINARY_DIR}/meikou.rc" @ONLY)
  target_sources(obs-studio PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/meikou.rc" resources/meikou.manifest)
  target_compile_definitions(obs-studio PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
endif()

target_link_libraries(obs-studio PRIVATE OBS::libobs Qt::Widgets Qt::Network)

if(OS_WINDOWS)
  # 內建虛擬攝影機：跟 OBS 的虛擬攝影機元件用同一套共用記憶體寫入畫面
  if(NOT TARGET OBS::shared-memory-queue)
    add_subdirectory("${CMAKE_SOURCE_DIR}/shared/obs-shared-memory-queue" obs-shared-memory-queue)
  endif()
  target_link_libraries(obs-studio PRIVATE OBS::shared-memory-queue dbghelp strmiids dxgi)
  # OBS 的 shared-memory-queue.c 沒有 #include <stdlib.h>，靠 windows.h 間接帶進 malloc。
  # 我們用 WIN32_LEAN_AND_MEAN，windows.h 不會帶進來，C 會把 malloc 當成回傳 int，
  # 64 位元指標被截斷，一開虛擬攝影機就當機。這裡強制先載入標頭，並把「未宣告的函式」當成錯誤。
  set_source_files_properties(
    "${CMAKE_SOURCE_DIR}/shared/obs-shared-memory-queue/shared-memory-queue.c"
    "${CMAKE_SOURCE_DIR}/shared/obs-tiny-nv12-scale/tiny-nv12-scale.c"
    TARGET_DIRECTORY obs-studio
    PROPERTIES COMPILE_OPTIONS "/FIstdlib.h;/FIstring.h;/we4013")
endif()

target_compile_definitions(obs-studio PRIVATE MEIKOU_VERSION="${MEIKOU_VERSION}")

set_target_properties(
  obs-studio
  PROPERTIES AUTOMOC TRUE AUTOUIC FALSE AUTORCC TRUE COMPILE_WARNING_AS_ERROR OFF
)

set_target_properties_obs(obs-studio PROPERTIES FOLDER meikou OUTPUT_NAME meikou-live-studio)

if(OS_MACOS)
  # 和 OBS 官方介面一樣，用實際的 dylib 檔名載入繪圖引擎
  if(TARGET OBS::libobs-opengl)
    target_compile_definitions(obs-studio PRIVATE MEIKOU_DL_OPENGL="$<TARGET_SONAME_FILE_NAME:OBS::libobs-opengl>")
  endif()
  target_sources(obs-studio PRIVATE ${MEIKOU_FONTS})
  set_source_files_properties(${MEIKOU_FONTS} PROPERTIES MACOSX_PACKAGE_LOCATION Resources/fonts)
else()
  # 字型放在主程式旁邊的 fonts 資料夾（rundir/<設定>/bin/64bit/fonts）
  add_custom_command(
    TARGET obs-studio
    POST_BUILD
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${OBS_OUTPUT_DIR}/$<CONFIG>/${OBS_EXECUTABLE_DESTINATION}/fonts"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different ${MEIKOU_FONTS} "${OBS_OUTPUT_DIR}/$<CONFIG>/${OBS_EXECUTABLE_DESTINATION}/fonts/"
    COMMENT "Copy Meikou fonts"
    VERBATIM
  )
endif()

if(OS_MACOS)
  string(TIMESTAMP MEIKOU_YEAR "%Y")
  set_target_properties(obs-studio PROPERTIES OUTPUT_NAME "Meikou Live Studio")
  set_target_xcode_properties(
    obs-studio
    PROPERTIES PRODUCT_NAME "Meikou Live Studio"
               PRODUCT_BUNDLE_IDENTIFIER com.meikou.live-studio
               MARKETING_VERSION ${MEIKOU_VERSION_NUMERIC}
               CURRENT_PROJECT_VERSION ${MEIKOU_BUILD_NUMBER}
               GCC_WARN_INHIBIT_ALL_WARNINGS YES
               INFOPLIST_KEY_CFBundleDisplayName "Meikou Live Studio"
               INFOPLIST_KEY_NSHumanReadableCopyright "(c) ${MEIKOU_YEAR} Meikou. GPL-2.0-or-later. Built on libobs."
               INFOPLIST_KEY_NSCameraUsageDescription "Meikou Live Studio 需要使用攝影機／擷取卡，才能把畫面放進導播。"
               INFOPLIST_KEY_NSMicrophoneUsageDescription "Meikou Live Studio 需要使用麥克風／音訊介面，才能收音與直播。"
               INFOPLIST_KEY_NSAppleEventsUsageDescription "Meikou Live Studio 需要這個權限，才能在背景使用快捷鍵。"
               INFOPLIST_KEY_NSLocalNetworkUsageDescription "Meikou Live Studio 需要使用區域網路，才能讓 Meikou Live Mobile 找到這台導播機、傳送畫面並接收 Tally 燈號，以及收送 NDI 畫面。"
  )
endif()
