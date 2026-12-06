#pragma once

// M2-2b：服务层内部命名空间已迁至 vf_service。旧名 rk_win 以别名保留至 M2-3b 清理，
// 使本批范围外（如 tests/cpp）的存量消费者无需同批改动即可继续编译。
// 命名空间别名允许重复声明，所有服务公共头均包含本文件。
namespace vf_service {}
namespace rk_win = vf_service;
