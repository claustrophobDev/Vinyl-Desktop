#pragma once

#include <stdint.h>

#define VINYL_DECK_DEVICE_TYPE 0x8000u
#define VINYL_DECK_QUERY CTL_CODE(VINYL_DECK_DEVICE_TYPE, 0x800, METHOD_BUFFERED, FILE_READ_ACCESS)
#define VINYL_DECK_REPORT CTL_CODE(VINYL_DECK_DEVICE_TYPE, 0x801, METHOD_BUFFERED, FILE_WRITE_ACCESS)
#define VINYL_DECK_COUNTERS CTL_CODE(VINYL_DECK_DEVICE_TYPE, 0x802, METHOD_BUFFERED, FILE_READ_ACCESS)
#define VINYL_DECK_ABI_VERSION 2u
#define VINYL_DECK_PATH L"\\\\.\\VinylDeck"

typedef struct VinylDeckInfo {
    uint32_t size;
    uint32_t version;
} VinylDeckInfo;

#define VINYL_DECK_HTTPS_PASSED 1u
#define VINYL_DECK_HTTPS_FAILED 2u
#define VINYL_DECK_BACKUP_SELECTED 3u
#define VINYL_DECK_PRIMARY_RESTORED 4u

typedef struct VinylDeckCounters {
    uint64_t httpsPassed;
    uint64_t httpsFailed;
    uint64_t backupSelected;
    uint64_t primaryRestored;
} VinylDeckCounters;
