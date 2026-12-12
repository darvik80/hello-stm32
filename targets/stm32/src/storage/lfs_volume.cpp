#include "storage/lfs_volume.h"

#include <cstring>

namespace {

constexpr char kPartSuffix[] = ".part";

/// Create every directory above the last '/' of @p path. Existing ones are fine.
bool make_parents(lfs_t* fs, const char* path)
{
    char buf[LfsVolume::kMaxPath];
    std::strncpy(buf, path, sizeof buf);
    buf[sizeof buf - 1] = '\0';
    for (uint32_t i = 1; buf[i] != '\0'; ++i) {
        if (buf[i] != '/') continue;
        buf[i] = '\0';
        const int err = lfs_mkdir(fs, buf);
        if (err != LFS_ERR_OK && err != LFS_ERR_EXIST)
            return false;
        buf[i] = '/';
    }
    return true;
}

} // namespace

LfsVolume::LfsVolume(BlockMedium& medium) noexcept
    : medium_(medium)
{
}

void LfsVolume::configure(const VolumeLayout& layout) noexcept
{
    configured_ = false;
    if (layout.io_size == 0 || layout.io_size > kIoMax || layout.block_size == 0 ||
        layout.block_size % layout.io_size != 0 || layout.block_count < 8)
        return;

    layout_ = layout;
    cfg_    = lfs_config{};
    cfg_.context         = this;
    cfg_.read            = bd_read;
    cfg_.prog            = bd_prog;
    cfg_.erase           = bd_erase;
    cfg_.sync            = bd_sync;
    cfg_.read_size       = layout.io_size;
    cfg_.prog_size       = layout.io_size;
    cfg_.block_size      = layout.block_size;
    cfg_.block_count     = layout.block_count;
    cfg_.block_cycles    = layout.block_cycles;
    cfg_.cache_size      = layout.io_size;
    cfg_.lookahead_size  = kLookahead;
    cfg_.read_buffer      = read_cache_;
    cfg_.prog_buffer      = prog_cache_;
    cfg_.lookahead_buffer = lookahead_;
    configured_ = true;
}

LfsVolume::Result LfsVolume::mount_or_format(bool (*looks_foreign)(const uint8_t* first))
{
    close_read();
    mounted_ = false;
    if (!configured_)
        return Result::Failed;
    if (lfs_mount(&lfs_, &cfg_) == LFS_ERR_OK) {
        mounted_ = true;
        return Result::Mounted;
    }

    // Not LittleFS. Look at the first bytes before writing anything.
    uint8_t first[kIoMax];
    if (!medium_.read(0, first, layout_.io_size))
        return Result::Failed;
    if (looks_foreign && looks_foreign(first))
        return Result::ForeignData;

    if (lfs_format(&lfs_, &cfg_) != LFS_ERR_OK)
        return Result::Failed;
    if (lfs_mount(&lfs_, &cfg_) != LFS_ERR_OK)
        return Result::Failed;
    mounted_ = true;
    return Result::Formatted;
}

bool LfsVolume::format()
{
    if (!configured_)
        return false;
    close_read();
    write_abort();
    if (mounted_) {
        lfs_unmount(&lfs_);
        mounted_ = false;
    }
    if (lfs_format(&lfs_, &cfg_) != LFS_ERR_OK)
        return false;
    if (lfs_mount(&lfs_, &cfg_) != LFS_ERR_OK)
        return false;
    mounted_ = true;
    return true;
}

bool LfsVolume::usage(uint32_t& used_blocks, uint32_t& total_blocks)
{
    if (!mounted_)
        return false;
    const lfs_ssize_t used = lfs_fs_size(&lfs_);
    if (used < 0)
        return false;
    used_blocks  = static_cast<uint32_t>(used);
    total_blocks = cfg_.block_count;
    return true;
}

bool LfsVolume::write_file(const char* path, const void* data, uint32_t len)
{
    if (!mounted_ || !path || std::strlen(path) >= kMaxPath)
        return false;
    if (!make_parents(&lfs_, path))
        return false;
    lfs_file_t file{};
    lfs_file_config fcfg{};
    fcfg.buffer = file_cache_;
    if (lfs_file_opencfg(&lfs_, &file, path,
                         LFS_O_WRONLY | LFS_O_CREAT | LFS_O_TRUNC, &fcfg) != LFS_ERR_OK)
        return false;
    const lfs_ssize_t written = lfs_file_write(&lfs_, &file, data, len);
    const int close_err = lfs_file_close(&lfs_, &file);
    return written == static_cast<lfs_ssize_t>(len) && close_err == LFS_ERR_OK;
}

bool LfsVolume::read_file(const char* path, void* buf, uint32_t cap, uint32_t& len)
{
    len = 0;
    if (!mounted_)
        return false;
    lfs_file_t file{};
    lfs_file_config fcfg{};
    fcfg.buffer = file_cache_;
    if (lfs_file_opencfg(&lfs_, &file, path, LFS_O_RDONLY, &fcfg) != LFS_ERR_OK)
        return false;
    const lfs_ssize_t n = lfs_file_read(&lfs_, &file, buf, cap);
    lfs_file_close(&lfs_, &file);
    if (n < 0)
        return false;
    len = static_cast<uint32_t>(n);
    return true;
}

bool LfsVolume::open_read(const char* path, uint32_t& size)
{
    size = 0;
    if (!mounted_ || reader_open_ || !path || std::strlen(path) >= kMaxPath)
        return false;
    reader_cfg_       = lfs_file_config{};
    reader_cfg_.buffer = reader_cache_;
    if (lfs_file_opencfg(&lfs_, &reader_, path, LFS_O_RDONLY, &reader_cfg_) != LFS_ERR_OK)
        return false;
    const lfs_soff_t s = lfs_file_size(&lfs_, &reader_);
    if (s < 0) {
        lfs_file_close(&lfs_, &reader_);
        return false;
    }
    size          = static_cast<uint32_t>(s);
    reader_open_  = true;
    return true;
}

int LfsVolume::read_at(uint32_t off, void* buf, uint32_t cap)
{
    if (!reader_open_)
        return -1;
    if (lfs_file_seek(&lfs_, &reader_, static_cast<lfs_soff_t>(off), LFS_SEEK_SET) < 0)
        return -1;
    const lfs_ssize_t n = lfs_file_read(&lfs_, &reader_, buf, cap);
    return n < 0 ? -1 : static_cast<int>(n);
}

void LfsVolume::close_read()
{
    if (!reader_open_)
        return;
    reader_open_ = false;
    lfs_file_close(&lfs_, &reader_);
}

bool LfsVolume::write_begin(const char* path)
{
    if (!mounted_ || stream_open_ || !path)
        return false;
    const size_t n = std::strlen(path);
    if (n == 0 || n >= kMaxPath)
        return false;

    std::memcpy(stream_dst_, path, n + 1);
    std::memcpy(stream_tmp_, path, n);
    std::memcpy(stream_tmp_ + n, kPartSuffix, sizeof kPartSuffix);   // includes NUL

    if (!make_parents(&lfs_, stream_dst_))
        return false;

    stream_cfg_ = lfs_file_config{};
    stream_cfg_.buffer = stream_cache_;
    if (lfs_file_opencfg(&lfs_, &stream_, stream_tmp_,
                         LFS_O_WRONLY | LFS_O_CREAT | LFS_O_TRUNC, &stream_cfg_) != LFS_ERR_OK)
        return false;
    stream_open_ = true;
    return true;
}

bool LfsVolume::write_chunk(const void* data, uint32_t len)
{
    if (!stream_open_)
        return false;
    const lfs_ssize_t written = lfs_file_write(&lfs_, &stream_, data, len);
    return written == static_cast<lfs_ssize_t>(len);
}

bool LfsVolume::write_end()
{
    if (!stream_open_)
        return false;
    stream_open_ = false;
    if (lfs_file_close(&lfs_, &stream_) != LFS_ERR_OK) {
        lfs_remove(&lfs_, stream_tmp_);
        return false;
    }
    // lfs_rename replaces an existing target in one step.
    if (lfs_rename(&lfs_, stream_tmp_, stream_dst_) != LFS_ERR_OK) {
        lfs_remove(&lfs_, stream_tmp_);
        return false;
    }
    return true;
}

void LfsVolume::write_abort()
{
    if (!stream_open_)
        return;
    stream_open_ = false;
    lfs_file_close(&lfs_, &stream_);
    lfs_remove(&lfs_, stream_tmp_);
}

bool LfsVolume::remove(const char* path)
{
    if (!mounted_ || !path || path[0] == '\0')
        return false;
    return lfs_remove(&lfs_, path) == LFS_ERR_OK;
}

bool LfsVolume::stat(const char* path, uint32_t& size, bool& is_dir)
{
    size   = 0;
    is_dir = false;
    if (!mounted_ || !path)
        return false;
    lfs_info info{};
    if (lfs_stat(&lfs_, path, &info) != LFS_ERR_OK)
        return false;
    size   = info.size;
    is_dir = (info.type == LFS_TYPE_DIR);
    return true;
}

bool LfsVolume::list_dir(const char* path,
                         bool (*cb)(const char* name, uint32_t size, bool is_dir, void* ctx),
                         void* ctx)
{
    if (!mounted_ || !cb)
        return false;
    const char* target = (path && path[0] != '\0') ? path : "/";
    lfs_dir_t dir{};
    if (lfs_dir_open(&lfs_, &dir, target) != LFS_ERR_OK)
        return false;

    lfs_info info{};
    while (true) {
        const int r = lfs_dir_read(&lfs_, &dir, &info);
        if (r < 0) {
            lfs_dir_close(&lfs_, &dir);
            return false;
        }
        if (r == 0) break;
        if (!cb(info.name, info.size, info.type == LFS_TYPE_DIR, ctx)) break;
    }
    lfs_dir_close(&lfs_, &dir);
    return true;
}

int LfsVolume::bd_read(const lfs_config* c, lfs_block_t block, lfs_off_t off, void* buffer, lfs_size_t size)
{
    LfsVolume& v = *static_cast<LfsVolume*>(c->context);
    const uint32_t addr = block * v.layout_.block_size + off;
    return v.medium_.read(addr, static_cast<uint8_t*>(buffer), size) ? LFS_ERR_OK : LFS_ERR_IO;
}

int LfsVolume::bd_prog(const lfs_config* c, lfs_block_t block, lfs_off_t off, const void* buffer, lfs_size_t size)
{
    LfsVolume& v = *static_cast<LfsVolume*>(c->context);
    const uint32_t addr = block * v.layout_.block_size + off;
    return v.medium_.program(addr, static_cast<const uint8_t*>(buffer), size) ? LFS_ERR_OK : LFS_ERR_IO;
}

int LfsVolume::bd_erase(const lfs_config* c, lfs_block_t block)
{
    LfsVolume& v = *static_cast<LfsVolume*>(c->context);
    const uint32_t addr = block * v.layout_.block_size;
    return v.medium_.erase(addr, v.layout_.block_size) ? LFS_ERR_OK : LFS_ERR_IO;
}

int LfsVolume::bd_sync(const lfs_config*)
{
    return LFS_ERR_OK;   // every program and erase has already completed
}
