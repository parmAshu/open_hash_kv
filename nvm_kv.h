#ifndef NVM_KV_H_
#define NVM_KV_H_

#if defined(__has_include)
  #if __has_include(<stdint.h>)
    #include <stdint.h>
  #endif
  #if __has_include(<stddef.h>)
    #include <stddef.h>
  #endif
#else
  #include <stdint.h>
  #include <stddef.h>
#endif

/* Platform integer typedefs */
#ifndef UINT8_MAX
typedef unsigned char       uint8_t;
typedef unsigned short      uint16_t;
typedef unsigned int        uint32_t;
typedef unsigned long long  uint64_t;
typedef signed char         int8_t;
typedef signed short        int16_t;
typedef signed int          int32_t;
typedef signed long long    int64_t;
#endif

#define NVM_MAX_KEY_SIZE 32u
#define NVM_VALUE_SIZE   128u

#define FNV_OFFSET_BASIS_32  2166136261U
#define FNV_PRIME_32         16777619U

// Slot states for crash-consistent state transitions
enum slot_state {
    NVM_SLOT_EMPTY    = 0x0, // Available for allocation
    NVM_SLOT_WRITING  = 0x1, // Torn-write protection: currently being updated
    NVM_SLOT_VALID    = 0x2, // Committed and readable
    NVM_SLOT_TOMBSTONE= 0x3  // Deleted (prevents breaking linear/quadratic probe chains)
};

// Search status codes returned by nvm_kv_search
enum kv_search_status {
    NVM_KV_SEARCH_STATUS_IDLE        = 0x0,
    NVM_KV_SEARCH_STATUS_IN_PROGRESS = 0x1,
    NVM_KV_SEARCH_STATUS_FOUND       = 0x2,
    NVM_KV_SEARCH_STATUS_NOT_FOUND   = 0x3,
    NVM_KV_SEARCH_STATUS_ERROR           = 0x4
};

// Internal states for search state machine
enum kv_search_state {
    NVM_KV_SEARCH_STATE_IDLE    = 0x0,
    NVM_KV_SEARCH_STATE_PROBING = 0x1,
};

// Write status codes returned by nvm_kv_put
enum kv_write_status {
    NVM_KV_WRITE_STATUS_IDLE        = 0x0,
    NVM_KV_WRITE_STATUS_IN_PROGRESS = 0x1,
    NVM_KV_WRITE_STATUS_SUCCESS     = 0x2,
    NVM_KV_WRITE_STATUS_FULL        = 0x3,
    NVM_KV_WRITE_STATUS_ERROR,
    NVM_KV_WRITE_STATUS_READY_TO_WRITE,
    NVM_KV_WRITE_STATUS_NO_SLOT_FOUND,
};

// Internal states for write state machine
enum kv_write_state {
    NVM_KV_WRITE_STATE_IDLE      = 0x0,
    NVM_KV_WRITE_STATE_PROBING   = 0x1,
    NVM_KV_WRITE_STATE_WRITING   = 0x2,
    NVM_KV_WRITE_STATE_CALC_CRC,
    NVM_KV_WRITE_STATE_COMMIT_1,
    NVM_KV_WRITE_STATE_COMMIT_2,
};

// Align to 64 bytes (CPU cache line size) to prevent false sharing and optimize flushes
struct nvm_kv_slot {
    /* --- Cache Line 0: Metadata & Key (64 Bytes) --- */
    
    // 8-byte atomic commit header:
    // Updating this via a single 8-byte atomic store + clwb/sfence commits the slot.
    uint8_t  state;          // 1 byte:  enum slot_state
    uint8_t  key_len;        // 1 byte:  Actual length of the key (0 to NVM_MAX_KEY_SIZE)
    uint32_t checksum;       // 4 bytes: CRC32 of (hash + key + value) to detect torn writes/bit-rot
    
    uint64_t key_hash;       // 8 bytes: 32-bit hash FNV-1a (remaining 32 bits are reserved for future usage)
    
    char     key[NVM_MAX_KEY_SIZE]; // 32 bytes: Inline fixed-size key
    
    union {
      uint8_t  reserved[18];   // 18 bytes: Explicit padding to align 'value' to Cache Line 1
                               // (Can also be used for TTL timestamps or extra key bytes)
      uint8_t  iv[18];         // 16 bytes for initialization vector when value is encrypted
    };

    /* --- Cache Lines 1 & 2: Payload (128 Bytes) --- */
    uint8_t  value[NVM_VALUE_SIZE]; // 128 bytes: Actual user data
} __attribute__((__packed__));

/* KV store global state structure */
struct nvm_kv_state {
    uint32_t num_slots;
    uint32_t base_addr;
};
extern struct nvm_kv_state kv_state;

/* Wrappers to read and write to NVM storage */
int32_t nvm_kv_read(uint32_t address, uint8_t *buff, uint32_t len);
int32_t nvm_kv_write(uint32_t address, const uint8_t *buff, uint32_t len);

int32_t nvm_kv_init(uint32_t base_addr, uint32_t num_slots);
uint32_t nvm_kv_get_num_slots(void);
int32_t nvm_kv_probe_single_slot(uint32_t slot_idx, uint8_t * probe_status);

int32_t nvm_kv_search(const char *key, uint8_t key_len, uint8_t *search_status);
uint32_t nvm_kv_search_get_found_slot(void);
void nvm_kv_search_get_found_value(uint8_t **buff);
void nvm_kv_search_get_found_iv(uint8_t **buff);
uint32_t nvm_kv_search_get_found_checksum(void);
void nvm_kv_search_reset(void);

int32_t nvm_kv_delete_slot(uint32_t slot_offset);

int32_t nvm_kv_put(const char *key, uint32_t key_len, const void *value, uint8_t * iv, uint8_t *write_status);
uint32_t nvm_kv_put_get_written_slot(void);
void nvm_kv_put_reset(void);

/* Hash and utility functions */
uint32_t hash32(const void *key, size_t len);
uint32_t crc32_update(uint32_t crc, const void *data, size_t len);
void resolve_key_hash(const void *key, size_t len, uint16_t *out_slot, uint32_t *out_fingerprint);
int32_t nvm_kv_read_single_slot(uint32_t slot_idx, uint8_t * buff);
int32_t nvm_kv_read_slot_slice(uint32_t slot_idx, uint32_t offset, uint8_t *buff, uint32_t len);

#endif /* NVM_KV_H_ */
