# ═══════════════════════════════════════════════════════════════════
# linux.cmake — Linux 运行时服务 target（阶段 4a–4d）
# ═══════════════════════════════════════════════════════════════════
# 仅在非 Android 的 POSIX（Linux）且未跳过 OpenCV 时被包含。
# 依赖决策：D2 OpenSSL libcrypto、D6 libcurl、D7 V4L2(CameraSource)、D8 前台 + SIGTERM。
# ncnn 由 RK_ENABLE_NCNN 条件接入（默认 OFF，常规构建/CI 行为不变）；MPP 在 Linux 服务中仍默认关闭。

find_package(OpenSSL REQUIRED)
find_package(CURL REQUIRED)
find_package(Threads REQUIRED)

set(RK_LINUX_PROFILE_SOURCES
    "src/service/src/ProfileWinRecognizer.cpp"
    "src/cpp/src/FaceSearch.cpp"
    "src/cpp/src/FaceRuntimeProfile.cpp"
    "src/cpp/src/FaceAlign.cpp"
    "src/cpp/src/pipeline/RealtimeFacePipeline.cpp"
    "src/cpp/src/pipeline/TrackCoordinator.cpp"
    "src/cpp/src/pipeline/ScrfdDecoder.cpp"
    "src/cpp/src/pipeline/FacePostProcessor.cpp"
    "src/cpp/src/adapters/ScrfdNcnnAdapter.cpp"
    "src/cpp/src/adapters/ArcFaceAdapter.cpp")

add_executable(linux_local_service
    "src/service/app/win_local_service_main.cpp"
    "src/service/src/Platform.cpp"
    "src/service/src/PlatformNet.cpp"
    "src/service/src/CameraSource.cpp"
    "src/service/src/ImageSequenceSource.cpp"
    "src/service/src/VideoFileSource.cpp"
    "src/service/src/ServiceCliArgs.cpp"
    "src/service/src/RtspStreamSource.cpp"
    "src/service/src/WinConfig.cpp"
    "src/cpp/src/JsonLite.cpp"
    "src/service/src/WinCrypto.cpp"
    "src/service/src/WinJsonConfig.cpp"
    "src/service/src/ConfigFileOps.cpp"
    "src/service/src/ConfigCryptoCodec.cpp"
    "src/service/src/ConfigValidator.cpp"
    "src/service/src/JsonSchemaValidator.cpp"
    "src/service/src/StructuredLogger.cpp"
    "src/cpp/src/internal/CascadeDetectorCore.cpp"
    "src/cpp/src/internal/LbphEmbedderCore.cpp"
    "src/service/src/FaceDatabase.cpp"
    "src/service/src/FaceRecognizer.cpp"
    "src/service/src/ArcFaceWinRecognizer.cpp"
    "src/cpp/src/ArcFaceEmbedder.cpp"
    "src/cpp/src/internal/DnnSsdDetectorCore.cpp"
    "src/service/src/OverlayRenderer.cpp"
    "src/service/src/FacesJson.cpp"
    "src/service/src/HttpFacesServer.cpp"
    "src/service/src/StreamSessionRunner.cpp"
    "src/service/src/StreamSession.cpp"
    "src/service/src/HttpFacesServerPath.cpp"
    "src/service/src/HttpFacesPoster.cpp"
    "src/service/src/FramePipeline.cpp"
    "src/service/src/EncodedPreviewCache.cpp"
    "src/service/src/CameraSwitchCoordinator.cpp"
    "src/service/src/RuntimeReloadCoordinator.cpp"
    "src/service/src/FrameProcessor.cpp"
    "src/service/src/SideEffectSink.cpp"
    "src/service/src/RuntimeBootstrap.cpp"
    "src/service/src/EndpointRegistry.cpp"
    "src/service/src/ScopedTokenRegistry.cpp"
    "src/service/src/AssistantCrypto.cpp"
    "src/service/src/AssistantStore.cpp"
    "src/service/src/WeatherFetcher.cpp"
    "src/service/src/HolidayTableLoader.cpp"
    "src/service/src/AssistantHttpHandlers.cpp"
    "src/service/src/WebSocketCodec.cpp"
    "src/service/src/AssistantWsHandshake.cpp"
    "src/service/src/AssistantWsHub.cpp"
    "src/service/src/AssistantRuntime.cpp"
    "src/service/src/EventLogger.cpp"
    "src/service/src/JsonEndpointHandlers.cpp"
    # Task W2-3：服务管理端点与 ServiceGuardClient（非 Windows 为空桩，恒 503 service_guard_unavailable）。
    "src/service/src/ServiceGuardClient.cpp"
    "src/service/src/ServiceManageHandlers.cpp"
    "src/cpp/src/FileHash.cpp"
    "src/cpp/src/NativeLog.cpp"
    ${RK_LINUX_PROFILE_SOURCES}
)

target_include_directories(linux_local_service PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/service/include
    ${CMAKE_CURRENT_SOURCE_DIR}/src/cpp/include
    ${CMAKE_CURRENT_SOURCE_DIR}/src/cpp/include/adapters
)
# 不要把 src/service/include/vf_service 加进来：ScrfdNcnnAdapter.h 的 "FaceDetector.h" 必须解析到
# src/cpp/include/FaceDetector.h（vf_core 接口），而不是 vf_service/FaceDetector.h（Windows 实现）。

# 与 cmake/windows.cmake 保持一致： RK_HAVE_NCNN / VF_HAVE_NCNN 由 RK_ENABLE_NCNN 检测结果决定，
# 默认 OFF 时求值为 0；RK_NCNN_TARGET 判空由下方 if(RK_HAVE_NCNN AND RK_NCNN_TARGET) 保护。
target_compile_definitions(linux_local_service PRIVATE
    RK_HAVE_NCNN=$<IF:$<BOOL:${RK_HAVE_NCNN}>,1,0>
    VF_HAVE_NCNN=$<IF:$<BOOL:${RK_HAVE_NCNN}>,1,0>
    RK_HAVE_MPP=0 VF_HAVE_MPP=0)

target_link_libraries(linux_local_service
    ${RK_OPENCV_FULL_LIBS}
    OpenSSL::Crypto
    CURL::libcurl
    Threads::Threads
)
if(RK_HAVE_NCNN AND RK_NCNN_TARGET)
    target_link_libraries(linux_local_service ${RK_NCNN_TARGET})
endif()

# 相对 RPATH：构建目录原地运行仍用 BUILD_RPATH；cmake --install 时把 ELF RPATH/RUNPATH 改写为 $ORIGIN/lib。
set_target_properties(linux_local_service PROPERTIES
    INSTALL_RPATH "$ORIGIN/lib"
    BUILD_WITH_INSTALL_RPATH FALSE)

add_custom_command(TARGET linux_local_service POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory
            ${CMAKE_CURRENT_SOURCE_DIR}/src/service/app/webroot
            $<TARGET_FILE_DIR:linux_local_service>/webroot
    COMMENT "Copy webroot for Linux HTTP static hosting"
)

# 节假日样例表随可执行文件部署到 <exeDir>/config/，供 AssistantRuntime 后台刷新加载。
add_custom_command(TARGET linux_local_service POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory $<TARGET_FILE_DIR:linux_local_service>/config
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
            ${CMAKE_CURRENT_SOURCE_DIR}/config/holidays_sample.json
            $<TARGET_FILE_DIR:linux_local_service>/config/holidays_sample.json
    COMMENT "Copy holiday sample table for Linux local service"
)

# ── COMPONENT vf_portable 精准安装规则 ──────────────
# 与 Windows 侧对称：仅安装运行时闭环（可执行体 + 只读资产 + models 占位说明），
# 不引用仓库 models/ 目录，避免把模型权重或 OpenCV 开发文件带入便携包。
install(TARGETS linux_local_service RUNTIME DESTINATION . COMPONENT vf_portable)
install(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/src/service/app/webroot/"
    DESTINATION webroot COMPONENT vf_portable)
install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/app/src/main/assets/lbpcascade_frontalface.xml"
    DESTINATION assets COMPONENT vf_portable)
install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/config/holidays_sample.json"
    DESTINATION config COMPONENT vf_portable)
install(FILES
    "${CMAKE_CURRENT_SOURCE_DIR}/scripts/assistant_pair_nodes.py"
    "${CMAKE_CURRENT_SOURCE_DIR}/scripts/assistant_adb_ops.py"
    DESTINATION tools COMPONENT vf_portable)
# 占位说明在安装时写入 staging 的 models/（不允许新增仓库文件；必须用 bracket 参数/
# 转义，使 ${CMAKE_INSTALL_PREFIX} 取 cmake --install --prefix 的运行时值）。
install(CODE [[
    file(MAKE_DIRECTORY "$ENV{DESTDIR}${CMAKE_INSTALL_PREFIX}/models")
    file(WRITE "$ENV{DESTDIR}${CMAKE_INSTALL_PREFIX}/models/README.txt"
        "Place user-supplied face model weights here (for example arcface_w600k_r50.onnx, opencv_face_detector_uint8.pb, opencv_face_detector.pbtxt).\nModel weights are not distributed with this bundle.\n")
]] COMPONENT vf_portable)

# 服务冒烟：启动 → /api/v1/health = 200 → SIGTERM 优雅退出。端口被占用时 SKIP（77）。
enable_testing()
add_test(NAME linux_service_smoke
    COMMAND ${CMAKE_COMMAND} -E env PYTHONPATH=
            python3 ${CMAKE_CURRENT_SOURCE_DIR}/tests/scripts/linux_service_smoke.py
            $<TARGET_FILE:linux_local_service>)
set_tests_properties(linux_service_smoke PROPERTIES
    WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
    TIMEOUT 60
    SKIP_RETURN_CODE 77)
