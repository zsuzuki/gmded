#include "file.hpp"
#include <cerrno>
#include <copyfile.h>
#include <cstdlib>
#include <fcntl.h>
#include <filesystem>
#include <stdexcept>
#include <system_error>
#include <unistd.h>

namespace gmd {
namespace fs = std::filesystem;
namespace {
struct Fd {
    int fd = -1;
    ~Fd() { if (fd >= 0) close(fd); }
};
[[noreturn]] void fail(const char* what) {
    throw std::system_error(errno, std::generic_category(), what);
}
std::optional<struct stat> inspect(const std::string& path) {
    struct stat s{};
    if (lstat(path.c_str(), &s) < 0) {
        if (errno == ENOENT) return {};
        fail("ファイルを確認できません");
    }
    if (!S_ISREG(s.st_mode)) throw std::runtime_error("通常ファイルを指定してください");
    return s;
}
}

File::File(std::string path) : name(std::move(path)) {
    if (name.empty()) return;
    if (name.starts_with("~/") && std::getenv("HOME")) name.replace(0, 1, std::getenv("HOME"));
    if (!validText(name)) throw std::runtime_error("ファイル名が UTF-8 ではありません");
    auto absolute = fs::absolute(name);
    if (absolute.filename().empty()) throw std::runtime_error("ファイル名を指定してください");
    // Follow an existing symlink once. Never replace the link itself.
    target = fs::is_symlink(absolute) ? fs::canonical(absolute).string() : absolute.string();
    original = inspect(target);
}

bool File::sameTarget(const File& other) const {
    return target == other.target || (original && other.original &&
        original->st_dev == other.original->st_dev && original->st_ino == other.original->st_ino);
}

void File::check() const {
    const auto s = inspect(target);
    if (!s && !original) return;
    if (!s || !original || s->st_dev != original->st_dev || s->st_ino != original->st_ino ||
        s->st_size != original->st_size || s->st_mtimespec.tv_sec != original->st_mtimespec.tv_sec ||
        s->st_mtimespec.tv_nsec != original->st_mtimespec.tv_nsec)
        throw std::runtime_error("外部で変更されています。C-x C-w で別名保存できます");
}

std::string File::read() const {
    if (!original) return {};
    Fd input{open(target.c_str(), O_RDONLY | O_NOFOLLOW)};
    if (input.fd < 0) fail("開けません");
    std::string data;
    data.reserve(original->st_size);
    char buf[65536];
    for (;;) {
        ssize_t n = ::read(input.fd, buf, sizeof buf);
        if (!n) break;
        if (n < 0) {
            if (errno == EINTR) continue;
            fail("読み込めません");
        }
        data.append(buf, n);
    }
    check();
    return data;
}

void File::save(SV data) {
    if (target.empty()) throw std::runtime_error("保存先を指定してください");
    check();
    Fd source;
    if (original) {
        source.fd = open(target.c_str(), O_RDWR | O_NOFOLLOW);
        if (source.fd < 0) fail("書き込めません");
    }
    auto tmp = (fs::path(target).parent_path() / ".gmded.XXXXXX").string();
    Fd output{mkstemp(tmp.data())};
    if (output.fd < 0) fail("一時ファイルを作成できません");
    try {
        while (!data.empty()) {
            ssize_t n = write(output.fd, data.data(), data.size());
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) fail("書き込み失敗");
            data.remove_prefix(n);
        }
        if (original) {
            if (fcopyfile(source.fd, output.fd, nullptr, COPYFILE_XATTR | COPYFILE_ACL) < 0 ||
                fchmod(output.fd, original->st_mode & 0777) < 0) fail("属性の保存失敗");
        } else {
            mode_t mask = umask(0);
            umask(mask);
            if (fchmod(output.fd, 0666 & ~mask) < 0) fail("属性の設定失敗");
        }
        if (fsync(output.fd) < 0) fail("書き込み失敗");
        int fd = output.fd;
        output.fd = -1;
        if (close(fd) < 0) fail("書き込み失敗");
        check();
        if (original) {
            if (rename(tmp.c_str(), target.c_str()) < 0) fail("置き換え失敗");
        } else {
            if (renamex_np(tmp.c_str(), target.c_str(), RENAME_EXCL) < 0) fail("新規保存失敗");
        }
    } catch (...) {
        unlink(tmp.c_str());
        throw;
    }
    original = inspect(target);
}
}
