#ifndef LFS_VOLUME_H
#define LFS_VOLUME_H

#include <cstdint>

#include "lfs.h"

/**
 * @brief Byte-addressed storage under one LittleFS volume.
 *
 * Addresses are relative to the start of the volume. The volume never asks for
 * more than LfsVolume::kIoMax bytes per call, and never programs a range that
 * was not erased first (LittleFS erases blocks before reuse).
 */
class BlockMedium {
public:
    virtual ~BlockMedium() = default;

    /** @brief Read @p len bytes at @p addr. */
    virtual bool read(uint32_t addr, uint8_t* buf, uint32_t len) = 0;

    /** @brief Program @p len bytes at @p addr; the range is erased. */
    virtual bool program(uint32_t addr, const uint8_t* buf, uint32_t len) = 0;

    /** @brief Erase @p len bytes at @p addr (a whole block) so they read 0xFF. */
    virtual bool erase(uint32_t addr, uint32_t len) = 0;
};

/** @brief Geometry of a volume, fixed once the medium is known. */
struct VolumeLayout {
    uint32_t block_size;    ///< Erase unit, a multiple of io_size.
    uint32_t block_count;   ///< Blocks in the volume.
    uint32_t io_size;       ///< read, program and cache size; at most LfsVolume::kIoMax.
    int32_t  block_cycles;  ///< Erase cycles before wear levelling moves data; -1 = medium levels it.
};

/**
 * @brief LittleFS on a BlockMedium, with a guarded format policy and atomic file replacement.
 *
 * Built without malloc: every buffer is a member. Single owner: one process calls
 * these functions at a time.
 */
class LfsVolume {
public:
    /** @brief Largest read/program/cache size the static buffers hold. */
    static constexpr uint32_t kIoMax       = 512;
    static constexpr uint32_t kLookahead   = 32;
    static constexpr uint32_t kMaxPath     = 64;   ///< Includes the NUL.

    /** @brief Outcome of mount_or_format(). */
    enum class Result : uint8_t {
        Mounted,      ///< Existing LittleFS mounted.
        Formatted,    ///< Blank volume formatted and mounted.
        ForeignData,  ///< Volume holds other data; not touched.
        Failed,       ///< Read, mount or format failed.
    };

    explicit LfsVolume(BlockMedium& medium) noexcept;

    /** @brief Set the geometry. Must be called before any other operation. */
    void configure(const VolumeLayout& layout) noexcept;

    /**
     * @brief Mount the volume, or format it when it is blank.
     * @param looks_foreign  Called with the first io_size bytes when mounting fails;
     *                       returns true for data that must not be overwritten.
     */
    Result mount_or_format(bool (*looks_foreign)(const uint8_t* first));

    /** @brief Erase the volume's filesystem and create an empty one. Destroys its files. */
    bool format();

    bool mounted() const noexcept { return mounted_; }

    /** @brief Blocks in use and blocks in total. */
    bool usage(uint32_t& used_blocks, uint32_t& total_blocks);

    /** @brief Create or replace a file in one call. Creates missing parent directories. */
    bool write_file(const char* path, const void* data, uint32_t len);

    /** @brief Read a whole file; @p len receives the bytes copied (may be truncated to @p cap). */
    bool read_file(const char* path, void* buf, uint32_t cap, uint32_t& len);

    /**
     * @brief Open a file for ranged reads. One reader at a time; independent of the write stream.
     * @param[out] size  Receives the file size in bytes.
     * @return false if not mounted, a reader is open, or the file does not exist.
     */
    bool open_read(const char* path, uint32_t& size);

    /** @brief Copy bytes at @p off of the open file. @return bytes copied, 0 at the end, -1 on error. */
    int read_at(uint32_t off, void* buf, uint32_t cap);

    /** @brief Close the reader opened by open_read(). No-op without one. */
    void close_read();

    /**
     * @brief Start a streamed write. Creates missing parent directories. Bytes go to
     *        "<path>.part" and replace @p path only in write_end(). One stream at a time.
     * @return false if not mounted, a stream is open, the name is too long or the
     *         temporary file cannot be created.
     */
    bool write_begin(const char* path);

    /** @brief Append bytes to the open stream. */
    bool write_chunk(const void* data, uint32_t len);

    /** @brief Close the stream and move it over the target. The temporary file is removed on failure. */
    bool write_end();

    /** @brief Close the stream and remove its temporary file. No-op without a stream. */
    void write_abort();

    /** @brief Delete a file or empty directory. */
    bool remove(const char* path);

    /** @brief Inspect a file or directory. */
    bool stat(const char* path, uint32_t& size, bool& is_dir);

    /** @brief Iterate directory entries. Callback returns false to stop early. */
    bool list_dir(const char* path,
                  bool (*cb)(const char* name, uint32_t size, bool is_dir, void* ctx),
                  void* ctx);

private:
    static int bd_read(const lfs_config* c, lfs_block_t block, lfs_off_t off, void* buffer, lfs_size_t size);
    static int bd_prog(const lfs_config* c, lfs_block_t block, lfs_off_t off, const void* buffer, lfs_size_t size);
    static int bd_erase(const lfs_config* c, lfs_block_t block);
    static int bd_sync(const lfs_config* c);

    BlockMedium& medium_;
    bool         configured_ = false;
    bool         mounted_    = false;
    lfs_t        lfs_{};
    lfs_config   cfg_{};
    VolumeLayout layout_{};

    // Static-style buffers owned by the volume (LFS_NO_MALLOC).
    uint8_t read_cache_[kIoMax]{};
    uint8_t prog_cache_[kIoMax]{};
    uint8_t file_cache_[kIoMax]{};
    uint8_t stream_cache_[kIoMax]{};
    uint8_t lookahead_[kLookahead]{};

    bool            stream_open_ = false;
    lfs_file_t      stream_{};
    lfs_file_config stream_cfg_{};
    char            stream_dst_[kMaxPath]{};
    char            stream_tmp_[kMaxPath + 5]{};   ///< Path plus ".part" and NUL.

    bool            reader_open_ = false;
    lfs_file_t      reader_{};
    lfs_file_config reader_cfg_{};
    uint8_t         reader_cache_[kIoMax]{};
};

#endif // LFS_VOLUME_H
