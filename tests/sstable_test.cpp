
#include "catch2/catch_test_macros.hpp"
#include "cursor.hpp"
#include "memtable/skip_list.hpp"
#include "sstable/sstable.hpp"
#include "types.hpp"
#include <algorithm>
#include <filesystem>
#include <map>
#include <random>
#include <span>

void genRandomSkipList(keel::SkipList *skipList, std::map<std::vector<uint8_t>, std::vector<uint8_t>> *sor, std::vector<std::vector<uint8_t>>* keys, size_t n_elements) {
    std::independent_bits_engine<std::mt19937, CHAR_BIT, uint8_t> engine;
    for (size_t i = 0; i < n_elements; i++) {
        size_t keyLen = engine() % 20 + 10;
        uint8_t *keyBuf = new uint8_t[keyLen];
        keel::Key key(keyBuf, keyLen);
        size_t valLen = engine() % 20 + 10;
        uint8_t *valBuf = new uint8_t[valLen];
        keel::Value value(false, std::span<uint8_t>(valBuf, valLen));

        for (size_t j = 0; j < keyLen; j++) {
            keyBuf[j] = engine();
        }
        for (size_t j = 0; j < valLen; j++) {
            valBuf[j] = engine();
        }

        skipList->set(key, value);
        sor->insert_or_assign(std::vector<uint8_t>(key.begin(), key.end()), 
            std::vector<uint8_t>(value.value.begin(), value.value.end()));
        key.free();
        value.free();
    }

    if (keys != nullptr) {
        for (auto it = sor->begin(); it != sor->end(); it++) {
            keys->push_back(it->first);
        }
    }
}

TEST_CASE("sstable single entry serialize and deserialize test") {
    keel::SkipList skipList;
    std::vector<uint8_t> key({0x01, 0x02, 0x03});
    std::vector<uint8_t> value({0x0a, 0x0b});

    std::filesystem::remove("./sstable_1.keelsst");
    std::filesystem::remove("./sstable_1.keelspindex");

    skipList.set(key, keel::Value(false, value));
    
    keel::SSTable::generate(&skipList, ".", 1);

    keel::SSTable sst(".", 1);
    
    std::optional<keel::Value> result = sst.getOne(key);
    REQUIRE(result.has_value());
    keel::Value val = result.value_or(keel::Value(false, std::span<const uint8_t>()));
    REQUIRE((!val.deleted));
    REQUIRE(std::equal(val.value.begin(), val.value.end(), value.begin(), value.end()));
    val.free();

    std::filesystem::remove("./sstable_1.keelsst");
    std::filesystem::remove("./sstable_1.keelspindex");
}

TEST_CASE("sstable getOne test") {
    keel::SkipList skipList;
    std::map<std::vector<uint8_t>, std::vector<uint8_t>> sor;
    const int N_ELEMENTS = 10240;

    std::filesystem::remove("./sstable_123.keelsst");
    std::filesystem::remove("./sstable_123.keelspindex");

    genRandomSkipList(&skipList, &sor, nullptr, N_ELEMENTS);

    printf("INFO: generated skip list of %d elements\n", N_ELEMENTS);

    int32_t records_written = keel::SSTable::generate( &skipList, "./", 123);
    REQUIRE(records_written == N_ELEMENTS);

    printf("INFO: Wrote SSTable and Sparse Index files\n");

    keel::SSTable sstable("./", 123);

    printf("INFO: Instantiated SSTable\n");

    int idx = 0;

    for (auto it = sor.begin(); it != sor.end(); it++) {
        keel::Key key(it->first);
        keel::Value value(false, it->second);
        printf("Searching for key %d of %d\n", idx, N_ELEMENTS);
        printf("Current key: ");
        for (size_t i = 0; i < key.size(); i++) {
            printf("%02X ", key.data()[i]);
        }
        printf("\n");
        std::optional<keel::Value> retValue = sstable.getOne(key);
        printf("Found key %d of %lu\n", idx, sor.size());
        printf("Expected value is of size %lu\n", it->second.size());
        REQUIRE(retValue.has_value());
        keel::Value readValue = retValue.value_or(keel::Value(true, std::span<const uint8_t>()));
        REQUIRE(std::equal(readValue.value.begin(), readValue.value.end(), value.value.begin(), value.value.end()));
        readValue.free();
        idx++;
    }

    printf("INFO: all keys matched against SOR\n");
    std::filesystem::remove("./sstable_123.keelsst");
    std::filesystem::remove("./sstable_123.keelspindex");
}

TEST_CASE("sstable getRange test") {
    keel::SkipList skipList;
    std::map<std::vector<uint8_t>, std::vector<uint8_t>> sor;
    const int N_ELEMENTS = 1000;
    const int RANGE_TEST_ITERATIONS = 1000;
    std::vector<std::vector<uint8_t>> keys;

    std::filesystem::remove("./sstable_1234.keelsst");
    std::filesystem::remove("./sstable_1234.keelspindex");

    genRandomSkipList(&skipList, &sor, &keys, N_ELEMENTS);

    printf("INFO: generated skip list of %d elements\n", N_ELEMENTS);

    int32_t records_written = keel::SSTable::generate( &skipList, "./", 1234);
    REQUIRE(records_written == N_ELEMENTS);

    printf("INFO: Wrote SSTable and Sparse Index files\n");

    keel::SSTable sstable("./", 1234);

    printf("INFO: Instantiated SSTable\n");

    for (int i = 0; i < RANGE_TEST_ITERATIONS; i++) {
        uint64_t lo = uint64_t(rand() % N_ELEMENTS);
        uint64_t hi = uint64_t(rand() % N_ELEMENTS);
        if (keel::compare_keys(keys[uint64_t(lo)], keys[uint64_t(hi)]) > 0) {
            uint64_t tmp = lo;
            lo = hi;
            hi = tmp;
        }
        auto sorCur = sor.lower_bound(keys[lo]);
        auto sorEnd = sor.upper_bound(keys[hi]);

        keel::SSTable::SSTCursor* cursor = sstable.getRange(keys[lo], keys[hi]).value_or(nullptr);
        REQUIRE(cursor != nullptr);
        while (sorCur != sorEnd) {
            std::optional<keel::KVPair> result = cursor->getNext();
            REQUIRE(result.has_value());
            keel::KVPair kvpair = result.value();
            keel::Key key = kvpair.getKey();
            keel::Value val = kvpair.getValue();

            REQUIRE(keel::compare_keys(key, sorCur->first) == 0);
            REQUIRE((!val.deleted));

            std::span refValData(sorCur->second.data(), sorCur->second.size());
            REQUIRE(keel::compare_keys(val.value, refValData) == 0);

            printf("TEST: cmp done\n");

            key.free();
            val.free();

            sorCur++;
        }

        printf("TEST: QUERY %d validated\n", int(i));

        delete cursor;
    }
    std::filesystem::remove("./sstable_1234.keelsst");
    std::filesystem::remove("./sstable_1234.keelspindex");
}