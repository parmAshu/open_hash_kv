#include <stdio.h>
#include <stdint.h>
#include <stddef.h>
#include <string.h>

#if __has_include(<open_hash_kv/nvm_kv.h>)
#include <open_hash_kv/nvm_kv.h>
#else
#include "nvm_kv.h"
#endif

struct nvm_kv_state kv_state = {
    .num_slots = 1000U,
    .base_addr = 0U
};

/* Global structure to track the state of KV slot search */
static struct {
    uint8_t  state;                  // Internal state (enum kv_search_state)
    uint8_t  status;                 // Search status (enum kv_search_status)
    char     key[NVM_MAX_KEY_SIZE];      // Key string being searched
    uint8_t  key_len;                // Length of the search key
    uint32_t key_hash;               // 32-bit FNV-1a hash of the key
    uint16_t initial_slot;           // Initial slot derived from key hash
    uint32_t current_slot;           // Current slot index being probed
    uint32_t probe_count;            // Number of slots probed so far
    uint32_t found_slot;             // Slot index where key was located
    struct nvm_kv_slot slot_buf;     // Slot buffer read from NVM
} nvm_kv_search_state;

/* Global structure to track the state of KV write state machine */
static struct {
    uint8_t  state;                      // Internal state (enum kv_write_state)
    uint8_t  status;                     // Write status (enum kv_write_status)
    char     key[NVM_MAX_KEY_SIZE];          // Key string being written
    uint8_t  key_len;                    // Length of the key
    uint32_t key_hash;                   // 32-bit FNV-1a hash of the key
    uint8_t  value[NVM_VALUE_SIZE];          // Value payload buffer
    uint8_t  iv[16u];
    uint16_t initial_slot;               // Initial slot derived from key hash
    uint32_t current_slot;               // Current slot index being probed
    uint32_t target_slot;                // Target slot selected for write
    uint32_t first_tombstone_slot;       // First reusable tombstone slot found
    uint32_t probe_count;                // Number of slots probed so far
    struct nvm_kv_slot slot_buf;         // Slot buffer read from NVM
} kv_write_state;

/**
 * @brief Obtains the actual physical NVM slot address from a slot offset (index).
 *
 * Computes the absolute physical byte address in non-volatile memory (NVM) for a given
 * table slot offset. The address is calculated using the configured base address
 * and the fixed aligned size of each NVM slot:
 *
 *   physical_address = base_addr + (slot_offset * sizeof(struct nvm_kv_slot))
 *
 * @param[in] slot_offset Index/offset of the slot in the table [0, num_slots - 1].
 *
 * @return uint32_t Physical byte address of the slot in NVM, or 0xFFFFFFFFU if
 *                  slot_offset is out of bounds (>= num_slots).
 */
static uint32_t nvm_obtain_slot_address(uint32_t slot_offset) {
    if (slot_offset >= kv_state.num_slots) {
        return 0xFFFFFFFFU;
    }

    return (kv_state.base_addr + (slot_offset * (uint32_t)sizeof(struct nvm_kv_slot)));
}

void nvm_kv_put_reset(void) {
    (void) memset(&kv_write_state, 0, sizeof(kv_write_state));
    kv_write_state.state = NVM_KV_WRITE_STATE_IDLE;
    kv_write_state.status = NVM_KV_WRITE_STATUS_IDLE;
}

void nvm_kv_search_reset(void) {
    (void) memset(&nvm_kv_search_state, 0, sizeof(nvm_kv_search_state));
    nvm_kv_search_state.state = NVM_KV_SEARCH_STATE_IDLE;
    nvm_kv_search_state.status = NVM_KV_SEARCH_STATUS_IDLE;
}

/**
 * @brief Initializes the KV store state with the provided base address and slot count.
 *
 * @param[in] base_addr Physical base byte address in NVM where the slot table begins.
 * @param[in] num_slots Total number of slots allocated for the key-value table (must be > 0).
 *
 * @return int32_t 0 on success, -1 if num_slots is 0.
 */
int32_t nvm_kv_init(uint32_t base_addr, uint32_t num_slots) {
    if (num_slots == 0U) {
        return -1;
    }

    kv_state.base_addr = base_addr;
    kv_state.num_slots = num_slots;

    nvm_kv_search_reset();
    nvm_kv_put_reset();

    return 0;
}

/**
 * @brief Get the number of slots in kv storage from the global state variable.
 */
uint32_t nvm_kv_get_num_slots(void) {
    return kv_state.num_slots;
}

/**
 * @brief Performs a single probing step to detect occupancy
 *
 * @param[in] slot_idx Slot index to prove
 * @param[out] probe_status Pointer to variable where slot state will be stored.
 * @return 0 no success
 */
int32_t nvm_kv_probe_single_slot(uint32_t slot_idx, uint8_t * probe_status) {
    int32_t ret = 0;
    uint32_t slot_addr = 0xFFFFFFFFU;

    /* Validate the slot index */
    if ((probe_status == NULL) ||
        (slot_idx >= kv_state.num_slots)) {
        ret = -1;
    }

    /* Obtain the slot address */
    if (ret == 0) {
        slot_addr = nvm_obtain_slot_address(slot_idx);
        if (slot_addr == 0xFFFFFFFFU) {
            ret = -1;
        }
    }

    if (ret == 0) {
        /* Read from the slot */
       ret = nvm_kv_read(slot_addr, (uint8_t *)probe_status, 1u);
    }

    return ret;
}

int32_t nvm_kv_read_single_slot(uint32_t slot_idx, uint8_t * buff) {
    return nvm_kv_read_slot_slice(slot_idx, 0U, buff, (uint32_t)sizeof(struct nvm_kv_slot));
}

int32_t nvm_kv_read_slot_slice(uint32_t slot_idx, uint32_t offset, uint8_t *buff, uint32_t len) {
    int32_t ret = 0;
    uint32_t slot_addr = 0xFFFFFFFFU;

    /* Validate parameters and ensure the requested slice stays within one slot. */
    if ((buff == NULL) ||
        (len == 0U) ||
        (slot_idx >= kv_state.num_slots) ||
        (offset >= (uint32_t)sizeof(struct nvm_kv_slot)) ||
        (len > ((uint32_t)sizeof(struct nvm_kv_slot) - offset))) {
        ret = -1;
    }

    /* Obtain the slot address */
    if (ret == 0) {
        slot_addr = nvm_obtain_slot_address(slot_idx);
        if (slot_addr == 0xFFFFFFFFU) {
            ret = -1;
        }
    }

    if (ret == 0) {
        ret = nvm_kv_read(slot_addr + offset, buff, len);
    }

    return ret;
}

/**
 * @brief Performs a single probing step in the NVM table.
 *
 * Reads the slot at current_slot via nvm_kv_read and evaluates its slot state
 * using a switch-case block.
 *
 * @param[out] out_slot Optional pointer to store the slot index if found.
 * @return int32_t 0 on success/in-progress, negative error code on failure.
 */
static int32_t nvm_kv_search_probe_single_slot(uint8_t * probe_status) {
    int32_t ret = 0;
    uint32_t slot_addr = 0xFFFFFFFFU;

    /* Obtain the slot address */
    slot_addr = nvm_obtain_slot_address(nvm_kv_search_state.current_slot);
    if (slot_addr == 0xFFFFFFFFU) {
        ret = -1;
    }

    if (ret == 0) {
        /* Read from the slot */
       ret = nvm_kv_read(slot_addr, (uint8_t *)&nvm_kv_search_state.slot_buf, sizeof(struct nvm_kv_slot));
    }

    if (ret == 0) {
        // Switch case block for slot state specific tasks
        switch (nvm_kv_search_state.slot_buf.state) {
            case NVM_SLOT_EMPTY:
            {
                *probe_status = NVM_KV_SEARCH_STATUS_NOT_FOUND;
                break;
            }

            case NVM_SLOT_VALID:
            {
                if ((nvm_kv_search_state.slot_buf.key_len == nvm_kv_search_state.key_len) &&
                    ((uint32_t)nvm_kv_search_state.slot_buf.key_hash == nvm_kv_search_state.key_hash) &&
                    (memcmp(nvm_kv_search_state.slot_buf.key, nvm_kv_search_state.key, nvm_kv_search_state.key_len) == 0)) {
                    // Key found
                    nvm_kv_search_state.found_slot = nvm_kv_search_state.current_slot;
                    *probe_status = NVM_KV_SEARCH_STATUS_FOUND;
                    break;
                }
            }
            /* Mismatch: collision, fall through to advance probe */
            /* fallthrough */

            case NVM_SLOT_TOMBSTONE:
            case NVM_SLOT_WRITING:
            default:
            {
                /* No valid state found */
                nvm_kv_search_state.probe_count++;
                if (nvm_kv_search_state.probe_count >= kv_state.num_slots) {
                    // All slots probed: key not found
                    *probe_status = NVM_KV_SEARCH_STATUS_NOT_FOUND;
                } else {
                    nvm_kv_search_state.current_slot = (nvm_kv_search_state.current_slot + 1U) % kv_state.num_slots;
                    *probe_status = NVM_KV_SEARCH_STATUS_IN_PROGRESS;
                }
                break;
            }
        }
    }

    return ret;
}

/**
 * @brief Non-blocking state machine function to search for a slot matching a key string.
 *
 * Performs one probe step per invocation without blocking the system loop.
 * Called repeatedly by the system loop until the search completes.
 * Uses switch-case blocks for state-specific tasks.
 *
 * @param[in]  key           Null-terminated key string to search for (used to initiate or continue search).
 * @param[in]  force_stop    Non-zero value to immediately abort any active search and reset to IDLE.
 * @param[out] search_status Pointer to receive the current search status:
 *                           - NVM_KV_SEARCH_STATUS_IDLE: No search active
 *                           - NVM_KV_SEARCH_STATUS_IN_PROGRESS: Search underway, continue calling
 *                           - NVM_KV_SEARCH_STATUS_FOUND: Matching key found
 *                           - NVM_KV_SEARCH_STATUS_NOT_FOUND: Key does not exist in table
 *                           - NVM_KV_SEARCH_STATUS_ERROR: Invalid parameter or NVM read failure
 * @param[out] out_slot      Optional pointer to store the slot index if found (can be NULL).
 *
 * @return int32_t 0 on success/in-progress, negative error code on failure.
 */
int32_t nvm_kv_search(const char *key, uint8_t key_len, uint8_t *search_status) {
    uint8_t probe_status;
    uint16_t slot = 0;
    uint32_t fp = 0;
    int32_t ret = 0;

    do {
        /* Validate the parameters */
        if ((key == NULL) ||
            (key_len == 0u) ||
            (key_len > NVM_MAX_KEY_SIZE) ||
            (search_status == NULL)) {
            ret = -1;
            break;
        }

        /* Validate the table state */
        if (kv_state.num_slots == 0u) {
            ret = -2;
            break;
        }

        // Switch-case block for search state specific tasks
        switch (nvm_kv_search_state.state) {
            case NVM_KV_SEARCH_STATE_IDLE: {
                resolve_key_hash(key, key_len, &slot, &fp);
                /* Clear the state for fresh start */
                (void) memset(&nvm_kv_search_state, 0, sizeof(nvm_kv_search_state));
                /* Copy the key and key length */
                (void) memcpy(nvm_kv_search_state.key, key, key_len);
                nvm_kv_search_state.key_len = (uint8_t)key_len;
                /* Copy the fingerprint */
                nvm_kv_search_state.key_hash = fp;
                /* Initailize the slot counters */
                nvm_kv_search_state.initial_slot = slot;
                nvm_kv_search_state.current_slot = slot;
                nvm_kv_search_state.probe_count = 0;
                /* Intialize the status*/
                nvm_kv_search_state.status = NVM_KV_SEARCH_STATUS_IN_PROGRESS;
                /* State change */
                nvm_kv_search_state.state = NVM_KV_SEARCH_STATE_PROBING;
                break;
            }

            case NVM_KV_SEARCH_STATE_PROBING: {
                ret = nvm_kv_search_probe_single_slot(&probe_status);
                if (ret != 0) break;

                if (probe_status == NVM_KV_SEARCH_STATUS_FOUND ||
                    probe_status == NVM_KV_SEARCH_STATUS_NOT_FOUND) {
                    nvm_kv_search_state.state = NVM_KV_SEARCH_STATE_IDLE;
                    nvm_kv_search_state.status = probe_status;
                }
                break;
            }

            default: {
                ret = -1;
                break;
            }
        }
    } while(0);

    if (ret != 0) {
        nvm_kv_search_state.state = NVM_KV_SEARCH_STATE_IDLE;
        nvm_kv_search_state.status = NVM_KV_SEARCH_STATUS_ERROR;
    }
    if (search_status != NULL) {
        *search_status = nvm_kv_search_state.status;
    }

    return ret;
}

uint32_t nvm_kv_search_get_found_slot(void) {
    return nvm_kv_search_state.found_slot;
}

void nvm_kv_search_get_found_value(uint8_t ** buff) {
    *buff = nvm_kv_search_state.slot_buf.value;
}

void nvm_kv_search_get_found_iv(uint8_t ** buff) {
    if (buff != NULL) {
        *buff = nvm_kv_search_state.slot_buf.iv;
    }
}

uint32_t nvm_kv_search_get_found_checksum(void) {
    return nvm_kv_search_state.slot_buf.checksum;
}

/**
 * @brief Deletes an entry at the specified NVM slot offset.
 *
 * Marks the slot as a tombstone (NVM_SLOT_TOMBSTONE) and increments the version counter.
 * Using a tombstone ensures open-addressing probe chains are preserved for lookups
 * while allowing future write operations to reuse the slot.
 *
 * If the slot is already NVM_SLOT_EMPTY or NVM_SLOT_TOMBSTONE, no modification is needed.
 *
 * @param[in] slot_offset Slot index in the table [0, num_slots - 1].
 *
 * @return int32_t 0 on success, negative error code on failure.
 */
int32_t nvm_kv_delete_slot(uint32_t slot_offset) {
    int32_t ret = 0;
    uint32_t slot_addr;
    struct nvm_kv_slot slot;

    if (kv_state.num_slots == 0 || slot_offset >= kv_state.num_slots) {
        ret = -1;
    }

    if (ret == 0) {
        slot_addr = nvm_obtain_slot_address(slot_offset);
        if (slot_addr == 0xFFFFFFFFU) {
            ret = -1;
        }
    }

    if (ret == 0) {
        ret = nvm_kv_read(slot_addr, (uint8_t *)&slot, 1U);
    }

    // If slot is empty or already a tombstone, no action needed
    if ((ret == 0) &&
        (slot.state != NVM_SLOT_EMPTY) && 
        (slot.state != NVM_SLOT_TOMBSTONE)) {
        // Clear the slot
        (void) memset(&slot, 0x0, sizeof(struct nvm_kv_slot));
        // Transition slot to tombstone
        slot.state = NVM_SLOT_TOMBSTONE;
        ret = nvm_kv_write(slot_addr, (const uint8_t *)&slot, sizeof(struct nvm_kv_slot));
    }

    return ret;
}

/**
 * @brief Commits the prepared key-value pair to the target NVM slot.
 *
 * @param[out] out_slot Optional pointer to store the slot index if written.
 * @return int32_t 0 on success, negative error code on failure.
 */
static int32_t kv_write_calc_crc_step(void) {
    uint32_t crc;
    kv_write_state.slot_buf.key_hash = kv_write_state.key_hash;
    kv_write_state.slot_buf.key_len = kv_write_state.key_len;
    (void) memset(kv_write_state.slot_buf.key, 0, sizeof(kv_write_state.slot_buf.key));
    (void) memcpy(kv_write_state.slot_buf.key, kv_write_state.key, kv_write_state.key_len);
    (void) memcpy(kv_write_state.slot_buf.value, kv_write_state.value, NVM_VALUE_SIZE);
    (void) memcpy(kv_write_state.slot_buf.iv, kv_write_state.iv, 16u);
    // Compute CRC32 checksum over (hash + key + value);
    crc = 0xFFFFFFFFU;
    crc = crc32_update(crc, &kv_write_state.slot_buf.key_hash, sizeof(kv_write_state.slot_buf.key_hash));
    crc = crc32_update(crc, kv_write_state.slot_buf.key, sizeof(kv_write_state.slot_buf.key));
    crc = crc32_update(crc, kv_write_state.slot_buf.value, NVM_VALUE_SIZE);
    crc = crc32_update(crc, kv_write_state.slot_buf.iv, 16u);
    kv_write_state.slot_buf.checksum = ~crc;
    return 0;
}

static int32_t kv_write_commit_step_1(void) {
    int32_t ret;
    uint32_t slot_addr = nvm_obtain_slot_address(kv_write_state.target_slot);

    kv_write_state.slot_buf.state = NVM_SLOT_WRITING;
    // Step 1: Write slot content
    ret = nvm_kv_write(slot_addr, (const uint8_t *)&kv_write_state.slot_buf, sizeof(struct nvm_kv_slot));
    return ret;
}

static int32_t kv_write_commit_step_2(void) {
    int32_t ret;
    uint8_t valid_state = NVM_SLOT_VALID;
    uint32_t slot_addr = nvm_obtain_slot_address(kv_write_state.target_slot);

    // Step 2: Commit slot by atomically setting state = NVM_SLOT_VALID
    ret = nvm_kv_write(slot_addr, &valid_state, sizeof(valid_state));
    return ret;
}

/**
 * @brief Performs a single probing step for the write state machine.
 *
 * Reads candidate slot at current_slot and evaluates it via switch-case block.
 *
 * @param[out] out_slot Optional pointer to store the slot index if written.
 * @return int32_t 0 on success/in-progress, negative error code on failure.
 */
static int32_t nvm_kv_write_probe_single_slot(uint8_t *probe_status) {
    int32_t ret = 0;
    uint32_t slot_addr = 0xFFFFFFFFU;

    /* Obtain the slot address */
    slot_addr = nvm_obtain_slot_address(kv_write_state.current_slot);
    if (slot_addr == 0xFFFFFFFFU) {
        ret = -1;
    }

    if (ret == 0) {
        /* Read from the slot */
        ret = nvm_kv_read(slot_addr, (uint8_t *)&kv_write_state.slot_buf, sizeof(struct nvm_kv_slot));
    }

    if (ret == 0) {
        switch (kv_write_state.slot_buf.state) {
            case NVM_SLOT_EMPTY: {
                // Key is not in table. Use first seen tombstone if available, otherwise current slot
                if (kv_write_state.first_tombstone_slot != 0xFFFFFFFFU) {
                    kv_write_state.target_slot = kv_write_state.first_tombstone_slot;
                } else {
                    kv_write_state.target_slot = kv_write_state.current_slot;
                }
                *probe_status = NVM_KV_WRITE_STATUS_READY_TO_WRITE;
                break;
            }

            case NVM_SLOT_VALID: {
                // Check if key matches an existing entry (update case)
                if ((kv_write_state.slot_buf.key_len == kv_write_state.key_len) &&
                    ((uint32_t)kv_write_state.slot_buf.key_hash == kv_write_state.key_hash) &&
                    (memcmp(kv_write_state.slot_buf.key, kv_write_state.key, kv_write_state.key_len) == 0)) {
                    // Key exists: update this slot
                    kv_write_state.target_slot = kv_write_state.current_slot;
                    *probe_status = NVM_KV_WRITE_STATUS_READY_TO_WRITE;
                    break;
                }
                /* Collision with another key: fall through to advance probe */
            }
            /* fallthrough */

            case NVM_SLOT_TOMBSTONE:
            case NVM_SLOT_WRITING:
            default: {
                // Remember first available tombstone slot
                if ((kv_write_state.slot_buf.state == NVM_SLOT_TOMBSTONE) &&
                    (kv_write_state.first_tombstone_slot == 0xFFFFFFFFU)) {
                    kv_write_state.first_tombstone_slot = kv_write_state.current_slot;
                }

                kv_write_state.probe_count++;
                if (kv_write_state.probe_count >= kv_state.num_slots) {
                    // Entire table searched
                    if (kv_write_state.first_tombstone_slot != 0xFFFFFFFFU) {
                        kv_write_state.target_slot = kv_write_state.first_tombstone_slot;
                        *probe_status = NVM_KV_WRITE_STATUS_READY_TO_WRITE;
                    } else {
                        *probe_status = NVM_KV_WRITE_STATUS_NO_SLOT_FOUND;
                    }
                } else {
                    kv_write_state.current_slot = (kv_write_state.current_slot + 1U) % kv_state.num_slots;
                    *probe_status = NVM_KV_WRITE_STATUS_IN_PROGRESS;
                }
                break;
            }
        }
    }

    return ret;
}

/**
 * @brief Non-blocking state machine function to insert/update a key-value pair.
 *
 * Derives the slot index internally based on the key value (hashing and probing).
 * Performs one probe/write step per invocation without blocking the system loop.
 *
 * @param[in]  key          Null-terminated key string (max NVM_MAX_KEY_SIZE bytes).
 * @param[in]  value        Pointer to value payload buffer (can be NULL if value_len is 0).
 * @param[in]  force_stop   Non-zero value to immediately abort any active write and reset to IDLE.
 * @param[out] write_status Pointer to receive the current write status:
 *                          - NVM_KV_WRITE_STATUS_IDLE: No write active
 *                          - NVM_KV_WRITE_STATUS_IN_PROGRESS: Searching/writing underway, continue calling
 *                          - NVM_KV_WRITE_STATUS_SUCCESS: Key-value pair committed successfully
 *                          - NVM_KV_WRITE_STATUS_FULL: Table is full, no slot available
 *                          - NVM_KV_WRITE_STATUS_ERROR: Invalid parameter or NVM I/O failure
 * @param[out] out_slot     Optional pointer to store the slot index where data was written.
 *
 * @return int32_t 0 on success/in-progress, negative error code on failure.
 */
int32_t nvm_kv_put(const char *key, uint32_t key_len, const void *value, uint8_t * iv, uint8_t *write_status) {
    int32_t ret = 0;
    uint16_t slot = 0;
    uint32_t fp = 0;
    uint8_t probe_status;

    do {
        /* Validate the parameters */
        if ((key == NULL) ||
            (key_len == 0u) ||
            (key_len > NVM_MAX_KEY_SIZE) ||
            (value == NULL) ||
            (write_status == NULL)) {
            ret = -1;
            break;
        }

        /* Validate the table state */
        if (kv_state.num_slots == 0u) {
            ret = -2;
            break;
        }

        // 3. State machine using switch-case block
        switch (kv_write_state.state) {
            case NVM_KV_WRITE_STATE_IDLE: {
                // Initialize new write request
                (void) memset(&kv_write_state, 0, sizeof(kv_write_state));
                (void) memcpy(kv_write_state.key, key, key_len);
                kv_write_state.key_len = (uint8_t)key_len;
                (void)memcpy(kv_write_state.value, value, NVM_VALUE_SIZE);
                /* Copy the IV if it is present as an argument */
                if (iv != NULL) (void)memcpy(kv_write_state.iv, iv, 16u);

                // Derive initial slot index internally from key
                resolve_key_hash(key, key_len, &slot, &fp);
                kv_write_state.key_hash = fp;
                kv_write_state.initial_slot = slot;
                kv_write_state.current_slot = slot;
                kv_write_state.target_slot = 0xFFFFFFFFU;
                kv_write_state.first_tombstone_slot = 0xFFFFFFFFU;
                kv_write_state.probe_count = 0u;
                kv_write_state.status = NVM_KV_WRITE_STATUS_IN_PROGRESS;
                kv_write_state.state = NVM_KV_WRITE_STATE_PROBING;
                break;
            }

            case NVM_KV_WRITE_STATE_PROBING: {
                ret = nvm_kv_write_probe_single_slot(&probe_status);
                if (ret != 0) break;

                if (probe_status == NVM_KV_WRITE_STATUS_READY_TO_WRITE) {
                    kv_write_state.state = NVM_KV_WRITE_STATE_CALC_CRC;
                    kv_write_state.status = NVM_KV_WRITE_STATUS_IN_PROGRESS;
                } else if (probe_status == NVM_KV_WRITE_STATUS_NO_SLOT_FOUND) {
                    kv_write_state.state = NVM_KV_WRITE_STATE_IDLE;
                    kv_write_state.status = NVM_KV_WRITE_STATUS_FULL;
                } 
                break;
            }

            case NVM_KV_WRITE_STATE_CALC_CRC: {
                ret = kv_write_calc_crc_step();
                if (ret == 0) {
                    kv_write_state.state = NVM_KV_WRITE_STATE_COMMIT_1;
                    kv_write_state.status = NVM_KV_WRITE_STATUS_IN_PROGRESS;
                }
                break;
            }

            case NVM_KV_WRITE_STATE_COMMIT_1: {
                ret = kv_write_commit_step_1();
                if (ret == 0) {
                    kv_write_state.state = NVM_KV_WRITE_STATE_COMMIT_2;
                    kv_write_state.status = NVM_KV_WRITE_STATUS_IN_PROGRESS;
                }
                break;
            }

            case NVM_KV_WRITE_STATE_COMMIT_2: {
                ret = kv_write_commit_step_2();
                if (ret == 0) {
                    kv_write_state.state = NVM_KV_WRITE_STATUS_IDLE;
                    kv_write_state.status = NVM_KV_WRITE_STATUS_SUCCESS;
                }
                break;
            }

            default: {
                ret = -1;
                break;
            }
        }
    } while(0);

    if (ret != 0) {
        kv_write_state.state = NVM_KV_WRITE_STATE_IDLE;
        kv_write_state.status = NVM_KV_WRITE_STATUS_ERROR;
    }
    if (write_status != NULL) {
        *write_status = kv_write_state.status;
    }

    return ret;
}

uint32_t nvm_kv_put_get_written_slot(void) {
    return kv_write_state.target_slot;
}

