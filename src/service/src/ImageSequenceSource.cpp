// 目录图片序列帧源实现（M4-1a）。仅依赖 OpenCV imgcodecs 与平台宽窄串转换。
#include "vf_service/ImageSequenceSource.h"

#include <algorithm>
#include <chrono>
#include <system_error>
#include <utility>

#include <opencv2/imgcodecs.hpp>

#include "vf_service/Platform.h"

namespace vf_service {

namespace {

bool isAsciiDigit(wchar_t c) { return c >= L'0' && c <= L'9'; }

wchar_t toLowerAscii(wchar_t c) { return (c >= L'A' && c <= L'Z') ? static_cast<wchar_t>(c - L'A' + L'a') : c; }

// 自然序比较：连续数字段按数值比较（frame2 < frame10），其余字符按大小写不敏感字典序。
// 数值相等时前导零更少者在前，最后以原始文件名字符串兜底，保证排序结果确定。
bool naturalFilenameLess(const std::filesystem::path& a, const std::filesystem::path& b) {
    const std::wstring sa = a.filename().wstring();
    const std::wstring sb = b.filename().wstring();
    std::size_t i = 0;
    std::size_t j = 0;
    while (i < sa.size() && j < sb.size()) {
        if (isAsciiDigit(sa[i]) && isAsciiDigit(sb[j])) {
            std::size_t iEnd = i;
            std::size_t jEnd = j;
            while (iEnd < sa.size() && isAsciiDigit(sa[iEnd])) ++iEnd;
            while (jEnd < sb.size() && isAsciiDigit(sb[jEnd])) ++jEnd;
            std::size_t iZero = i;
            std::size_t jZero = j;
            while (iZero < iEnd && sa[iZero] == L'0') ++iZero;
            while (jZero < jEnd && sb[jZero] == L'0') ++jZero;
            const std::size_t la = iEnd - iZero;
            const std::size_t lb = jEnd - jZero;
            if (la != lb) return la < lb;
            for (std::size_t k = 0; k < la; ++k) {
                if (sa[iZero + k] != sb[jZero + k]) return sa[iZero + k] < sb[jZero + k];
            }
            if ((iEnd - i) != (jEnd - j)) return (iEnd - i) < (jEnd - j);
            i = iEnd;
            j = jEnd;
            continue;
        }
        const wchar_t ca = toLowerAscii(sa[i]);
        const wchar_t cb = toLowerAscii(sb[j]);
        if (ca != cb) return ca < cb;
        ++i;
        ++j;
    }
    if (i != sa.size() || j != sb.size()) return i == sa.size();
    return sa < sb;
}

bool hasImageExtension(const std::filesystem::path& path) {
    const std::wstring ext = path.extension().wstring();
    std::wstring lower;
    lower.reserve(ext.size());
    for (const wchar_t c : ext) lower.push_back(toLowerAscii(c));
    return lower == L".png" || lower == L".jpg" || lower == L".jpeg" || lower == L".bmp";
}

}  // namespace

ImageSequenceSource::ImageSequenceSource(std::filesystem::path directory) : dir_(std::move(directory)) {}

bool ImageSequenceSource::open(const FrameSourceSpec& spec, SourceOpenResult& out) {
    close();
    out = SourceOpenResult{};

    const std::filesystem::path dir = spec.uri.empty() ? dir_ : std::filesystem::path(spec.uri);
    std::error_code ec;
    if (dir.empty() || !std::filesystem::is_directory(dir, ec)) {
        out.category = ErrorCategory::BackendFailure;
        out.code = "dir_not_found";
        out.message = "图片序列目录不存在或不是目录: " + platform::utf8FromWide(dir.wstring());
        return false;
    }

    std::vector<std::filesystem::path> files;
    std::filesystem::directory_iterator it(dir, ec);
    if (ec) {
        out.category = ErrorCategory::BackendFailure;
        out.code = "dir_unreadable";
        out.message = "图片序列目录无法读取: " + platform::utf8FromWide(dir.wstring());
        return false;
    }
    for (; it != std::filesystem::directory_iterator(); it.increment(ec)) {
        if (ec) {
            files.clear();
            out.category = ErrorCategory::BackendFailure;
            out.code = "dir_unreadable";
            out.message = "图片序列目录遍历失败: " + platform::utf8FromWide(dir.wstring());
            return false;
        }
        std::error_code fileEc;
        if (!it->is_regular_file(fileEc) || fileEc) continue;
        if (!hasImageExtension(it->path())) continue;
        files.push_back(it->path());
    }

    if (files.empty()) {
        out.category = ErrorCategory::BackendFailure;
        out.code = "no_images";
        out.message = "图片序列目录中没有 PNG/JPG/JPEG/BMP 文件: " + platform::utf8FromWide(dir.wstring());
        return false;
    }

    std::sort(files.begin(), files.end(), naturalFilenameLess);
    dir_ = dir;
    files_ = std::move(files);
    next_ = 0;
    loop_ = spec.loop;
    declaredFps_ = spec.fps;
    lastWidth_ = 0;
    lastHeight_ = 0;
    endOfStream_ = false;
    open_ = true;

    out.ok = true;
    out.category = ErrorCategory::None;
    out.code = "ok";
    return true;
}

void ImageSequenceSource::close() {
    files_.clear();
    next_ = 0;
    open_ = false;
    endOfStream_ = false;
    lastWidth_ = 0;
    lastHeight_ = 0;
}

bool ImageSequenceSource::readFrameBgr(cv::Mat& outBgr, std::uint64_t& outTs100ns, FrameReadStatus& status) {
    status = FrameReadStatus{};
    if (!open_) {
        status.kind = FrameReadStatusKind::Error;
        status.category = ErrorCategory::BackendFailure;
        status.code = "not_open";
        status.message = "图片序列未打开";
        return false;
    }
    if (endOfStream_) {
        status.kind = FrameReadStatusKind::EndOfStream;
        status.category = ErrorCategory::None;
        status.code = "end_of_stream";
        status.message = "图片序列已播放完毕";
        return false;
    }

    const std::filesystem::path& path = files_[next_];
    cv::Mat frame = cv::imread(platform::utf8FromWide(path.wstring()), cv::IMREAD_COLOR);
    if (frame.empty()) {
        status.kind = FrameReadStatusKind::Error;
        status.category = ErrorCategory::BackendFailure;
        status.code = "decode_failed";
        status.message = "图片无法解码: " + platform::utf8FromWide(path.wstring());
        return false;
    }

    outBgr = frame;
    lastWidth_ = frame.cols;
    lastHeight_ = frame.rows;
    ++next_;
    if (next_ >= files_.size()) {
        if (loop_) {
            next_ = 0;
        } else {
            endOfStream_ = true;
        }
    }

    // 时间戳口径与物理相机一致：进程内单调时钟、单位 100ns（仅用于渲染/日志展示）。
    static const auto epoch = std::chrono::steady_clock::now();
    const auto delta = std::chrono::steady_clock::now() - epoch;
    outTs100ns = static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(delta).count() / 100);

    status.kind = FrameReadStatusKind::Ok;
    status.category = ErrorCategory::None;
    status.code = "ok";
    return true;
}

SourceInfo ImageSequenceSource::info() const {
    SourceInfo si;
    si.type = FrameSourceType::ImageSequence;
    si.width = lastWidth_;
    si.height = lastHeight_;
    si.fps = declaredFps_;
    si.displayName = dir_.wstring();
    return si;
}

}  // namespace vf_service
