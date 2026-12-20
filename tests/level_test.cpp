#include "catch2/catch_test_macros.hpp"
#include "cursor.hpp"
#include "memtable/skip_list.hpp"
#include "sstable/level.hpp"
#include "sstable/sstable.hpp"
#include "types.hpp"
#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <map>
#include <random>
#include <span>
#include <string>
#include <sys/types.h>
#include <random>

void genRandomSkipLists(keel::SkipList *skipLists, size_t n_skipLists, std::map<std::vector<uint8_t>, std::vector<uint8_t>> *sor, std::vector<std::vector<uint8_t>>* keys, size_t n_elements) {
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

        size_t bucket = size_t(floorf(float(n_skipLists) * float(keyBuf[0])/256.0f));

        skipLists[bucket].set(key, value);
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

TEST_CASE("level getOne") {
    size_t n_skiplists = 5;
    size_t N_ELEMENTS = 1024;
    std::vector<keel::SkipList> skipLists(n_skiplists);
    std::map<std::vector<uint8_t>, std::vector<uint8_t>> sor;

    genRandomSkipLists(skipLists.data(), n_skiplists, &sor, nullptr, N_ELEMENTS);

    std::vector<int> sst_ids(n_skiplists);
    for (size_t i = 0; i < n_skiplists; i++) {
        std::string sst_fname = "./sstable_" + std::to_string(69+i) + ".keelsst";
        std::string spind_fname = "./sstable_" + std::to_string(69+i) + ".keelspindex";
        std::filesystem::remove(sst_fname);
        std::filesystem::remove(spind_fname);
        keel::SSTable::generate(&skipLists[i], "./", int(69+i));
        sst_ids[i] = int(69+i);
    }


    keel::Level *level = new keel::Level("./", sst_ids);

    printf("[INFO] Instantiated all SSTables\n");

    for (auto it = sor.begin(); it != sor.end(); it++) {
        keel::Key key(it->first);
        keel::Value value(false, it->second);
        std::optional<keel::Value> result  = level->getOne(key);
        REQUIRE(result.has_value());
        keel::Value readValue = result.value_or(keel::Value(true, std::span<uint8_t>()));
        REQUIRE((!readValue.deleted));
        REQUIRE(keel::compare_keys(readValue.value, value.value) == 0);

        readValue.free();
    }

    delete level;
    for (size_t i = 0; i < n_skiplists; i++) {
        std::string sst_fname = "./sstable_" + std::to_string(69+i) + ".keelsst";
        std::string spind_fname = "./sstable_" + std::to_string(69+i) + ".keelspindex";
        std::filesystem::remove(sst_fname);
        std::filesystem::remove(spind_fname);
    }
}

TEST_CASE("level getRange") {
    size_t n_skiplists = 5;
    int N_ELEMENTS = 1024;
    size_t range_test_iterations = 1000;
    std::vector<keel::SkipList> skipLists((size_t(n_skiplists)));
    std::vector<std::vector<uint8_t>> keys;
    std::map<std::vector<uint8_t>, std::vector<uint8_t>> sor;

    genRandomSkipLists(skipLists.data(), size_t(n_skiplists), &sor, &keys, size_t(N_ELEMENTS));

    std::vector<int> sst_ids((size_t(n_skiplists)));
    for (size_t i = 0; i < size_t(n_skiplists); i++) {
        std::string sst_fname = "./sstable_" + std::to_string(69+i) + ".keelsst";
        std::string spind_fname = "./sstable_" + std::to_string(69+i) + ".keelspindex";
        std::filesystem::remove(sst_fname);
        std::filesystem::remove(spind_fname);
        keel::SSTable::generate(&skipLists[i], "./", int(69+i));
        sst_ids[i] = int(69+i);
    }


    keel::Level *level = new keel::Level("./", sst_ids);

    printf("[INFO] Instantiated all SSTables\n");

    for (size_t i = 0; i < range_test_iterations; i++) {
        uint64_t lo = uint64_t(rand() % N_ELEMENTS);
        uint64_t hi = uint64_t(rand() % N_ELEMENTS);
        if (keel::compare_keys(keys[uint64_t(lo)], keys[uint64_t(hi)]) > 0) {
            uint64_t tmp = lo;
            lo = hi;
            hi = tmp;
        }
        auto sorCur = sor.lower_bound(keys[lo]);
        auto sorEnd = sor.upper_bound(keys[hi]);

        keel::Cursor<keel::KVPair>* cursor = level->getRange(keys[lo], keys[hi]).value_or(nullptr);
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

    delete level;
    for (size_t i = 0; i < n_skiplists; i++) {
        std::string sst_fname = "./sstable_" + std::to_string(69+i) + ".keelsst";
        std::string spind_fname = "./sstable_" + std::to_string(69+i) + ".keelspindex";
        std::filesystem::remove(sst_fname);
        std::filesystem::remove(spind_fname);
    }
}

