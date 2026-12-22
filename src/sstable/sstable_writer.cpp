#include "sstable/sstable_writer.hpp"
#include "constants.hpp"
#include "sstable/sstable.hpp"
#include "types.hpp"
#include "util.hpp"
#include <cassert>
#include <fcntl.h>
#include <cstring>
#include <stdexcept>
#include <sys/types.h>
#include <unistd.h>

namespace keel {
    SSTableWriter::SSTableWriter(const char *dir, int id) : pageBuf(nullptr), lastPageOffset(0), offset(0), curPage(0), recordsWritten(0), spgen(dir, id) {
        std::string fname = SSTable::get_fname(dir, id, false);
        fd = open64(fname.c_str(), O_WRONLY | O_CREAT | O_DIRECT, 0644);
        pageBuf = new uint8_t[SSTABLE_PAGE_SIZE];
    }

    void SSTableWriter::flushPage() {
        assert(offset <= off64_t(SSTABLE_PAGE_SIZE));
        if (offset <= off64_t(SSTABLE_PAGE_SIZE - 4)) {
            memcpy(pageBuf + offset, "\0\0\0\0", 4);
        }
        off64_t fileOffset = curPage * off64_t(SSTABLE_PAGE_SIZE);
        long err = pwrite64(fd, pageBuf, SSTABLE_PAGE_SIZE, fileOffset);
        if (err != SSTABLE_PAGE_SIZE) {
            printf("ERROR: SSTableWriter flushPage failed with code %ld\n", err);
            throw_errno();
        }
        printf("[INFO] Flushed page %lu from offset %lu to file offset %lu on SSTableWriter\n", curPage, offset, fileOffset);

        curPage++;
        offset = 0;
    }

    std::pair<off64_t, off64_t> calcOffsets(off64_t base, size_t keySize, size_t valSize) {
        assert(base % 4 == 0);
        off64_t valOffset = base + 4 + off64_t(keySize);
        if (valOffset % 4 != 0) {
            valOffset += 4 - (valOffset % 4);
        }
        off64_t nextOffset = valOffset + 4 + off64_t(valSize);
        if (nextOffset % 4 != 0) {
            nextOffset += 4 - (nextOffset % 4);
        }
        assert(valOffset % 4 == 0);
        assert(nextOffset % 4 == 0);
        return std::pair(valOffset, nextOffset);
    }

    void SSTableWriter::writeRecord(KVPair record) {
        if (offset >= off64_t(SSTABLE_PAGE_SIZE)) {
            printf("ERROR: unexpected value for offset\n");
        }
        assert(offset < off64_t(SSTABLE_PAGE_SIZE));
        assert(offset % 4 == 0);
        if (fd < 0) {
            throw std::runtime_error("SSTableWriter had negative FD");
        }
        off64_t keyOffset, valOffset;
        size_t keySize = record.getKey().size();
        size_t valSize = record.getValue().deleted ? 0 : record.getValue().value.size();
        std::pair<off64_t, off64_t> offsets = calcOffsets(offset, keySize, valSize);
        assert(offsets.first >= offset + 4 + off64_t(keySize));
        assert(offsets.second >= offsets.first + 4 + off64_t(valSize));
        const off64_t SSTABLE_PAGE_SIZE_OFF64 = off64_t(SSTABLE_PAGE_SIZE);
        if (offsets.second > SSTABLE_PAGE_SIZE_OFF64) {
            printf("Rolling over at offset %lu\n", offset);
            flushPage();
            offsets = calcOffsets(offset, keySize, valSize);
        }
        keyOffset = offset;
        valOffset = offsets.first;
        uint32_t sizeBuf;

        sizeBuf = uint32_t(keySize);
        memcpy(pageBuf + keyOffset, &sizeBuf, 4);
        memcpy(pageBuf + keyOffset + 4, record.getKey().data(), keySize);

        sizeBuf = uint32_t(valSize);
        memcpy(pageBuf + valOffset, &sizeBuf, 4);
        if (sizeBuf > 0) {
            memcpy(pageBuf + valOffset + 4, record.getValue().value.data(), valSize);
        }

        if (uint64_t(recordsWritten) % SSTABLE_SPINDEX_CHUNK_SIZE == 0) {
            spgen.append_offset(uint64_t(curPage) * SSTABLE_PAGE_SIZE + uint64_t(keyOffset));
            lastOffsetWritten = true;
        } else {
            lastOffsetWritten = false;
        }

        lastPageOffset = curPage * SSTABLE_PAGE_SIZE_OFF64 + offset;
        offset = offsets.second;
        assert(offset <= SSTABLE_PAGE_SIZE_OFF64);
        if (offset == SSTABLE_PAGE_SIZE_OFF64) {
            flushPage();
        }
        recordsWritten++;
    }

    void SSTableWriter::finish() {
        if (!lastOffsetWritten) {
            spgen.append_offset(uint64_t(lastPageOffset));
        }
        flushPage();
        close(fd);
        fd = -1;
        delete[] pageBuf;
        spgen.close();
    }

    SSTableWriter::~SSTableWriter() {
        if (fd >= 0) {
            finish();
        }
    }

    int SSTableWriter::getRecordsWritten() {
        return recordsWritten;
    }
}