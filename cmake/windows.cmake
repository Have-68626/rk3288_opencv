# ═══════════════════════════════════════════════════════════════════
# windows.cmake — Windows 平台 target 定义
# ═══════════════════════════════════════════════════════════════════
# 注意：仅在 WIN32 AND NOT RK_SKIP_OPENCV AND RK_BUILD_WINDOWS_CAMERA_FACE_RECOGNITION 时被包含

# 受控产品构建不复制开发模型；默认保留原有本机开发行为。
option(RK_COPY_DEV_MODELS "复制本机开发模型到程序目录" ON)

if(RK_BUILD_WINDOWS_LOCAL_WEB_SERVICE)
    add_executable(win_local_service
        "src/service/app/win_local_service_main.cpp"
        "src/service/src/WinConfig.cpp"
        "src/service/src/Platform.cpp"
        "src/service/src/PlatformNet.cpp"
        "src/cpp/src/JsonLite.cpp"
        "src/service/src/WinCrypto.cpp"
        "src/service/src/WinJsonConfig.cpp"
        "src/service/src/ConfigFileOps.cpp"
        "src/service/src/ConfigCryptoCodec.cpp"
        "src/service/src/ConfigValidator.cpp"
        "src/service/src/JsonSchemaValidator.cpp"
        "src/service/src/StructuredLogger.cpp"
        "src/service/src/MfCamera.cpp"
        "src/service/src/CameraSource.cpp"
        "src/service/src/ImageSequenceSource.cpp"
        "src/service/src/VideoFileSource.cpp"
        "src/service/src/ServiceCliArgs.cpp"
        "src/service/src/RtspStreamSource.cpp"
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
        # Task W2-3：/api/v1/service/* 管理端点与 vf_service_guard 回环客户端（Windows 真实实现）。
        "src/service/src/ServiceGuardClient.cpp"
        "src/service/src/ServiceManageHandlers.cpp"
        "src/cpp/src/FileHash.cpp"
        "src/cpp/src/NativeLog.cpp"
    )

    target_include_directories(win_local_service PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src/service/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src/cpp/include
    )

    target_compile_definitions(win_local_service PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
    if(MSVC)
        target_compile_options(win_local_service PRIVATE /utf-8)
    endif()

    target_link_libraries(win_local_service
        ${RK_OPENCV_FULL_LIBS}
        mfplat
        mfreadwrite
        mfuuid
        mf
        ole32
        oleaut32
        shlwapi
        shell32
        psapi
        ws2_32
        winhttp
        bcrypt
        crypt32
    )

    add_custom_command(TARGET win_local_service POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_directory
                ${CMAKE_CURRENT_SOURCE_DIR}/src/service/app/webroot
                $<TARGET_FILE_DIR:win_local_service>/webroot
        COMMENT "Copy webroot for local HTTP static hosting"
    )

    add_custom_command(TARGET win_local_service POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory $<TARGET_FILE_DIR:win_local_service>/assets
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
                ${CMAKE_CURRENT_SOURCE_DIR}/app/src/main/assets/lbpcascade_frontalface.xml
                $<TARGET_FILE_DIR:win_local_service>/assets/lbpcascade_frontalface.xml
        COMMENT "Copy default cascade asset for Windows local service"
    )

    add_custom_command(TARGET win_local_service POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory $<TARGET_FILE_DIR:win_local_service>/config
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
                ${CMAKE_CURRENT_SOURCE_DIR}/config/windows_camera_face_recognition.ini
                $<TARGET_FILE_DIR:win_local_service>/config/windows_camera_face_recognition.ini
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
                ${CMAKE_CURRENT_SOURCE_DIR}/config/holidays_sample.json
                $<TARGET_FILE_DIR:win_local_service>/config/holidays_sample.json
        COMMENT "Copy default ini (migration source) and holiday sample table for Windows local service"
    )

    # models/ 为 gitignore 的二进制目录（`models/*` 仅跟踪 .gitkeep 与 android/ 下的文本清单），
    # 开发机上可能不存在 ⇒ 必须先判存在再拷，否则 copy_directory 会让构建失败（同 CMakeLists.txt
    # 里 yolo_face_int8.param 的守卫风格）。
    # ⚠️ 已知后果（如实登记，本批不改）：`if(EXISTS ...)` 是**配置期**（configure 时）求值 ⇒ 若 configure
    #    时刻 models/ 不存在，本 POST_BUILD 步骤**永不会被注册**；此后即使跑量化脚本生成了 models/，
    #    再构建也**不会**拷贝——必须先**重新 configure**（重新生成 CMake 缓存）才会注册该步骤。
    #    这是沿用 CMakeLists.txt:260 同一个 `if(EXISTS ...)` 配置期守卫的取舍：改用构建期判据需要把
    #    逻辑挪进脚本或生成器表达式，收益不抵复杂度，故两处保持一致。
    # ⚠️ 收益边界（如实）：本项**不会**让默认 ArcFace 权重变可用——`models/` 内并没有
    #    `arcface_w600k_r50.onnx`（默认路径在 WinJsonConfig.cpp 指向它）；DNN 默认路径则在
    #    `<exeDir>/storage/models/`，也不受影响。本项只把 ncnn 权重 / 校准图 / 清单搬到 exe 同级，
    #    便利开发机上直接跑；部署机走 install()、本就不含这些目录。
    if(RK_COPY_DEV_MODELS AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/models")
        add_custom_command(TARGET win_local_service POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_directory
                    ${CMAKE_CURRENT_SOURCE_DIR}/models
                    $<TARGET_FILE_DIR:win_local_service>/models
            COMMENT "Copy models dir (best-effort) for Windows local service"
        )
    endif()

    # ── Task W2-1：Windows 专属守护进程 vf_service_guard ──
    # 只在此处（win_local_service 同条件）注册，严禁进入 cmake/linux.cmake：
    # 守护进程依赖 Win32 Job Object / 具名事件 / BCrypt，非 Windows 平台由共享服务走 503 降级。
    # 不链 OpenCV：守护只做进程托管、路径隔离与日志脱敏，体积与导入表都应保持极简（便携包 PE 校验）。
    add_executable(vf_service_guard
        "src/service/guard/vf_service_guard_main.cpp"
        "src/service/guard/ServiceGuardCore.cpp"
        "src/service/guard/ServiceGuardHttp.cpp"
        "src/service/src/Platform.cpp"
        "src/service/src/PlatformNet.cpp"
    )
    target_include_directories(vf_service_guard PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src/service/guard
        ${CMAKE_CURRENT_SOURCE_DIR}/src/service/include
    )
    target_compile_definitions(vf_service_guard PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
    if(MSVC)
        target_compile_options(vf_service_guard PRIVATE /utf-8)
    endif()
    target_link_libraries(vf_service_guard
        bcrypt       # BCryptGenRandom 生成 guard token 与会话 token
        advapi32     # 非便携模式收紧目录/文件 ACL（SetNamedSecurityInfoW / SetEntriesInAclW）
        shell32      # CommandLineToArgvW 保真解析宽字符命令行
        ws2_32       # W2-2：回环控制 HTTP 面（PlatformNet.cpp 的 Winsock 调用）
    )
    install(TARGETS vf_service_guard RUNTIME DESTINATION bin)
endif()

# ── Windows CLI 工具 ──

add_executable(win_face_eval_cli
    "src/service/tools/win_face_eval_cli.cpp"
    "src/service/src/WinConfig.cpp"
        "src/service/src/Platform.cpp"
    "src/cpp/src/JsonLite.cpp"
    "src/service/src/WinCrypto.cpp"
    "src/service/src/WinJsonConfig.cpp"
    "src/service/src/ConfigFileOps.cpp"
    "src/service/src/ConfigCryptoCodec.cpp"
    "src/service/src/ConfigValidator.cpp"
    "src/service/src/JsonSchemaValidator.cpp"
    "src/cpp/src/internal/CascadeDetectorCore.cpp"
    "src/cpp/src/internal/LbphEmbedderCore.cpp"
    "src/service/src/FaceDatabase.cpp"
    "src/service/src/FaceRecognizer.cpp"
    "src/service/src/StructuredLogger.cpp"
    # FaceRecognizer.cpp 调用 rk_wcfr::calculateSHA256（定义在 src/cpp/src/FileHash.cpp 内）
    # ⇒ 本 target 必须一并编译该 TU，否则链接期 LNK2019 未解析外部符号。
    # 此前这两个 CLI 长期缺这一行且 CI 不构建它们，故缺口一直未被发现。
    "src/cpp/src/FileHash.cpp"
    "src/cpp/src/NativeLog.cpp"
)
target_include_directories(win_face_eval_cli PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/service/include
    ${CMAKE_CURRENT_SOURCE_DIR}/src/cpp/include
)
target_compile_definitions(win_face_eval_cli PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
if(MSVC)
    target_compile_options(win_face_eval_cli PRIVATE /utf-8)
endif()
target_link_libraries(win_face_eval_cli
    ${RK_OPENCV_FULL_LIBS}
    shlwapi
    shell32
    bcrypt
    crypt32
)

add_executable(win_face_bench_cli
    "src/service/tools/win_face_bench_cli.cpp"
    "src/service/src/WinConfig.cpp"
        "src/service/src/Platform.cpp"
    "src/cpp/src/JsonLite.cpp"
    "src/service/src/WinCrypto.cpp"
    "src/service/src/WinJsonConfig.cpp"
    "src/service/src/ConfigFileOps.cpp"
    "src/service/src/ConfigCryptoCodec.cpp"
    "src/service/src/ConfigValidator.cpp"
    "src/service/src/JsonSchemaValidator.cpp"
    "src/cpp/src/internal/CascadeDetectorCore.cpp"
    "src/cpp/src/internal/LbphEmbedderCore.cpp"
    "src/service/src/FaceDatabase.cpp"
    "src/service/src/FaceRecognizer.cpp"
    # FaceRecognizer.cpp 调用 rk_wcfr::calculateSHA256（定义在 src/cpp/src/FileHash.cpp 内）
    # ⇒ 本 target 必须一并编译该 TU，否则链接期 LNK2019 未解析外部符号。
    "src/cpp/src/FileHash.cpp"
    "src/cpp/src/NativeLog.cpp"
)
target_include_directories(win_face_bench_cli PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/service/include
    ${CMAKE_CURRENT_SOURCE_DIR}/src/cpp/include
)
target_compile_definitions(win_face_bench_cli PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
if(MSVC)
    target_compile_options(win_face_bench_cli PRIVATE /utf-8)
endif()
target_link_libraries(win_face_bench_cli
    ${RK_OPENCV_FULL_LIBS}
    psapi
    bcrypt
    crypt32
)

# ── 视频 → 检测序列 导出器（任务 C1 离线回放载体的最后一环）──
# 依赖 OpenCV videoio 解码；序列化器 (pipeline::ReplayScriptWriter) 零 OpenCV 依赖，
# 与 tests/cpp/test_track_replay.cpp 的解析器共用同一文本格式。
add_executable(win_replay_export_cli
    "src/service/tools/win_replay_export_cli.cpp"
    "src/cpp/src/pipeline/ReplayScriptWriter.cpp"
    "src/cpp/src/FileHash.cpp"
    "src/cpp/src/NativeLog.cpp"
    "src/service/src/WinConfig.cpp"
        "src/service/src/Platform.cpp"
    "src/cpp/src/JsonLite.cpp"
    "src/service/src/WinCrypto.cpp"
    "src/service/src/WinJsonConfig.cpp"
    "src/service/src/ConfigFileOps.cpp"
    "src/service/src/ConfigCryptoCodec.cpp"
    "src/service/src/ConfigValidator.cpp"
    "src/service/src/JsonSchemaValidator.cpp"
    "src/cpp/src/internal/CascadeDetectorCore.cpp"
    "src/cpp/src/internal/LbphEmbedderCore.cpp"
    "src/service/src/FaceDatabase.cpp"
    "src/service/src/FaceRecognizer.cpp"
    "src/service/src/StructuredLogger.cpp"
)
target_include_directories(win_replay_export_cli PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/service/include
    ${CMAKE_CURRENT_SOURCE_DIR}/src/cpp/include
)
target_compile_definitions(win_replay_export_cli PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
if(MSVC)
    target_compile_options(win_replay_export_cli PRIVATE /utf-8)
endif()
target_link_libraries(win_replay_export_cli
    ${RK_OPENCV_FULL_LIBS}
    shlwapi
    shell32
    bcrypt
    crypt32
)

# ── Windows 单元测试 ──

enable_testing()
add_executable(win_unit_tests
    "tests/win/win_unit_tests_main.cpp"
    "tests/win/test_face_metrics.cpp"
    "tests/win/test_lbph_embedder.cpp"
    "tests/win/test_http_faces_server.cpp"
    "tests/win/test_runtime_bootstrap.cpp"
    # FACE-ARCWIN-002 自检判别用例（2026-09-26）：需要定位 tests/fixtures/onnx/ 下的合成 ONNX 固定件，
    # 故本 target 必须定义 RK_TEST_SOURCE_ROOT（见下方 target_compile_definitions）。
    "tests/win/test_arcface_win_recognizer_selfcheck.cpp"
    "tests/win/test_event_logger.cpp"
    "tests/win/test_log_rotation.cpp"
    "tests/win/test_endpoint_registry.cpp"
    "tests/win/test_assistant_crypto.cpp"
    "tests/win/test_assistant_ws.cpp"
    "tests/win/test_assistant_store.cpp"
    "tests/win/test_assistant_feeds.cpp"
    "tests/win/test_assistant_http_api.cpp"
    "tests/win/test_assistant_e2e_sync.cpp"
    "tests/win/test_frame_pipeline_reload.cpp"
    "tests/win/test_frame_sources.cpp"
    "tests/win/test_service_cli_args.cpp"
    # P1-1（B8）：--portable / --data-dir 与双根相对路径解析（便携隔离 / 迁目录 / 系统模式零回归）。
    "tests/win/test_portable_paths.cpp"
    "tests/win/test_win_json_config.cpp"
    "tests/win/test_win_json_config_validate.cpp"
    "tests/win/test_win_json_config_recovery.cpp"
    "tests/win/test_win_json_config_crypto.cpp"
    "tests/win/test_face_database_encryption.cpp"
    "src/service/src/RuntimeBootstrap.cpp"
    "src/service/src/FramePipeline.cpp"
    "src/service/src/EncodedPreviewCache.cpp"
    "src/service/src/CameraSwitchCoordinator.cpp"
    "src/service/src/RuntimeReloadCoordinator.cpp"
        "src/service/src/CameraSource.cpp"
    "src/service/src/ImageSequenceSource.cpp"
    "src/service/src/VideoFileSource.cpp"
    "src/service/src/RtspStreamSource.cpp"
    "src/service/src/ServiceCliArgs.cpp"
    "src/service/src/MfCamera.cpp"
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
    # P1-1（B8）：让 test_portable_paths.cpp 直接走 AssistantRuntime::initialize 验证助手数据目录接线。
    "src/service/src/AssistantRuntime.cpp"
    "src/service/src/HttpFacesServer.cpp"
    "src/service/src/HttpFacesPoster.cpp"
    "src/service/src/StreamSessionRunner.cpp"
    "src/service/src/StreamSession.cpp"
    "src/service/src/JsonEndpointHandlers.cpp"
    # Task W2-3：/api/v1/service/* 管理端点与 vf_service_guard 回环客户端（Windows 真实实现）。
    "src/service/src/ServiceGuardClient.cpp"
    "src/service/src/ServiceManageHandlers.cpp"
    "src/service/src/FacesJson.cpp"
    "src/cpp/src/FileHash.cpp"
    "src/service/src/HttpFacesServerPath.cpp"
    "src/cpp/src/internal/LbphEmbedderCore.cpp"
    "src/service/src/FaceRecognizer.cpp"
    "src/service/src/FaceDatabase.cpp"
    "src/cpp/src/internal/CascadeDetectorCore.cpp"
    "src/service/src/WinConfig.cpp"
        "src/service/src/Platform.cpp"
        "src/service/src/PlatformNet.cpp"
    "src/cpp/src/JsonLite.cpp"
    "src/service/src/WinCrypto.cpp"
    "src/service/src/WinJsonConfig.cpp"
    "src/service/src/ConfigFileOps.cpp"
    "src/service/src/ConfigCryptoCodec.cpp"
    "src/service/src/ConfigValidator.cpp"
    "src/service/src/JsonSchemaValidator.cpp"
    "src/service/src/FrameProcessor.cpp"
    "src/service/src/SideEffectSink.cpp"
    "src/service/src/ArcFaceWinRecognizer.cpp"
    "src/cpp/src/ArcFaceEmbedder.cpp"
    "src/cpp/src/NativeLog.cpp"
    "src/cpp/src/internal/DnnSsdDetectorCore.cpp"
    "src/service/src/StructuredLogger.cpp"
    # test_event_logger.cpp 要真正链接 EventLogger 的实现（轮转逻辑在 .cpp 内）。此前 win_unit_tests
    # 只编了 StructuredLogger.cpp —— 缺这一行会 LNK2019（EventLogger 的符号未解析）。
    "src/service/src/EventLogger.cpp"
)
target_include_directories(win_unit_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/service/include
    ${CMAKE_CURRENT_SOURCE_DIR}/src/cpp/include
)
target_compile_definitions(win_unit_tests PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
# 结构/固定件类用例需定位源码根以读取仓内文件（`add_test` 未设 WORKING_DIRECTORY ⇒ ctest 的 cwd 是
# 构建目录，不能靠相对路径）。与 cmake/core.cmake 对 core_unit_tests 的同一宏保持同一口径。
# ⚠️ **副作用（实测，2026-09-26）**：一旦定义，`tests/win/test_http_faces_server.cpp` 里
#    `#ifdef RK_TEST_SOURCE_ROOT` 包着的结构守卫会**从休眠变为启用**（win_unit_tests 的 GTest 用例数
#    46 → 47）。
# ★ **事实订正（2026-09-28，S4 变异实测推翻本注释原话）**：原文写「删掉这一行会让那条守卫**静默消失**
#    （既不注册、也不 skip、也不报错）」——**已不成立**。实测：删掉本行 + 重新 configure，后果是
#    **硬编译失败** —— `tests/win/test_arcface_win_recognizer_selfcheck.cpp` 里那对
#    `#ifndef RK_TEST_SOURCE_ROOT / #error`（就在该文件开头）会让构建直接报 **C1189**，
#    压根到不了「用例数 47→46」那一步。⇒ 删除本行**不再**是静默降覆盖，而是**响亮的构建中断**。
#    ⚠️ 但原文的担忧方向仍然有效、且这正是要一起看的地方：**若将来有人删掉那个 `#error`**，
#    本行一旦缺席就会真的退回「守卫静默消失」。⇒ 改动前请**同时**看本行与该自检用例的 `#error`。
# ⚠️ 本行**必须恰好一份**：本批曾因编辑失误把它写成**两行**（2026-09-28，被增量核查代理 A5 查出）。
#    两行并存时，注释里那条判据（「删掉本行 ⇒ C1189」）**当场失效** —— 删掉多出来的那份后另一份仍在，
#    宏照样有定义，构建照过，于是真会退回「守卫静默消失（47→46）」，即本注释正要否定的形态。
#    功能上 CMake 会在生成期去重（每目标的 PreprocessorDefinitions 只出现一次），故**无行为影响**；
#    但注释的可核性会被破坏 ⇒ 改这段时请 `grep -c` 数一遍。
target_compile_definitions(win_unit_tests PRIVATE RK_TEST_SOURCE_ROOT="${CMAKE_CURRENT_SOURCE_DIR}")
# 测试接缝编译期开关（FACE-CLEAN-019 同族，2026-09-29 项 B）：WinJsonConfigStore 的
# setReloadTestHookForTesting / setRotateTestHookForTesting 两枚 std::function setter 与成员**仅**在
# 定义了 RK_ENABLE_TEST_SEAMS 时参与编译（见 src/service/include/vf_service/WinJsonConfig.h）。其唯一测试调用点
# tests/win/test_win_json_config.cpp 属本 target，故只在此定义。生产 target（win_local_service）不定义 ⇒ 两个 setter 与成员在生产二进制里**不存在**，误用是**编译错误**。
# 使用边界由 cmake/core.cmake 的 rk_assert_test_seam_boundary() 双向钉死（whitelist 已含 win_unit_tests）。
# ⚠️ 复用 RK_ENABLE_TEST_SEAMS（而非自创宏）是刻意的：本仓只有这一套“测试接缝宏 + 配置期边界断言”机制，
#    照既有范式可让边界断言自动覆盖本 target，无需另写一套。副作用：该宏在 core_gtest_tests 上原本还
#    改 Engine 的 ABI（虚析构），而本 target 不编译 Engine.cpp、也不使用 Engine ⇒ 无该影响。
target_compile_definitions(win_unit_tests PRIVATE RK_ENABLE_TEST_SEAMS VF_ENABLE_TEST_SEAMS)
if(MSVC)
    target_compile_options(win_unit_tests PRIVATE /utf-8)
endif()
target_link_libraries(win_unit_tests
    ${RK_OPENCV_FULL_LIBS}
    mfplat
    mfreadwrite
    mfuuid
    mf
    ole32
    bcrypt
    crypt32
    ws2_32
    shell32
)
# Task W2-1：守护核心（ServiceGuardCore.cpp + GTest 用例）依赖 vf_service_guard 目标存在时
# 才编入 win_unit_tests（用例通过 GetModuleFileNameW 定位同目录 vf_service_guard.exe 作桩引擎）。
# 门控保证 RK_BUILD_WINDOWS_LOCAL_WEB_SERVICE=OFF 时 win_unit_tests 仍可正常构建（无悬空源/链接）。
if(TARGET vf_service_guard)
    target_sources(win_unit_tests PRIVATE
        "src/service/guard/ServiceGuardCore.cpp"
        "src/service/guard/ServiceGuardHttp.cpp"
        "tests/win/test_service_guard.cpp"
    )
    target_include_directories(win_unit_tests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src/service/guard
    )
    # ServiceGuardCore 非便携 ACL 收紧用 advapi32（与上方同用 plain 签名，CMake 禁止混用）。
    target_link_libraries(win_unit_tests advapi32)
    # 必须先产出同目录 vf_service_guard.exe（测试桩引擎）。
    add_dependencies(win_unit_tests vf_service_guard)
endif()
add_test(NAME win_unit_tests COMMAND win_unit_tests)
# 超时保护：win_unit_tests 内的多线程 / 真实 socket 用例若阻塞，会**无限挂起** ctest，
# 故设一个上限把「挂起」降级为一次可观测的 Timeout 失败（**当前值见下方 `set_tests_properties`：180s**）。
# ★ 归因订正（2026-09-28，证伪代理查实、本人复核）：原注释把成因写作「（B06-014）」——
#   **B06-014 实为「FramePipeline 运行时所有权并发的 UAF」（模型热重载释放处理线程正在使用的
#   对象，见 .remember/today-2026-08-06.done.md 与提交 a30b93b），与本处挂起无关**。
#   本超时实际是模板式复制（同一策略也用于 face_infer_unit_tests，见 CMakeLists.txt），
#   并非为某一编号任务而设。⇒ 勿再由该注释推断此处防的是 UAF。
# ★ 如实登记（同一轮，**限定条件必须一并引用**）：本仓曾观测到一次
#   `3 - win_unit_tests (Timeout)`（整体 exit 8，由上一轮审计代理报告），但
#   **当时的 Testing/Temporary/LastTest.log 已被后续跑覆盖 ⇒ 该次挂起的位置与成因均无存证**；
#   且 gtest 输出经 ctest 管道重定向后为块缓冲，被超时杀掉时末段会丢失
#   ⇒ 连「卡在哪个用例」都不能断言。故该次事件**既未证实、也未被否定**。
#   ⚠️ **尤其不得据此宣称「负载性时序 flake 已被排除」**（增量核查 2026-09-28 实测）：同一二进制、
#     同一机器、同一构建下，安静的 ctest 记 `Passed 51.11s`，而本轮**其他几次** ctest 只记
#     11–14s；负载较高时直接跑同一 exe 的**进程总时长**更达 **73.3 / 101.6 / 118.5s**
#     （那几次只跑 1 条 gtest，工作量**更少**）。⇒ **负载敏感度至少 2–4×，最坏样本距本行的上限
#     只剩 ≈1.5s**（按当时的 120s 计）。因此「负载」是一个**仍有实测支持的**候选解释，
#     **不要**引用本注释去否定它。
#   ⚠️ 关于数值：上文那句「偏紧」已由**用户拍板**处理 —— **120 → 180**（2026-09-28）。
#     依据就是上面那条实测：负载下正常时长可达 ~118s，120s 只剩 ~1.5s 余量 ⇒ **正常跑**就可能被
#     误判成挂起。**上调不改变本超时的机制**（它防的仍是「阻塞式挂起」，不是「慢」）—— 但**不要**
#     把这点读成「180 能把『正常但慢』与『真挂起』分开」：ctest 只有一个墙钟阈值，机制上分不开；
#     上调的准确含义是**把误报阈值抬到实测最坏正常值的约 1.5 倍**（对抗性代理在 20 路占核下实测
#     「正常跑完」需 **158.8s = 180 的 88%**）⇒ 再往上加只会让**真挂起**更晚被发现。
#     ⇒ **不要**因为「曾上调过一次」就继续往上加。
#   ⚠️ 同族事实（对抗性代理实测，本注释初版未提）：**负载高时这套用例会「静默跳过」而非变红** ——
#     观测到 `[skip] test_config_quarantine_*: 场景未能构造` 出现在负载运行的日志里。
#     即：高负载下**覆盖在降低**，而这比超时更不易被察觉。
#   ⚠️ 与 `face_infer_unit_tests` 的 120s **不再同值**，这是**有意为之**：那个 target 正常时长
#     ~1.5s、余量充足 ⇒ 不上调。两处注释已分别写清，**勿再当成「同策略复制」而改齐**。
set_tests_properties(win_unit_tests PROPERTIES TIMEOUT 180)

add_executable(win_face_database_perf
    "tests/win/test_face_database_perf.cpp"
    "src/service/src/FaceDatabase.cpp"
    # E3-1：perf 对照需要与 ProfileWinRecognizer 相同的线性检索实现。
    "src/cpp/src/FaceSearch.cpp"
    # Task 4b 后 FaceDatabase.cpp 调用 vflog::logWarn，需要 NativeLog.cpp 参与链接。
    "src/cpp/src/NativeLog.cpp"
    "src/service/src/WinCrypto.cpp"
    "src/service/src/Platform.cpp"
)
target_include_directories(win_face_database_perf PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/service/include
    ${CMAKE_CURRENT_SOURCE_DIR}/src/cpp/include
)
target_compile_definitions(win_face_database_perf PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
if(MSVC)
    target_compile_options(win_face_database_perf PRIVATE /utf-8)
endif()
target_link_libraries(win_face_database_perf
    ${RK_OPENCV_FULL_LIBS}
    bcrypt
    crypt32
)
add_test(NAME win_face_database_perf COMMAND win_face_database_perf)

# ── Install targets ──
# Only install main binaries and the shared library, not tests or benchmarks
if(TARGET win_local_service)
    install(TARGETS win_local_service RUNTIME DESTINATION bin)
endif()
if(TARGET vf_cli)
    install(TARGETS vf_cli RUNTIME DESTINATION bin)
endif()
if(TARGET native-lib)
    install(TARGETS native-lib LIBRARY DESTINATION lib RUNTIME DESTINATION bin)
endif()
if(TARGET inference_bench_cli)
    install(TARGETS inference_bench_cli RUNTIME DESTINATION bin)
endif()
if(TARGET win_face_eval_cli)
    install(TARGETS win_face_eval_cli RUNTIME DESTINATION bin)
endif()
if(TARGET win_face_bench_cli)
    install(TARGETS win_face_bench_cli RUNTIME DESTINATION bin)
endif()
if(TARGET win_replay_export_cli)
    install(TARGETS win_replay_export_cli RUNTIME DESTINATION bin)
endif()

# ── 便携包专属组件（COMPONENT vf_portable）──
# 供便携打包流程以 `cmake --install <build_dir> --config Release --component vf_portable
# --prefix <staging>` 精准产出运行所需的最小闭环：可执行体 + 运行时 DLL + 只读资产，
# 彻底绕开 OpenCV 经 add_subdirectory 带入的头文件/.lib/.cmake 开发产物。
# ⚠️ 严禁在此引用仓库 models/ 目录（即使 RK_COPY_DEV_MODELS=ON）：模型权重不随便携包分发。
if(TARGET win_local_service AND TARGET vf_service_guard)
    install(TARGETS win_local_service vf_service_guard
        RUNTIME DESTINATION . COMPONENT vf_portable)

    # 运行时 DLL：win_local_service 链接的自编译 OpenCV 等共享库（CMake ≥ 3.21）。
    # vf_service_guard 仅链接 Windows 系统 DLL 且 /MT 静态 CRT，当前不会产出额外 DLL；
    # 仍一并声明以便未来新增第三方运行库时自动纳入。
    install(FILES $<TARGET_RUNTIME_DLLS:win_local_service>
        DESTINATION . COMPONENT vf_portable)
    install(FILES $<TARGET_RUNTIME_DLLS:vf_service_guard>
        DESTINATION . COMPONENT vf_portable)

    # OpenCV 延迟加载插件（opencv_videoio_ffmpeg*.dll）：由 LoadLibrary 动态加载，
    # 不出现在静态 PE 导入表，$<TARGET_RUNTIME_DLLS> 收集不到；构建期按 OPTIONAL
    # 从目标输出目录匹配并安装到包根（不依赖具体构建布局/配置名）。
    install(CODE "
        file(GLOB _vf_portable_ffmpeg_dlls \"$<TARGET_FILE_DIR:win_local_service>/opencv_videoio_ffmpeg*.dll\")
        foreach(_vf_portable_ffmpeg_dll IN LISTS _vf_portable_ffmpeg_dlls)
            message(STATUS \"Installing: \${_vf_portable_ffmpeg_dll}\")
            file(INSTALL DESTINATION \"\${CMAKE_INSTALL_PREFIX}/.\" TYPE FILE FILES \"\${_vf_portable_ffmpeg_dll}\")
        endforeach()
        " COMPONENT vf_portable)

    # 只读运行资产（与 win_local_service POST_BUILD 复制内容同源）。
    install(DIRECTORY src/service/app/webroot/
        DESTINATION webroot COMPONENT vf_portable)
    install(FILES app/src/main/assets/lbpcascade_frontalface.xml
        DESTINATION assets COMPONENT vf_portable)
    install(FILES config/holidays_sample.json
        DESTINATION config COMPONENT vf_portable)
    install(FILES scripts/assistant_pair_nodes.py scripts/assistant_adb_ops.py
        DESTINATION tools COMPONENT vf_portable)

    # models/ 只写占位说明（空目录供用户自行导入权重），不引用仓库 models/。
    # 与 Linux 侧一致：file(WRITE) 不自动叠加 DESTDIR，须显式拼接 $ENV{DESTDIR}。
    install(CODE "
        file(MAKE_DIRECTORY \"\$ENV{DESTDIR}\${CMAKE_INSTALL_PREFIX}/models\")
        file(WRITE \"\$ENV{DESTDIR}\${CMAKE_INSTALL_PREFIX}/models/README.txt\"
            \"本目录用于放置用户自行导入的模型权重文件。\\n\"
            \"便携包不分发任何模型权重，请按项目文档将模型复制到此目录。\\n\")
        " COMPONENT vf_portable)
endif()

# profile 装配链供服务与同源单测复用；未启用 ncnn 时明确报告 build_disabled。
set(RK_WINDOWS_PROFILE_SOURCES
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
foreach(profile_target win_local_service win_unit_tests)
    if(TARGET ${profile_target})
        target_sources(${profile_target} PRIVATE ${RK_WINDOWS_PROFILE_SOURCES})
        target_compile_definitions(${profile_target} PRIVATE RK_HAVE_NCNN=$<IF:$<BOOL:${RK_HAVE_NCNN}>,1,0> VF_HAVE_NCNN=$<IF:$<BOOL:${RK_HAVE_NCNN}>,1,0>)
        if(RK_HAVE_NCNN AND RK_NCNN_TARGET)
            target_link_libraries(${profile_target} ${RK_NCNN_TARGET})
        endif()
    endif()
endforeach()
target_sources(win_unit_tests PRIVATE "tests/win/test_profile_runtime.cpp")
