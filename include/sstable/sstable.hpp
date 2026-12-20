#pragma once

#include "sparse_index.hpp"

#include "cursor.hpp"
#include "memtable/memtable.hpp"
#include "types.hpp"

namespace keel {

    class SSTable {
    private:
        int fd;
        uint64_t findClosestOffset(keel::Key key);
    public:
        SSTable(const char* dir, int id);
        std::optional<Value> searchKey(Key key, off_t start_offset, size_t max_keys); // NOLINT
        static std::string get_fname(const char*dir, int id, bool should_exist);
        static int32_t generate(Memtable *memtable, const char* dir, int id);

        SparseIndex index;

        class SSTCursor: public Cursor<keel::KVPair> {
        private:
            uint64_t offset = 0;
            keel::Key upper_bound = keel::Key();
            size_t max_keys = 0;
            uint64_t keys_read = 0;
            int fd = 0;
            bool done = false;
        public:
            inline SSTCursor(int p_fd, uint64_t startOffset, size_t max_keys_p) : offset(startOffset), max_keys(max_keys_p), fd(p_fd)  {}
            inline SSTCursor(int p_fd, uint64_t startOffset, keel::Key upper_bound_key) : offset(startOffset), upper_bound(upper_bound_key), fd(p_fd) {}
            inline SSTCursor(int p_fd): fd(p_fd) {}
            std::optional<const keel::KVPair> getNext() override;
            ~SSTCursor();
        };

        keel::Key getFirstKey(); // returns the first key in the table, heap allocated with new[]. does not hold a lock on the table.
        std::optional<Value> getOne(keel::Key key);
        std::optional<SSTCursor*> getRange(keel::Key low, keel::Key high);
        SSTCursor* getAll();

        std::optional<std::pair<uint64_t, KVPair>> linearSearchKey(Key key, off64_t start_offset, size_t max_keys, bool exact);

        static bool readAtOffset(int fd, uint8_t* buf, uint64_t n_bytes, uint64_t offset);

        std::optional<off64_t> searchKeyChunkOffset(keel::Key key, bool allowHigher); //binary search the sparse index and then linear search, to find the offset for given key.
        std::optional<off64_t> searchKeyChunkOffset(keel::Key key); //binary search the sparse index and then linear search, to find the offset for given key.

    };
}