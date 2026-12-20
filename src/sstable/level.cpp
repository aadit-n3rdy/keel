#include "sstable/level.hpp"
#include "cursor.hpp"
#include "sstable/sstable.hpp"
#include "types.hpp"
#include <cassert>
#include <queue>

namespace keel {
    class LevelCursor : public keel::Cursor<KVPair> {
    private:
        std::queue<keel::Cursor<KVPair>*> sstCursors;
        keel::Cursor<KVPair>* cur;
        inline void nextCursor() {
            if (cur != nullptr) {
                delete cur;
            }
            if (sstCursors.empty()) {
                cur = nullptr;
            } else {
                cur = sstCursors.front();
                sstCursors.pop();
            }
        }
    public:
        LevelCursor(std::vector<SSTable*> sstables, size_t loIndex, size_t hiIndex, keel::Key lo, keel::Key hi) {
            assert(loIndex < sstables.size() && hiIndex < sstables.size());
            assert(loIndex <= hiIndex);

            for (size_t i = loIndex; i <= hiIndex; i++) {
                std::optional<keel::Cursor<KVPair>*> cursor = sstables[i]->getRange(lo, hi);
                if (cursor.has_value()) {
                    sstCursors.push(cursor.value());
                }
            }
            
            cur = nullptr;
            nextCursor();
        }

        std::optional<const KVPair> getNext() {
            while (cur != nullptr) {
                std::optional<const KVPair> nextItem = cur->getNext();
                if (nextItem.has_value()) {
                    return nextItem;
                } else {
                    nextCursor();
                }
            }
            return std::optional<const KVPair>();
        }

        ~LevelCursor() {
            if (cur != nullptr) {
                delete cur;
            }
            while (!sstCursors.empty()) {
                Cursor<KVPair>* front = sstCursors.front();
                sstCursors.pop();
                delete front;
            }
        }
    };



    Level::Level(const char* dir, const std::span<int>& sstableIDs) {
        sstables.reserve(sstableIDs.size());
        for (auto it = sstableIDs.begin(); it != sstableIDs.end(); it++) {
            SSTable* curTable = new SSTable(dir, *it);
            sstables.push_back(curTable);
            Key startKey = curTable->getFirstKey();
            boundaryKeys.push_back(startKey);
        }
    }

    Level::~Level() {
        for (auto it = sstables.begin(); it != sstables.end(); it++) {
            delete *it;
        }
        for (auto it = boundaryKeys.begin(); it != boundaryKeys.end(); it++) {
            it->free();
        }
    }

    size_t Level::binarySearchBoundaries(Key tgt) {
        if (compare_keys(tgt, boundaryKeys[0]) < 0) {
            return boundaryKeys.size();
        }
        size_t lo = 0;
        size_t hi = boundaryKeys.size() - 1;
        while (hi > lo) {
            size_t mid = (lo + hi) / 2;
            int cmp_result = compare_keys(tgt, boundaryKeys[mid]);
            if (cmp_result < 0) {
                hi = mid - 1;
                continue;
            } else if (cmp_result == 0) {
                lo = mid;
                break;
            } else {
                // cmp_result > 0
                if (lo == mid) {
                    if (compare_keys(tgt, boundaryKeys[mid+1]) < 0) {
                        lo = mid;
                    } else {
                        lo = mid+1;
                    }
                    break;
                }
                lo = mid;
            }
        }
        return lo;
    }

    std::optional<Value> Level::getOne(Key key) {
        size_t binIndex = binarySearchBoundaries(key);
        if (binIndex > sstables.size()) {
            return std::optional<Value>();
        }
        return sstables[binIndex]->getOne(key);
    }

    std::optional<keel::Cursor<KVPair>*> Level::getRange(keel::Key lo, keel::Key hi) {
        size_t loIndex = binarySearchBoundaries(lo);
        size_t hiIndex = binarySearchBoundaries(hi);
        if (loIndex >= sstables.size() || hiIndex >= sstables.size()) {
            return std::optional<keel::Cursor<KVPair>*>();
        } else {
            return new LevelCursor(sstables, loIndex, hiIndex, lo, hi);
        }
    }
}