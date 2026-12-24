#pragma once

// Task W2-3（W-04）：共享服务 /api/v1/service/* 管理端点注册入口。
//
// 4 个端点均为 Admin 作用域（L0/L1 由 EndpointRegistry 统一返回 403 forbidden）；
// 经 ServiceGuardClient 转调 vf_service_guard 回环控制 API；未配置/不可达/非 Windows 平台
// 统一返回 503 service_guard_unavailable。

namespace vf_service {

class EndpointRegistry;

void registerServiceManageHandlers(EndpointRegistry& reg);

}  // namespace vf_service
