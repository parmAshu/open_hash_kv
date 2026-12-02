#include <stdio.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <assert.h>
#include "nvm_kv.h"

#define TEST_NUM_SLOTS 64U
#define MAX_TICKS      1000U

/* Mock NVM storage buffer for host testing */
static uint8_t mock_nvm_storage[TEST_NUM_SLOTS * sizeof(struct nvm_kv_slot)];
static uint32_t mock_read_count = 0;
static uint32_t mock_write_count = 0;

/* Strong implementation of NVM read driver for host testing (overrides weak stub) */
int32_t nvm_kv_read(uint32_t address, uint8_t *buff, uint32_t len) {
    if (buff == NULL) {
        return -1;
    }
    if ((address + len) > sizeof(mock_nvm_storage)) {
        return -1;
    }
    (void) memcpy(buff, &mock_nvm_storage[address], len);
    mock_read_count++;
    return 0;
}

/* Strong implementation of NVM write driver for host testing (overrides weak stub) */
int32_t nvm_kv_write(uint32_t address, const uint8_t *buff, uint32_t len) {
    if (buff == NULL) {
        return -1;
    }
    if ((address + len) > sizeof(mock_nvm_storage)) {
        return -1;
    }
    (void) memcpy(&mock_nvm_storage[address], buff, len);
    mock_write_count++;
    return 0;
}

/* Helper to execute a non-blocking put operation until terminal state */
static int32_t execute_put(const char *key, uint32_t key_len, const void *value, uint32_t *out_slot) {
    uint8_t write_status = NVM_KV_WRITE_STATUS_IDLE;
    uint32_t ticks = 0;
    int32_t ret = 0;

    nvm_kv_put_reset();

    while (ticks++ < MAX_TICKS) {
        ret = nvm_kv_put(key, key_len, value, NULL, &write_status);
        if (ret != 0) {
            return ret;
        }
        if (write_status == NVM_KV_WRITE_STATUS_SUCCESS) {
            if (out_slot != NULL) {
                *out_slot = nvm_kv_put_get_written_slot();
            }
            return 0;
        }
        if (write_status == NVM_KV_WRITE_STATUS_FULL) {
            return -2;
        }
        if (write_status == NVM_KV_WRITE_STATUS_ERROR) {
            return -1;
        }
    }
    return -3; // Timeout
}

/* Helper to execute a non-blocking search operation until terminal state */
static int32_t execute_search(const char *key, uint8_t key_len, uint32_t *out_slot, uint8_t **out_val) {
    uint8_t search_status = NVM_KV_SEARCH_STATUS_IDLE;
    uint32_t ticks = 0;
    int32_t ret = 0;

    nvm_kv_search_reset();

    while (ticks++ < MAX_TICKS) {
        ret = nvm_kv_search(key, key_len, &search_status);
        if (ret != 0) {
            return ret;
        }
        if (search_status == NVM_KV_SEARCH_STATUS_FOUND) {
            if (out_slot != NULL) {
                *out_slot = nvm_kv_search_get_found_slot();
            }
            if (out_val != NULL) {
                nvm_kv_search_get_found_value(out_val);
            }
            return 0;
        }
        if (search_status == NVM_KV_SEARCH_STATUS_NOT_FOUND) {
            return 1; // Key not found
        }
        if (search_status == NVM_KV_SEARCH_STATUS_ERROR) {
            return -1;
        }
    }
    return -3; // Timeout
}

static void test_initialization(void) {
    printf("[TEST] Testing nvm_kv_init...\n");

    // Invalid slot count
    assert(nvm_kv_init(0, 0) == -1);

    // Valid initialization
    (void) memset(mock_nvm_storage, 0, sizeof(mock_nvm_storage));
    assert(nvm_kv_init(0, TEST_NUM_SLOTS) == 0);
    assert(kv_state.num_slots == TEST_NUM_SLOTS);
    assert(kv_state.base_addr == 0);

    printf("  -> nvm_kv_init passed.\n");
}

static void test_put_and_search_basic(void) {
    printf("[TEST] Testing basic put and search...\n");
    (void) memset(mock_nvm_storage, 0, sizeof(mock_nvm_storage));
    assert(nvm_kv_init(0, TEST_NUM_SLOTS) == 0);

    const char *key = "config_baud";
    uint8_t klen = (uint8_t)strlen(key);
    uint8_t val[NVM_VALUE_SIZE];
    (void) memset(val, 0, sizeof(val));
    (void) strcpy((char *)val, "115200");

    uint32_t slot = 0xFFFFFFFFU;
    int32_t ret = execute_put(key, klen, val, &slot);
    assert(ret == 0);
    assert(slot < TEST_NUM_SLOTS);

    // Verify slot content in mock NVM
    struct nvm_kv_slot *slot_ptr = (struct nvm_kv_slot *)&mock_nvm_storage[slot * sizeof(struct nvm_kv_slot)];
    assert(slot_ptr->state == NVM_SLOT_VALID);
    assert(slot_ptr->key_len == klen);
    assert(memcmp(slot_ptr->key, key, klen) == 0);
    assert(strcmp((char *)slot_ptr->value, "115200") == 0);

    // Search for the key
    uint32_t found_slot = 0xFFFFFFFFU;
    uint8_t *found_val = NULL;
    ret = execute_search(key, klen, &found_slot, &found_val);
    assert(ret == 0);
    assert(found_slot == slot);
    assert(found_val != NULL);
    assert(strcmp((char *)found_val, "115200") == 0);

    printf("  -> Basic put and search passed (slot %u).\n", slot);
}

static void test_search_non_existent(void) {
    printf("[TEST] Testing search for non-existent key...\n");

    const char *bad_key = "non_existent_key";
    uint32_t found_slot = 0;
    uint8_t *found_val = NULL;

    int32_t ret = execute_search(bad_key, (uint8_t)strlen(bad_key), &found_slot, &found_val);
    assert(ret == 1); // 1 = NOT_FOUND

    printf("  -> Non-existent key returned NOT_FOUND as expected.\n");
}

static void test_key_update(void) {
    printf("[TEST] Testing key update (overwrite existing entry)...\n");

    const char *key = "config_baud";
    uint8_t klen = (uint8_t)strlen(key);
    uint8_t new_val[NVM_VALUE_SIZE];
    (void) memset(new_val, 0, sizeof(new_val));
    (void) strcpy((char *)new_val, "921600");

    uint32_t update_slot = 0xFFFFFFFFU;
    int32_t ret = execute_put(key, klen, new_val, &update_slot);
    assert(ret == 0);

    // Search and verify updated value
    uint32_t found_slot = 0;
    uint8_t *found_val = NULL;
    ret = execute_search(key, klen, &found_slot, &found_val);
    assert(ret == 0);
    assert(found_slot == update_slot);
    assert(found_val != NULL);
    assert(strcmp((char *)found_val, "921600") == 0);

    printf("  -> Key update successfully verified at slot %u.\n", update_slot);
}

static void test_multiple_keys_and_collision(void) {
    printf("[TEST] Testing multiple keys and collision probing...\n");

    char keys[10][NVM_MAX_KEY_SIZE];
    uint8_t vals[10][NVM_VALUE_SIZE];
    uint32_t slots[10];

    for (int i = 0; i < 10; i++) {
        (void) snprintf(keys[i], sizeof(keys[i]), "sensor_ch_%d", i);
        (void) memset(vals[i], 0, sizeof(vals[i]));
        (void) snprintf((char *)vals[i], sizeof(vals[i]), "reading_val_%04d", i * 100);

        int32_t ret = execute_put(keys[i], (uint32_t)strlen(keys[i]), vals[i], &slots[i]);
        assert(ret == 0);
    }

    // Verify all 10 keys can be located accurately
    for (int i = 0; i < 10; i++) {
        uint32_t found_slot = 0xFFFFFFFFU;
        uint8_t *found_val = NULL;
        int32_t ret = execute_search(keys[i], (uint8_t)strlen(keys[i]), &found_slot, &found_val);
        assert(ret == 0);
        assert(found_slot == slots[i]);
        assert(found_val != NULL);
        assert(memcmp(found_val, vals[i], strlen((char *)vals[i])) == 0);
    }

    printf("  -> 10 distinct entries placed and retrieved successfully.\n");
}

static void test_delete_and_tombstone(void) {
    printf("[TEST] Testing slot deletion and tombstone probe chain preservation...\n");

    const char *key_del = "sensor_ch_0";
    uint32_t slot_to_delete = 0;
    uint8_t *val = NULL;

    // Locate the slot
    assert(execute_search(key_del, (uint8_t)strlen(key_del), &slot_to_delete, &val) == 0);

    // Delete the slot
    int32_t del_ret = nvm_kv_delete_slot(slot_to_delete);
    assert(del_ret == 0);

    // Verify raw slot state is now TOMBSTONE
    struct nvm_kv_slot *raw_slot = (struct nvm_kv_slot *)&mock_nvm_storage[slot_to_delete * sizeof(struct nvm_kv_slot)];
    assert(raw_slot->state == NVM_SLOT_TOMBSTONE);

    // Deleted key should now report NOT_FOUND
    assert(execute_search(key_del, (uint8_t)strlen(key_del), &slot_to_delete, &val) == 1);

    // Other keys in probe sequence must still be reachable
    for (int i = 1; i < 10; i++) {
        char key[NVM_MAX_KEY_SIZE];
        (void) snprintf(key, sizeof(key), "sensor_ch_%d", i);
        uint32_t found_slot = 0;
        int32_t ret = execute_search(key, (uint8_t)strlen(key), &found_slot, &val);
        assert(ret == 0);
    }

    // Re-inserting a key can reclaim the tombstone slot
    const char *reclaim_key = "reclaimed_ch_0";
    uint8_t reclaim_val[NVM_VALUE_SIZE];
    (void) memset(reclaim_val, 0, sizeof(reclaim_val));
    (void) strcpy((char *)reclaim_val, "reclaimed_payload");
    uint32_t new_slot = 0;

    int32_t put_ret = execute_put(reclaim_key, (uint32_t)strlen(reclaim_key), reclaim_val, &new_slot);
    assert(put_ret == 0);

    assert(execute_search(reclaim_key, (uint8_t)strlen(reclaim_key), &new_slot, &val) == 0);
    assert(strcmp((char *)val, "reclaimed_payload") == 0);

    // Idempotent delete checks
    assert(nvm_kv_delete_slot(slot_to_delete) == 0); // Already tombstoned or reclaimed
    assert(nvm_kv_delete_slot(TEST_NUM_SLOTS + 10) == -1); // Out of bounds

    printf("  -> Slot deletion, tombstone chains, and slot reuse passed.\n");
}

static void test_table_full(void) {
    printf("[TEST] Testing table full condition...\n");
    (void) memset(mock_nvm_storage, 0, sizeof(mock_nvm_storage));
    uint32_t small_table_size = 4U;
    assert(nvm_kv_init(0, small_table_size) == 0);

    char key[NVM_MAX_KEY_SIZE];
    uint8_t dummy_val[NVM_VALUE_SIZE] = {0};
    uint32_t slot = 0;

    // Fill all 4 slots
    for (uint32_t i = 0; i < small_table_size; i++) {
        (void) snprintf(key, sizeof(key), "fill_key_%u", i);
        assert(execute_put(key, (uint32_t)strlen(key), dummy_val, &slot) == 0);
    }

    // 5th insertion must fail with table full (-2)
    (void) snprintf(key, sizeof(key), "fill_key_overflow");
    int32_t ret = execute_put(key, (uint32_t)strlen(key), dummy_val, &slot);
    assert(ret == -2);

    printf("  -> Table full condition correctly detected.\n");
}

static void test_utils(void) {
    printf("[TEST] Testing hash32, crc32_update, and resolve_key_hash...\n");

    const char *sample = "antigravity_test_key";
    uint32_t h1 = hash32(sample, strlen(sample));
    uint32_t h2 = hash32(sample, strlen(sample));
    assert(h1 == h2);
    assert(h1 != 0);

    uint32_t crc1 = 0xFFFFFFFFU;
    crc1 = crc32_update(crc1, sample, strlen(sample));
    assert(crc1 != 0xFFFFFFFFU);

    uint16_t slot = 0;
    uint32_t fp = 0;
    assert(nvm_kv_init(0, 100) == 0);
    resolve_key_hash(sample, strlen(sample), &slot, &fp);
    assert(slot < 100);
    assert(fp == h1);

    printf("  -> Utilities verified.\n");
}

int main(void) {
    printf("====================================================\n");
    printf("      open_hash_kv Library Unit Test Suite          \n");
    printf("====================================================\n");

    test_initialization();
    test_put_and_search_basic();
    test_search_non_existent();
    test_key_update();
    test_multiple_keys_and_collision();
    test_delete_and_tombstone();
    test_table_full();
    test_utils();

    printf("====================================================\n");
    printf("  [SUCCESS] All open_hash_kv tests passed cleanly!  \n");
    printf("  NVM Read operations:  %u\n", mock_read_count);
    printf("  NVM Write operations: %u\n", mock_write_count);
    printf("====================================================\n");

    return 0;
}
