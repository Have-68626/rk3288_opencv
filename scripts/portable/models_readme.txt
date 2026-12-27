models/ 模型目录说明
====================

本包不随包分发任何模型权重文件（与 Android APK 合规口径一致）：严禁将
.param / .bin / .onnx / .pb / .pbtxt / .caffemodel / .tflite / .pt 等权重打入
便携压缩包。请将你自行获取并确认许可的模型手工放入本目录（与主服务可执行文件
同级的 models/ 目录）。

一、建议放置的文件（示例，具体以你使用的推理后端为准）
------------------------------------------------------
  人脸识别（ArcFace）：
    arcface_w600k_r50.onnx
  人脸检测（OpenCV DNN）：
    opencv_face_detector_uint8.pb
    opencv_face_detector.pbtxt
  其他后端（如 ncnn）模型：
    按对应配置命名放入 models/ 或 models/<子目录>/，例如 *.param、*.bin。

二、便携模式下的解析位置
------------------------
- 便携模式（--portable）下，模型默认从 <解压目录>/models/ 解析；
  并兼容回退查找 <解压目录>/storage/models/（避免清理 data/ 时误删手工导入的权重）。
- 模型属于只读资产，位于 data/ 之外，清理或搬移 data/ 不会影响 models/。
- 系统目录模式下请按配置中的绝对路径或既有默认路径放置模型。

三、许可与校验
--------------
- 请自行确认模型来源与许可协议，不要放入来源不明或未经许可的权重。
- 仓库开发者可将模型放在仓库 models/ 或 deps/ 约定位置，并使用
  scripts/verify_face_models.py 校验完整性与哈希；便携包使用者请按模型提供方
  给出的校验值自行核对。
- 本目录随包仅包含本 README.txt 占位文件，不包含任何权重。
