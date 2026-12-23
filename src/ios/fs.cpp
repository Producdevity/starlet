// NAND files in a host folder laid out like starlet::nand's: the running title's data in data/,
// /tmp in tmp/, /shared2 at the top, other paths as on the NAND. Owners and permissions are not
// kept. Interface after WiiBrew's /dev/fs page.
#include "starlet/disc/fst.hpp"
#include "kernel.hpp"

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <stdexcept>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace starlet::ios {
namespace {

constexpr std::int32_t kFsEInval = -101, kFsEAccess = -102, kFsEExist = -105, kFsENoent = -106;
constexpr std::uint32_t kCluster = 0x4000;
constexpr std::uint64_t kFileNs = 50000;

enum FsIoctl : std::uint32_t {
    kFsGetStats = 0x02,
    kFsCreateDirectory = 0x03,
    kFsReadDirectory = 0x04,
    kFsSetAttr = 0x05,
    kFsGetAttr = 0x06,
    kFsDelete = 0x07,
    kFsRename = 0x08,
    kFsCreateFile = 0x09,
    kFsSetFileVerCtrl = 0x0A,
    kFsGetFileStats = 0x0B,
    kFsGetUsage = 0x0C,
    kFsShutdown = 0x0D,
};

std::string root;
std::string title_hi, title_lo;

// Empty for a path IOS would reject. With changes (create, delete, rename), "/", "/shared2" and
// "/tmp" are rejected too, so a game cannot remove those folders.
std::string host_path(const std::string& nand, bool changes = false) {
    if (nand.empty() || nand[0] != '/' || nand.size() > 64) return {};
    std::vector<std::string> parts;
    std::size_t at = 1;
    while (at <= nand.size()) {
        std::size_t slash = nand.find('/', at);
        if (slash == std::string::npos) slash = nand.size();
        std::string part = nand.substr(at, slash - at);
        if (part == "." || part == "..") return {};
        if (!part.empty()) parts.push_back(std::move(part));
        at = slash + 1;
    }
    std::string out = root;
    std::size_t first = 0;
    if (parts.size() >= 4 && parts[0] == "title" && parts[1] == title_hi && parts[2] == title_lo && parts[3] == "data") {
        out += "/data";
        first = 4;
    } else if (!parts.empty() && parts[0] == "tmp") {
        out += "/tmp";
        first = 1;
    } else if (!parts.empty() && parts[0] == "shared2") {
        first = 1;
    }
    for (std::size_t i = first; i < parts.size(); ++i) out += "/" + starlet::disc::host_name(parts[i]);
    if (changes && first == parts.size() && first != 4) return {};
    return out;
}

// Empty when the path is unreadable or longer than IOS allows.
std::string nand_at(std::uint32_t at) {
    std::string s;
    return string_at(at, 64, s) ? s : std::string();
}

// Undoes host_name's %XX escapes.
std::string nand_name(const std::string& host) {
    std::string out;
    for (std::size_t i = 0; i < host.size(); ++i) {
        if (host[i] == '%' && i + 2 < host.size()) {
            out.push_back(static_cast<char>(std::strtoul(host.substr(i + 1, 2).c_str(), nullptr, 16)));
            i += 2;
        } else {
            out.push_back(host[i]);
        }
    }
    return out;
}

bool make_dirs(const std::string& path) {
    for (std::size_t at = root.size() + 1; at <= path.size(); ++at)
        if (at == path.size() || path[at] == '/') {
            const std::string part = path.substr(0, at);
            if (mkdir(part.c_str(), 0755) != 0 && errno != EEXIST) return false;
        }
    return true;
}

std::int32_t fs_error() {
    switch (errno) {
    case ENOENT: case ENOTDIR: return kFsENoent;
    case EEXIST: case ENOTEMPTY: return kFsEExist;
    case EACCES: case EPERM: case EROFS: return kFsEAccess;
    default: return kFsEInval;
    }
}

class File final : public Handle {
public:
    File(int fd, std::uint32_t mode) : fd_(fd), mode_(mode) {}
    ~File() override { close(); }
    void close() override {
        if (fd_ >= 0) ::close(fd_);
        fd_ = -1;
    }
    Result read(const Request& r) override {
        if (!(mode_ & 1)) return done(kFsEAccess);
        std::uint8_t* p = bytes(r.arg[0], r.arg[1]);
        if (!p) return done(kFsEInval);
        host().before_write(r.arg[0], r.arg[1]);
        const ssize_t n = pread(fd_, p, r.arg[1], position_);
        if (n < 0) return done(fs_error());
        position_ += static_cast<std::uint32_t>(n);
        return done(static_cast<std::int32_t>(n), kFileNs);
    }
    Result write(const Request& r) override {
        if (!(mode_ & 2)) return done(kFsEAccess);
        const std::uint8_t* p = bytes(r.arg[0], r.arg[1]);
        if (!p) return done(kFsEInval);
        const ssize_t n = pwrite(fd_, p, r.arg[1], position_);
        if (n < 0) return done(fs_error());
        position_ += static_cast<std::uint32_t>(n);
        return done(static_cast<std::int32_t>(n), kFileNs);
    }
    Result seek(const Request& r) override {
        struct stat st {};
        fstat(fd_, &st);
        const std::int64_t base = r.arg[1] == 0 ? 0 : r.arg[1] == 1 ? position_ : r.arg[1] == 2 ? st.st_size : -1;
        const std::int64_t to = base + static_cast<std::int32_t>(r.arg[0]);
        if (base < 0 || to < 0 || to > st.st_size) return done(kFsEInval);
        position_ = static_cast<std::uint32_t>(to);
        return done(static_cast<std::int32_t>(position_));
    }
    Result ioctl(const Request& r) override {
        if (r.arg[0] != kFsGetFileStats) return done(kFsEInval);
        struct stat st {};
        fstat(fd_, &st);
        std::uint8_t out[8];
        const std::uint32_t v[2] = {static_cast<std::uint32_t>(st.st_size), position_};
        for (int i = 0; i < 8; ++i) out[i] = std::uint8_t(v[i / 4] >> (24 - 8 * (i % 4)));
        if (r.arg[4] < 8 || !write_guest(r.arg[3], out, 8)) return done(kFsEInval);
        return done(kOk);
    }

private:
    int fd_;
    std::uint32_t mode_, position_ = 0;
};

struct Attr {
    std::uint32_t owner = 0;
    std::uint16_t group = 0;
    std::string path;
    std::uint8_t owner_perm = 3, group_perm = 3, other_perm = 3, attribute = 0;
};
Attr read_attr(std::uint32_t at) {
    Attr a;
    a.owner = load32(at);
    const std::uint8_t* p = bytes(at, 0x4A);
    if (!p) return a;
    a.group = static_cast<std::uint16_t>(p[4] << 8 | p[5]);
    a.path = nand_at(at + 6);
    a.owner_perm = p[0x46];
    a.group_perm = p[0x47];
    a.other_perm = p[0x48];
    a.attribute = p[0x49];
    return a;
}

std::uint64_t usage(const std::string& path, std::uint32_t& inodes) {
    struct stat st {};
    if (stat(path.c_str(), &st) != 0) return 0;
    ++inodes;
    if (!S_ISDIR(st.st_mode)) return (static_cast<std::uint64_t>(st.st_size) + kCluster - 1) / kCluster;
    std::uint64_t clusters = 0;
    if (DIR* d = opendir(path.c_str())) {
        while (dirent* e = readdir(d))
            if (std::strcmp(e->d_name, ".") && std::strcmp(e->d_name, ".."))
                clusters += usage(path + "/" + e->d_name, inodes);
        closedir(d);
    }
    return clusters;
}

class FsDevice final : public Handle {
public:
    Result ioctl(const Request& r) override {
        const std::uint32_t in = r.arg[1], out = r.arg[3], out_size = r.arg[4];
        switch (r.arg[0]) {
        case kFsGetStats: {
            std::uint32_t inodes = 0;
            const std::uint32_t used = static_cast<std::uint32_t>(usage(root, inodes));
            const std::uint32_t v[7] = {kCluster, 0x7800 - used, used, 0, 0, 0x4000 - inodes, inodes};
            std::uint8_t b[28];
            for (int i = 0; i < 28; ++i) b[i] = std::uint8_t(v[i / 4] >> (24 - 8 * (i % 4)));
            if (out_size < 28 || !write_guest(out, b, 28)) return done(kFsEInval);
            return done(kOk);
        }
        case kFsCreateDirectory: {
            const std::string path = host_path(read_attr(in).path, true);
            if (path.empty()) return done(kFsEInval);
            return done(mkdir(path.c_str(), 0755) == 0 ? kOk : fs_error(), kFileNs);
        }
        case kFsSetAttr: return done(kOk);
        case kFsGetAttr: {
            const std::string nand = nand_at(in), path = host_path(nand);
            struct stat st {};
            if (path.empty()) return done(kFsEInval);
            if (stat(path.c_str(), &st) != 0) return done(kFsENoent);
            std::uint8_t b[0x4C] = {};
            const std::uint32_t owner = 0x1000;
            const std::uint16_t group = title().group;
            b[0] = owner >> 24; b[1] = owner >> 16 & 0xFF; b[2] = owner >> 8 & 0xFF; b[3] = owner & 0xFF;
            b[4] = group >> 8; b[5] = group & 0xFF;
            std::memcpy(b + 6, nand.data(), std::min<std::size_t>(nand.size(), 63));
            b[0x46] = 3; b[0x47] = 3; b[0x48] = 3;
            if (out_size < 0x4A || !write_guest(out, b, std::min<std::uint32_t>(out_size, sizeof b))) return done(kFsEInval);
            return done(kOk);
        }
        case kFsDelete: {
            const std::string path = host_path(nand_at(in), true);
            if (path.empty()) return done(kFsEInval);
            struct stat st {};
            if (stat(path.c_str(), &st) != 0) return done(kFsENoent, kFileNs);
            const int rc = S_ISDIR(st.st_mode) ? remove_tree(path) : unlink(path.c_str());
            return done(rc == 0 ? kOk : fs_error(), kFileNs);
        }
        case kFsRename: {
            const std::string from = host_path(nand_at(in), true), to = host_path(nand_at(in + 64), true);
            if (from.empty() || to.empty()) return done(kFsEInval);
            return done(std::rename(from.c_str(), to.c_str()) == 0 ? kOk : fs_error(), kFileNs);
        }
        case kFsCreateFile: {
            const std::string path = host_path(read_attr(in).path, true);
            if (path.empty()) return done(kFsEInval);
            const int fd = ::open(path.c_str(), O_CREAT | O_EXCL | O_WRONLY, 0644);
            if (fd < 0) return done(fs_error(), kFileNs);
            ::close(fd);
            return done(kOk, kFileNs);
        }
        case kFsSetFileVerCtrl: return done(kOk);
        case kFsShutdown: return done(kOk);
        default:
            log("IOS: /dev/fs ioctl %x unknown\n", r.arg[0]);
            return done(kFsEInval);
        }
    }
    Result ioctlv(const Request& r) override {
        switch (r.arg[0]) {
        case kFsReadDirectory: {
            // One argument asks for the entry count, two for up to in[1] names.
            if (r.in.empty() || r.io.empty()) return done(kFsEInval);
            const std::string path = host_path(nand_at(r.in[0].address));
            if (path.empty()) return done(kFsEInval);
            DIR* d = opendir(path.c_str());
            if (!d) return done(errno == ENOTDIR ? kFsEInval : kFsENoent);
            std::vector<std::string> names;
            while (dirent* e = readdir(d))
                if (std::strcmp(e->d_name, ".") && std::strcmp(e->d_name, "..")) names.push_back(nand_name(e->d_name));
            closedir(d);
            if (r.in.size() < 2 || r.io.size() < 2) return done(put32(r.io[0], names.size()) ? kOk : kFsEInval);
            const std::uint32_t max = load32(r.in[1].address);
            std::vector<std::uint8_t> list;
            std::uint32_t count = 0;
            for (const auto& n : names) {
                if (count == max || list.size() + n.size() + 1 > r.io[0].size) break;
                list.insert(list.end(), n.begin(), n.end());
                list.push_back(0);
                ++count;
            }
            write_guest(r.io[0].address, list.data(), static_cast<std::uint32_t>(list.size()));
            return done(put32(r.io[1], count) ? kOk : kFsEInval);
        }
        case kFsGetUsage: {
            if (r.in.empty() || r.io.size() < 2) return done(kFsEInval);
            const std::string path = host_path(nand_at(r.in[0].address));
            struct stat st {};
            if (path.empty()) return done(kFsEInval);
            if (stat(path.c_str(), &st) != 0) return done(kFsENoent);
            std::uint32_t inodes = 0;
            const std::uint32_t clusters = static_cast<std::uint32_t>(usage(path, inodes));
            put32(r.io[0], clusters);
            put32(r.io[1], inodes);
            return done(kOk);
        }
        default:
            log("IOS: /dev/fs ioctlv %x unknown\n", r.arg[0]);
            return done(kFsEInval);
        }
    }

private:
    static int remove_tree(const std::string& path) {
        if (DIR* d = opendir(path.c_str())) {
            while (dirent* e = readdir(d)) {
                if (!std::strcmp(e->d_name, ".") || !std::strcmp(e->d_name, "..")) continue;
                const std::string child = path + "/" + e->d_name;
                struct stat st {};
                if (lstat(child.c_str(), &st) == 0 && S_ISDIR(st.st_mode)) remove_tree(child);
                else unlink(child.c_str());
            }
            closedir(d);
        }
        return rmdir(path.c_str());
    }
};

struct FsService final : Service {
    std::unique_ptr<Handle> open(const std::string&, std::uint32_t, std::int32_t&) override {
        return std::make_unique<FsDevice>();
    }
};

struct FileService final : Service {
    std::unique_ptr<Handle> open(const std::string& nand, std::uint32_t mode, std::int32_t& error) override {
        const std::string path = host_path(nand);
        if (path.empty() || mode == 0 || mode > 3) {
            error = kFsEInval;
            return nullptr;
        }
        struct stat st {};
        if (stat(path.c_str(), &st) != 0 || S_ISDIR(st.st_mode)) {
            error = S_ISDIR(st.st_mode) ? kFsEAccess : kFsENoent;
            return nullptr;
        }
        const int fd = ::open(path.c_str(), mode == 1 ? O_RDONLY : O_RDWR);
        if (fd < 0) {
            error = fs_error();
            return nullptr;
        }
        return std::make_unique<File>(fd, mode);
    }
};

FsService fs_service;
FileService file_service;

// /shared2/sys/SYSCONF, after WiiBrew's SYSCONF page.
enum ConfType : std::uint8_t { kBigArray = 1, kSmallArray = 2, kByte = 3, kLong = 5, kBool = 7 };
struct ConfItem {
    const char* name;
    ConfType type;
    std::vector<std::uint8_t> data;
};

// BT.DINF: the count, ten registered remotes, then the active ones, each an address and a name.
std::vector<std::uint8_t> paired_remotes() {
    std::vector<std::uint8_t> d(0x461);
    constexpr char name[] = "Nintendo RVL-CNT-01";
    d[0] = 1;
    for (std::size_t entry : {std::size_t(1), std::size_t(1 + 10 * 0x46)}) {
        std::memcpy(&d[entry], kRemoteAddress, 6);
        std::memcpy(&d[entry + 6], name, sizeof name - 1);
    }
    return d;
}

std::vector<std::uint8_t> sysconf() {
    const std::vector<ConfItem> items = {
        {"IPL.AR", kByte, {0}},    // 4:3
        {"IPL.LNG", kByte, {1}},   // English
        {"IPL.SADR", kBigArray, std::vector<std::uint8_t>(0x1007)},
        {"IPL.PGS", kByte, {0}},
        {"IPL.E60", kByte, {1}},
        {"IPL.SND", kByte, {1}},   // stereo
        {"IPL.SSV", kByte, {1}},
        {"IPL.IDL", kSmallArray, {0, 0}},
        {"IPL.CD", kBool, {1}},
        {"IPL.DH", kByte, {0}},
        {"IPL.NIK", kSmallArray, std::vector<std::uint8_t>(0x16)},
        {"IPL.PC", kSmallArray, std::vector<std::uint8_t>(0x4A)},
        {"IPL.CB", kLong, {0, 0, 0, 0}},
        {"IPL.UPT", kByte, {2}},
        {"IPL.EULA", kBool, {1}},
        {"IPL.INC", kByte, {8}},
        {"IPL.FRC", kLong, {0, 0, 0, 0x28}},
        {"BT.DINF", kBigArray, paired_remotes()},
        {"BT.CDIF", kBigArray, std::vector<std::uint8_t>(0x205)},
        {"BT.SENS", kLong, {0, 0, 0, 3}},
        {"BT.SPKV", kByte, {0x58}},
        {"BT.MOT", kByte, {1}},
        {"BT.BAR", kByte, {0}},
        {"DVD.CNF", kSmallArray, {1}},
        {"NET.CTPC", kLong, {0, 0, 0, 0}},
        {"WWW.RST", kBool, {0}},
        {"MPLS.MOVIE", kBool, {1}},
    };
    std::vector<std::uint8_t> f(0x4000);
    std::memcpy(f.data(), "SCv0", 4);
    const std::size_t n = items.size();
    f[4] = n >> 8;
    f[5] = n & 0xFF;
    std::size_t at = 6 + 2 * (n + 1);
    for (std::size_t i = 0; i < n; ++i) {
        f[6 + 2 * i] = std::uint8_t(at >> 8);
        f[7 + 2 * i] = std::uint8_t(at);
        const auto& it = items[i];
        const std::size_t len = std::strlen(it.name);
        f[at++] = std::uint8_t(it.type << 5 | (len - 1));
        std::memcpy(&f[at], it.name, len);
        at += len;
        if (it.type == kBigArray) {
            f[at++] = std::uint8_t((it.data.size() - 1) >> 8);
            f[at++] = std::uint8_t(it.data.size() - 1);
        } else if (it.type == kSmallArray) {
            f[at++] = std::uint8_t(it.data.size() - 1);
        }
        std::memcpy(&f[at], it.data.data(), it.data.size());
        at += it.data.size();
    }
    f[6 + 2 * n] = std::uint8_t(at >> 8);
    f[7 + 2 * n] = std::uint8_t(at);
    std::memcpy(&f[0x3FFC], "SCed", 4);
    return f;
}

// /title/00000001/00000002/data/setting.txt: plain text under a rolling XOR key.
std::vector<std::uint8_t> setting_txt() {
    const char text[] = "AREA=USA\r\nMODEL=RVL-001(USA)\r\nDVD=0\r\nMPCH=0x7FFE\r\nCODE=LU\r\nSERNO=000000000\r\n"
                        "VIDEO=NTSC\r\nGAME=US\r\n";
    std::vector<std::uint8_t> f(0x100);
    std::uint32_t key = 0x73B5DBFA;
    for (std::size_t i = 0; i < f.size(); ++i) {
        const std::uint8_t c = i < sizeof text - 1 ? static_cast<std::uint8_t>(text[i]) : 0;
        f[i] = c ^ static_cast<std::uint8_t>(key);
        key = key << 1 | key >> 31;
    }
    return f;
}

void ensure_file(const std::string& nand, const std::vector<std::uint8_t>& contents) {
    const std::string path = host_path(nand);
    struct stat st {};
    if (stat(path.c_str(), &st) == 0) return;
    make_dirs(path.substr(0, path.rfind('/')));
    if (std::FILE* f = std::fopen(path.c_str(), "wb")) {
        std::fwrite(contents.data(), 1, contents.size(), f);
        std::fclose(f);
    }
}

} // namespace

void add_fs(const std::string& nand) {
    root = nand;
    char id[9];
    std::snprintf(id, sizeof id, "%08x", static_cast<unsigned>(title().id >> 32));
    title_hi = id;
    std::snprintf(id, sizeof id, "%08x", static_cast<unsigned>(title().id));
    title_lo = id;
    struct stat st {};
    if (root.empty() || stat(root.c_str(), &st) != 0 || !S_ISDIR(st.st_mode))
        throw std::runtime_error("the NAND folder " + root + " does not exist");
    if (!make_dirs(root + "/data") || !make_dirs(root + "/tmp") || !make_dirs(root + "/sys"))
        throw std::runtime_error("cannot create folders in the NAND folder " + root);
    ensure_file("/shared2/sys/SYSCONF", sysconf());
    ensure_file("/title/00000001/00000002/data/setting.txt", setting_txt());
    add_service("/dev/fs", &fs_service);
    set_file_service(&file_service);
}

} // namespace starlet::ios
