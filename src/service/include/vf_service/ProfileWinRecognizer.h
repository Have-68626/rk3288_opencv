#pragma once


#include "IRecognizer.h"
#include "FaceDatabase.h"
#include "pipeline/RealtimeFacePipeline.h"

#include <cstddef>
#include <memory>
#include <mutex>

class FaceSearchLinearIndex;

namespace vf_service {

// Windows 的配置入口复用核心模型装配，模板持久化仍沿用 DPAPI 保护的加密数据库。
class ProfileWinRecognizer final : public IRecognizer {
public:
    explicit ProfileWinRecognizer(vf_core::RealtimePipelineHooks hooks = vf_core::makeDefaultRealtimePipelineHooks());
    bool initialize(const std::filesystem::path& profileDir, const std::filesystem::path& databasePath, std::string& err);
    std::shared_ptr<const vf_core::RealtimePipelineSnapshot> snapshot() const;
    std::vector<FaceMatch> identify(const cv::Mat& bgr) override;
    bool enrollFromFrame(const std::string& personId, const cv::Mat& bgr, int samplesToTake, int& samplesTakenOut) override;
    bool saveDb() const override;
    void clearDb() override;
    double threshold() const override;
    void setThreshold(double t) override;
    std::vector<std::string> personIds() const override;
    // M4-3a：人员 CRUD；删改成功后立即原子重建只读检索索引。
    PersonMutationResult removePerson(const std::string& personId) override;
    PersonMutationResult renamePerson(const std::string& oldId, const std::string& newId) override;
    std::vector<PersonSummary> listPersonSummaries() const override;

#if defined(RK_ENABLE_TEST_SEAMS)
    /** 只读检索索引是否已发布（测试接缝；生产构建不可见）。 */
    bool searchIndexReadyForTesting() const;
    /** 当前只读检索索引的条目数（无索引时为 0；测试接缝）。 */
    std::size_t searchIndexSizeForTesting() const;
#endif

private:
    bool embedFace(const cv::Mat& bgr, const vf_core::RealtimeFaceBox& box, std::vector<float>& out) const;
    /** 从 db_ 快照重建只读检索索引并原子发布；失败时清空索引，识别回退到线性扫描。 */
    void rebuildSearchIndex();
    vf_core::RealtimeFacePipeline pipeline_;
    FaceDatabase db_;
    std::filesystem::path dbPath_;
    double threshold_ = 0.45;
    bool ready_ = false;
    // 串行化重建，避免并发注册的旧快照覆盖新快照；identify 侧只做原子读取。
    std::mutex indexMu_;
    std::shared_ptr<const FaceSearchLinearIndex> index_;
};

} // namespace vf_service
