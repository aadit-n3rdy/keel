#pragma once

#include "sstable/sparse_index.hpp"
#include "types.hpp"
#include <cstdint>

namespace keel {
    class SSTableWriter {
    private:
        int fd;
        uint8_t* pageBuf;
        off64_t lastPageOffset;
        bool lastOffsetWritten;
        off64_t offset;
        off64_t curPage;
        int recordsWritten;
        SparseIndex::Generator spgen;

        void flushPage();
    public:
        SSTableWriter(const char *dir, int id);
        void writeRecord(KVPair record);
        void finish();
        int getRecordsWritten();
        ~SSTableWriter();
    };
}