#include "board/flash_config.h"

#include "board/device_secrets.h"
#include "stm32f4xx.h"

namespace {

constexpr uintptr_t kSectorAddr  = 0x08060000u;   // STM32F407 Sector 7
constexpr uint32_t  kSectorSize  = 128u * 1024u;
constexpr uint32_t  kSectorNum   = 7u;
// The first 4 KiB of the sector hold DeviceSecrets; log records follow it.
constexpr uintptr_t kSlotBase    = kSectorAddr + DeviceSecrets::kAreaBytes;

constexpr uint32_t  kMagic       = 0x43464731u;   // "CFG1"
constexpr uint8_t   kVersion     = 1u;
constexpr uint32_t  kErasedWord  = 0xFFFFFFFFu;

constexpr uint32_t  kFlashKey1   = 0x45670123u;
constexpr uint32_t  kFlashKey2   = 0xCDEF89ABu;

struct alignas(4) FlashRecord {
    uint32_t magic;
    uint8_t  version;
    uint8_t  logs_enabled;
    uint8_t  log_level;
    uint8_t  reserved;
    uint32_t seq;
    uint32_t crc;
};
static_assert(sizeof(FlashRecord) == 16u, "FlashRecord must be 4 x 32-bit words");

constexpr uint32_t kSlotCount = (kSectorSize - DeviceSecrets::kAreaBytes) / sizeof(FlashRecord);

// Only the DeviceSecrets blob is preserved; the rest of its 4 KiB area is unused.
constexpr uint32_t kSecretsWords = (sizeof(DeviceSecrets::Blob) + 3u) / 4u;
uint32_t g_secrets_backup[kSecretsWords];

uint32_t record_crc(const FlashRecord& r) noexcept
{
    const uint8_t* p = reinterpret_cast<const uint8_t*>(&r);
    uint32_t h = 2166136261u;   // FNV-1a 32-bit
    for (uint32_t i = 0; i < 12u; ++i) {
        h ^= p[i];
        h *= 16777619u;
    }
    return h;
}

bool is_erased(const FlashRecord& r) noexcept
{
    const uint32_t* w = reinterpret_cast<const uint32_t*>(&r);
    return w[0] == kErasedWord && w[1] == kErasedWord &&
           w[2] == kErasedWord && w[3] == kErasedWord;
}

bool is_valid(const FlashRecord& r) noexcept
{
    if (r.magic != kMagic || r.version != kVersion) return false;
    if (r.logs_enabled > 1u) return false;
    if (r.log_level > static_cast<uint8_t>(LogLevel::Off)) return false;
    return record_crc(r) == r.crc;
}

const FlashRecord* slot_ptr(uint32_t idx) noexcept
{
    return reinterpret_cast<const FlashRecord*>(kSlotBase + idx * sizeof(FlashRecord));
}

void flash_wait() noexcept
{
    while ((FLASH->SR & FLASH_SR_BSY) != 0u) {}
}

void flash_clear_errors() noexcept
{
    FLASH->SR = FLASH_SR_EOP | FLASH_SR_SOP | FLASH_SR_WRPERR |
                FLASH_SR_PGAERR | FLASH_SR_PGPERR | FLASH_SR_PGSERR;
}

bool flash_unlock() noexcept
{
    if ((FLASH->CR & FLASH_CR_LOCK) != 0u) {
        FLASH->KEYR = kFlashKey1;
        FLASH->KEYR = kFlashKey2;
    }
    return (FLASH->CR & FLASH_CR_LOCK) == 0u;
}

void flash_lock() noexcept
{
    FLASH->CR |= FLASH_CR_LOCK;
}

bool flash_erase_sector7() noexcept
{
    flash_wait();
    flash_clear_errors();
    // PSIZE = 0b10 (x32, 2.7-3.6 V VDD), SNB = 7, SER = 1.
    FLASH->CR = FLASH_CR_PSIZE_1 | (kSectorNum << 3u) | FLASH_CR_SER;
    FLASH->CR |= FLASH_CR_STRT;
    flash_wait();
    const uint32_t sr = FLASH->SR;
    FLASH->CR = 0u;
    return (sr & (FLASH_SR_WRPERR | FLASH_SR_PGAERR | FLASH_SR_PGPERR | FLASH_SR_PGSERR)) == 0u;
}

bool flash_program_word(uintptr_t addr, uint32_t value) noexcept
{
    flash_wait();
    flash_clear_errors();
    FLASH->CR = FLASH_CR_PSIZE_1 | FLASH_CR_PG;
    *reinterpret_cast<volatile uint32_t*>(addr) = value;
    __DSB();
    flash_wait();
    const uint32_t sr = FLASH->SR;
    FLASH->CR = 0u;
    return (sr & (FLASH_SR_WRPERR | FLASH_SR_PGAERR | FLASH_SR_PGPERR | FLASH_SR_PGSERR)) == 0u;
}

// Erases Sector 7 for a new log record, but keeps the DeviceSecrets block:
// it is copied to RAM first and programmed back word by word afterwards.
bool erase_sector7_keep_secrets() noexcept
{
    const uint32_t* secrets = reinterpret_cast<const uint32_t*>(DeviceSecrets::kAddress);
    bool has_secrets = false;
    for (uint32_t i = 0; i < kSecretsWords; ++i) {
        g_secrets_backup[i] = secrets[i];
        if (secrets[i] != kErasedWord) has_secrets = true;
    }

    if (!flash_erase_sector7()) return false;
    if (!has_secrets) return true;

    for (uint32_t i = 0; i < kSecretsWords; ++i) {
        if (g_secrets_backup[i] == kErasedWord) continue;
        if (!flash_program_word(DeviceSecrets::kAddress + i * sizeof(uint32_t),
                                g_secrets_backup[i])) {
            return false;
        }
    }
    return true;
}

bool flash_program_record(uint32_t idx, const FlashRecord& rec) noexcept
{
    const uint32_t* src = reinterpret_cast<const uint32_t*>(&rec);
    volatile uint32_t* dst =
        reinterpret_cast<volatile uint32_t*>(kSlotBase + idx * sizeof(FlashRecord));

    flash_wait();
    flash_clear_errors();
    FLASH->CR = FLASH_CR_PSIZE_1 | FLASH_CR_PG;

    for (uint32_t i = 0; i < 4u; ++i) {
        dst[i] = src[i];
        __DSB();
        flash_wait();
    }

    const uint32_t sr = FLASH->SR;
    FLASH->CR = 0u;
    if ((sr & (FLASH_SR_WRPERR | FLASH_SR_PGAERR | FLASH_SR_PGPERR | FLASH_SR_PGSERR)) != 0u) {
        return false;
    }
    return is_valid(*slot_ptr(idx));
}

} // namespace

namespace FlashConfig {

bool load(DeviceConfig& out) noexcept
{
    bool found = false;
    for (uint32_t i = 0; i < kSlotCount; ++i) {
        const FlashRecord& r = *slot_ptr(i);
        if (is_erased(r)) break;
        if (is_valid(r)) {
            out.logs_enabled = (r.logs_enabled != 0u);
            out.log_level    = static_cast<LogLevel>(r.log_level);
            found            = true;
        }
    }
    return found;
}

bool save(const DeviceConfig& cfg) noexcept
{
    DeviceConfig current{};
    bool         has_current = false;
    uint32_t     last_seq    = 0u;
    uint32_t     free_slot   = kSlotCount;

    for (uint32_t i = 0; i < kSlotCount; ++i) {
        const FlashRecord& r = *slot_ptr(i);
        if (is_erased(r)) {
            free_slot = i;
            break;
        }
        if (is_valid(r)) {
            current.logs_enabled = (r.logs_enabled != 0u);
            current.log_level    = static_cast<LogLevel>(r.log_level);
            last_seq             = r.seq;
            has_current          = true;
        }
    }

    if (has_current && current == cfg) {
        return true;   // already persisted
    }

    FlashRecord rec{};
    rec.magic        = kMagic;
    rec.version      = kVersion;
    rec.logs_enabled = cfg.logs_enabled ? 1u : 0u;
    rec.log_level    = static_cast<uint8_t>(cfg.log_level);
    rec.reserved     = 0u;
    rec.seq          = last_seq + 1u;
    rec.crc          = record_crc(rec);

    const uint32_t primask = __get_PRIMASK();
    __disable_irq();

    bool ok = flash_unlock();
    if (ok && free_slot >= kSlotCount) {
        ok        = erase_sector7_keep_secrets();
        free_slot = 0u;
    }
    if (ok) {
        ok = flash_program_record(free_slot, rec);
    }
    flash_lock();

    __set_PRIMASK(primask);
    return ok;
}

} // namespace FlashConfig
