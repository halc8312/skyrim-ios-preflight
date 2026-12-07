/* SPDX-License-Identifier: GPL-3.0-only */
#include "enb_image.h"
#include "enb_exec.h"
#include "d3dx_image.h"

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace {
constexpr size_t maxFileBytes = 16u << 20;
constexpr size_t maxPresetBytes = 64u << 20;

struct File {
    int fd;
    ~File() { if (fd >= 0) close(fd); }
};

// Match Windows names without following links or picking between case aliases.
// Opening each component relative to the directory just scanned also keeps the
// lookup inside the imported preset if a package is replaced during loading.
int openAsset(const char* directory, std::string name, std::string& key) {
    std::replace(name.begin(), name.end(), '\\', '/');
    if (name.empty() || name.find(':') != std::string::npos) return -1;
    File parent{open(directory, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC)};
    if (parent.fd < 0) return -1;
    for (size_t at = 0; ; ) {
        const size_t slash = name.find('/', at);
        const std::string leaf = name.substr(at, slash == name.npos ? name.npos : slash - at);
        if (leaf.empty() || leaf == "." || leaf == "..") return -1;
        const int scan = openat(parent.fd, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (scan < 0) return -1;
        DIR* entries = fdopendir(scan);
        if (!entries) { close(scan); return -1; }
        std::string matched;
        bool unique = true;
        for (;;) {
            errno = 0;
            const auto* entry = readdir(entries);
            if (!entry) { unique = errno == 0; break; }
            if (strcasecmp(entry->d_name, leaf.c_str())) continue;
            if (!matched.empty()) { unique = false; break; }
            matched = entry->d_name;
        }
        if (closedir(entries) || !unique || matched.empty()) return -1;
        if (!key.empty()) key += '/';
        key += matched;
        const int flags = O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK;
        if (slash == name.npos) return openat(parent.fd, matched.c_str(), flags);
        const int child = openat(parent.fd, matched.c_str(), flags | O_DIRECTORY);
        if (child < 0) return -1;
        close(parent.fd);
        parent.fd = child;
        at = slash + 1;
    }
}

bool loadImage(IDirect3DDevice9* device, int fd, const char* extension, size_t available, EnbPresetImage& out) {
    struct stat st{};
    if (fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_size < 26 || uint64_t(st.st_size) > maxFileBytes) return false;
    std::vector<uint8_t> file(static_cast<size_t>(st.st_size));
    for (size_t at = 0; at < file.size();) {
        const auto got = read(fd, file.data() + at, file.size() - at);
        if (got < 0 && errno == EINTR) continue;
        if (got <= 0) return false;
        at += size_t(got);
    }
    const bool dds = !strcasecmp(extension, ".dds");
    if (dds) {
        if (std::memcmp(file.data(), "DDS ", 4)) return false;
    } else {
        // The decoder returns 8-bit channels. Reject 16-bit PNGs rather than silently truncating a LUT.
        if (std::memcmp(file.data(), "\x89PNG\r\n\x1a\n", 8) || std::memcmp(file.data() + 12, "IHDR", 4) || file[24] > 8)
            return false;
    }
    NativeD3DXImage info{};
    if (!native_d3dx_image_info(file.data(), file.size(), &info) || info.type != 3 || info.depth != 1 ||
        info.width > 4096 || info.height > 4096 || !info.width || !info.height) return false;
    // Count the logical surface payload across mips, excluding source pitch padding.
    struct Level { size_t offset; uint32_t pitch, rows, rowBytes; };
    std::vector<Level> levels;
    size_t bytes = 0;
    for (unsigned l = 0; l < info.mips; ++l) {
        uint32_t w = info.width, h = info.height, depth = 1;
        Level level{0, w * 4, h, w * 4};
        if (dds) {
            if (!native_d3dx_dds_level(&info, file.size(), 0, l, &level.offset, &w, &h, &depth, &level.pitch, &level.rows))
                return false;
            level.rowBytes = info.block_bytes ? ((w + 3) / 4) * info.block_bytes : w * info.pixel_bytes;
            if (depth != 1 || level.pitch < level.rowBytes) return false;
        }
        const size_t payload = size_t(level.rows) * level.rowBytes;
        if (!payload || payload > available - bytes) return false;
        bytes += payload;
        levels.push_back(level);
    }
    int width = 0, height = 0;
    std::unique_ptr<uint8_t, decltype(&native_d3dx_free_image)> rgba(nullptr, native_d3dx_free_image);
    if (!dds) {
        rgba.reset(native_d3dx_decode_rgba(file.data(), file.size(), &width, &height));
        if (!rgba || unsigned(width) != info.width || unsigned(height) != info.height) return false;
    }
    const auto format = dds ? D3DFORMAT(info.format) : D3DFMT_A8R8G8B8;
    auto release = [](IDirect3DTexture9* t) { t->Release(); };
    IDirect3DTexture9* texture = nullptr;
    if (FAILED(device->CreateTexture(info.width, info.height, info.mips, 0, format, D3DPOOL_SYSTEMMEM, &texture, nullptr)))
        return false;
    std::unique_ptr<IDirect3DTexture9, decltype(release)> staging(texture, release);
    for (unsigned l = 0; l < levels.size(); ++l) {
        const Level& level = levels[l];
        D3DLOCKED_RECT locked{};
        if (FAILED(staging->LockRect(l, &locked, nullptr, 0))) return false;
        const bool writable = locked.pBits && locked.Pitch >= 0 && uint32_t(locked.Pitch) >= level.rowBytes;
        if (writable) {
            for (unsigned y = 0; y < level.rows; ++y) {
                auto* row = static_cast<uint8_t*>(locked.pBits) + size_t(y) * locked.Pitch;
                if (dds) std::memcpy(row, file.data() + level.offset + size_t(y) * level.pitch, level.rowBytes);
                else {
                    const auto* src = rgba.get() + size_t(y) * level.rowBytes;
                    for (unsigned x = 0; x < level.rowBytes; x += 4) {
                        row[x] = src[x + 2]; row[x + 1] = src[x + 1];
                        row[x + 2] = src[x]; row[x + 3] = src[x + 3];
                    }
                }
            }
        }
        if (FAILED(staging->UnlockRect(l)) || !writable) return false;
    }
    if (FAILED(device->CreateTexture(info.width, info.height, info.mips, 0, format, D3DPOOL_DEFAULT, &texture, nullptr)))
        return false;
    std::shared_ptr<IDirect3DTexture9> uploaded(texture, release);
    if (FAILED(device->UpdateTexture(staging.get(), uploaded.get()))) return false;
    out = {std::move(uploaded), bytes};
    return true;
}
} // namespace

bool enb_bind_images(IDirect3DDevice9* device, const char* directory, const EnbLowered& effect,
                     EnbEffectExec& exec, EnbPresetImages& cache, std::string& log) {
    size_t available = maxPresetBytes;
    for (const auto& item : cache) available -= item.second.bytes;
    EnbPresetImages added;
    for (unsigned i = 0; i < effect.texture_count; ++i) {
        const char* resource = effect.texture_resources[i];
        const char* name = effect.textures[i];
        if ((!*resource && !effect.invalid_resource_name[i]) || !exec.samplesImage(0, name)) continue;
        if (effect.invalid_resource_name[i]) { log += std::string("invalid image path for ") + name + "\n"; return false; }
        const char* ext = std::strrchr(resource, '.');
        std::string key;
        File file{openAsset(directory, resource, key)};
        if (!ext || (strcasecmp(ext, ".png") && strcasecmp(ext, ".dds")) || file.fd < 0 ||
            enb_engine_name_status(name, nullptr) >= 0) {
            log += std::string("unsupported or unavailable image: ") + resource + "\n";
            return false;
        }
        const auto shared = cache.find(key);
        if (shared != cache.end()) { exec.setImage(name, shared->second.texture.get()); continue; }
        auto [entry, inserted] = added.try_emplace(key);
        if (inserted) {
            if (!loadImage(device, file.fd, ext, available, entry->second)) {
                log += std::string("image could not be loaded: ") + resource + "\n";
                return false;
            }
            available -= entry->second.bytes;
        }
        exec.setImage(name, entry->second.texture.get());
    }
    cache.merge(added);
    return true;
}
