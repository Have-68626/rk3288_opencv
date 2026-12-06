#pragma once
#include "ServiceNamespaceCompat.h"  // M2-2b: rk_win 兼容别名（M2-3b 移除）


#include "FramePipeline.h"

#include <string>

namespace vf_service {

std::string buildFacesJson(const FacesSnapshot& s);

}  // namespace vf_service

