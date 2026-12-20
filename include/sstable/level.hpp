#pragma once

#include "cursor.hpp"
#include "sstable/sstable.hpp"
#include "types.hpp"

namespace keel {
    class Level {
        // represents a single level of disjoint SSTables
    private:
        std::vector<SSTable*> sstables;
        std::vector<keel::Key> boundaryKeys; // stored on heap, owned by the level, smallest key on each SSTable
        size_t binarySearchBoundaries(keel::Key tgt); // uses binary search to identify SSTable which contains tgt key
    public:
        Level(const char* dir, const std::span<int>& sstableIDs);
        ~Level();

        std::optional<Value> getOne(keel::Key key);
        std::optional<keel::Cursor<KVPair>*> getRange(keel::Key lo, keel::Key hi);
    };
}