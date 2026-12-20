#include "sstable/sstable.hpp"

#include "constants.hpp"
#include "cursor.hpp"
#include "sstable/sparse_index.hpp"
#include "types.hpp"
#include "util.hpp"

#include <cassert>
#include <cstdint>
#include <cstring>
#include <cstdio>
#include <exception>
#include <fcntl.h>
#include <filesystem>
#include <optional>
#include <stdexcept>
#include <sys/types.h>
#include <unistd.h>

namespace keel {
std::string SSTable::get_fname(const char *dir, int id, bool should_exist) {
    if (!std::filesystem::is_directory(dir)) {
        throw std::runtime_error("dir must be an actual directory");
    }
    std::string fname = dir;
    fname.append("/sstable_");
    fname.append(std::to_string(id));
    fname.append(".keelsst");
    verify_fname_exists(fname, should_exist);
    return fname;
}

SSTable::SSTable(const char *dir, int id) : fd(0), index(dir, id) {
    std::string fname = get_fname(dir, id, true);
    fd = open64(fname.c_str(), O_RDONLY);
    if (fd < 0) {
        throw_errno();
    }
}

bool SSTable::readAtOffset(int fd, uint8_t *buf, uint64_t n_bytes,
                           uint64_t offset) {
    // Wrapper over pread64, returns true iff EOF
    ssize_t ret = pread64(fd, buf, n_bytes, static_cast<off64_t>(offset));
    if (ret == 0) {
        return true;
    } else if (ret < 0) {
        throw_errno();
        // unreachable, since throw_errno throws
        return false;
    } else {
        return false;
    }
}

uint64_t align(uint64_t x, uint64_t boundary) {
    return x + (boundary - (x % boundary));
}

uint32_t align(uint32_t x, uint32_t boundary) {
    return x + (boundary - (x % boundary));
}

std::optional<std::pair<uint64_t, KVPair>> SSTable::linearSearchKey(Key key, off64_t start_offset,
                                              size_t max_keys, bool exact) { // NOLINT
    // if !exact, returns the first key >= 'key'
    // else returns only exact match
    uint64_t offset = static_cast<uint64_t>(start_offset);
    uint64_t keyOffset = offset;
    bool eof = false;
    std::vector<uint8_t> keyBuf;
    uint8_t *valBuf = NULL;
    std::optional<std::pair<uint64_t, KVPair>> result;
    int attempts = 0;
    bool done = false;
    size_t keys;
    for (keys = 0; !done && keys < max_keys; keys++, attempts++) {
        keyOffset = offset;
        uint32_t keyLen = 0;
        eof = readAtOffset(fd, reinterpret_cast<uint8_t *>(&keyLen), 4, offset);
        offset += 4;
        if (eof) {
            done = true;
            break;
        }
        if (keyLen == 0) {
            offset -= 4;
            offset = (offset & SSTABLE_PAGE_BITS) + SSTABLE_PAGE_SIZE;
            eof = readAtOffset(fd, reinterpret_cast<uint8_t *>(&keyLen), 4,
                               offset);
            offset += 4;
            if (eof) {
                done = true;
                break;
            }
        }
        keyBuf.resize(keyLen);
        eof = readAtOffset(fd, keyBuf.data(), keyLen, offset);
        offset += keyLen;
        if (eof) {
            throw std::runtime_error(
                "unexpected EOF while trying to read key value");
        }
        offset = align(offset, 4);

        Key read_key(keyBuf.data(), keyLen);
        int cmp_result = compare_keys(read_key, key);
        uint32_t valLen = 0;
        eof = readAtOffset(fd, reinterpret_cast<uint8_t *>(&valLen), 4, offset);
        offset += 4;
        if (eof) {
            printf("ERROR: unexpected EOF while trying to valLen at "
                   "offset %lu\n",
                   offset - 4);
            throw std::runtime_error(
                "unexpected EOF while attempting to read value length");
        }
        if (valLen == 0) {
        }
        if (cmp_result == 0 || (cmp_result > 0 && !exact)) {
            done = true;
            if (valLen == 0) {
                uint8_t* resultBuf = new uint8_t[read_key.size()]();
                memcpy(resultBuf, read_key.data(), read_key.size());
                result = std::pair<uint64_t, KVPair>(keyOffset, KVPair(std::span<uint8_t>(resultBuf, read_key.size()), Value(true, std::span<uint8_t>())));
            } else {
                valBuf = new uint8_t[valLen];
                eof = readAtOffset(fd, valBuf, valLen, offset);
                offset += valLen;
                if (eof) {
                    printf("ERROR: unexpected EOF while trying to "
                           "value of "
                           "size %u "
                           "at offset %lu\n",
                           valLen, offset - valLen);
                } else {
                    uint8_t* resultBuf = new uint8_t[read_key.size()]();
                    memcpy(resultBuf, read_key.data(), read_key.size());
                    result = std::pair<uint64_t, KVPair>(keyOffset, KVPair(std::span<uint8_t>(resultBuf, read_key.size()), Value(false, std::span<uint8_t>(valBuf, valLen))));
                }
            }
        } else if (cmp_result > 0) {
            done = true;
        } else {
            offset += valLen;
            offset = align(offset, 4);
        }
    }
    if (keys == max_keys && !result.has_value()) {
        printf("WARN: exceeded max keys search limit in linear search\n");
    }
    return result;
}

int32_t SSTable::generate(Memtable *memtable, const char *dir, int id) {
    // TODO: error handling
    std::string fname = get_fname(dir, id, false);
    int records_written = 0;
    Cursor<const KVPair> *cursor = memtable->getAll();

    int fd = open64(fname.c_str(), O_CREAT | O_WRONLY | O_DIRECT, 0644);

    uint8_t *pageBuf = new uint8_t[SSTABLE_PAGE_SIZE];

    uint64_t page_offset = 0;
    uint64_t offset = 0;
    bool wrote_last_offset = false;
    uint64_t offnum = 0;
    uint64_t file_offset = page_offset + offset;

    SparseIndex::Generator spgen(dir, id);

    ssize_t retval;

    while (const std::optional<const KVPair> result = cursor->getNext()) {
        try {
            file_offset = page_offset + offset;
            wrote_last_offset = false;
            const KVPair &kvpair = result.value();
            Key key = kvpair.getKey();
            Value value = kvpair.getValue();
            uint64_t key_size = 4 + key.size();
            key_size = align(key_size, 4);
            uint64_t value_size = 4 + (value.deleted ? 0 : value.value.size());
            value_size = align(value_size, 4);

            uint64_t next_offset = (offset + key_size + value_size);

            if (next_offset >= SSTABLE_PAGE_SIZE) {
                // skip bytes iff at page boundary and not contiguous
                memcpy(pageBuf + offset, "\0\0\0\0", 4);

                retval = pwrite64(fd, pageBuf, SSTABLE_PAGE_SIZE, __off64_t(page_offset));
                if (retval < 0) {
                    delete[](pageBuf);
                    throw_errno();
                }

                offset = 0;
                page_offset += SSTABLE_PAGE_SIZE;
                file_offset = page_offset + offset;
                next_offset = offset + key_size + value_size;
            }
            uint64_t key_offset = offset;
            uint64_t value_offset =
                offset + key_size; // key_size includes alignment bytes
            if (offnum % SSTABLE_SPINDEX_CHUNK_SIZE == 0) {
                spgen.append_offset(file_offset);
                wrote_last_offset = true;
            }
            uint32_t sizebuf = uint32_t(key.size());
            // retval = pwrite64(fd, &sizebuf, 4, __off64_t(key_offset));
            memcpy(pageBuf + key_offset, &sizebuf, 4);
            // if (retval < 0) {
            //     throw_errno();
            // }
            // retval =
            //     pwrite64(fd, key.data(), key.size(), __off64_t(key_offset + 4));
            memcpy(pageBuf + key_offset + 4, key.data(), key.size());
            // if (retval < 0) {
            //     throw_errno();
            // }

            sizebuf = (value.deleted) ? 0 : uint32_t(value.value.size());
            // retval = pwrite64(fd, &sizebuf, 4, __off64_t(value_offset));
            memcpy(pageBuf + value_offset, &sizebuf, 4);
            // if (retval < 0) {
            //     throw_errno();
            // }
            if (!value.deleted) {
                // retval = pwrite64(fd, value.value.data(), value.value.size(),
                //                   __off64_t(value_offset + 4));
                memcpy(pageBuf + value_offset + 4, value.value.data(), value.value.size());
                // if (retval < 0) {
                //     throw_errno();
                // }
            }

            offnum++;
            records_written++;
            offset = next_offset;
        } catch (std::exception &e) {
            close(fd);
            delete[](pageBuf);
            throw e;
        }
    }
    if (!wrote_last_offset) {
        spgen.append_offset(file_offset);
    }
    if (offset + 4 < SSTABLE_PAGE_SIZE) {
        memcpy(pageBuf + offset, "\0\0\0\0", 4); // to ensure that search does not read this as a key size
        retval =
            pwrite64(fd, pageBuf, SSTABLE_PAGE_SIZE, __off64_t(page_offset));
        if (retval < 0) {
            delete[] pageBuf;
            throw_errno();
        }
    }
    delete[] pageBuf;
    close(fd);
    delete cursor;
    return records_written;
}

keel::Key getKeyAtOffset(int fd, uint64_t offset) {
    uint32_t keySize;
    ssize_t ret = pread64(fd, &keySize, sizeof(keySize), off64_t(offset));
    if (ret == 0) {
        throw std::runtime_error("unexpected EOF");
    } else if (ret < 0) {
        throw_errno();
    }
    uint8_t *keyBuf = new uint8_t[keySize];
    ret = pread64(fd, keyBuf, keySize, off64_t(offset + 4));
    if (ret < 0) {
        throw_errno();
    } else if (ret == 0) {
        throw std::runtime_error("unexpected EOF");
    }
    return keel::Key(keyBuf, keySize);
}

keel::Value getValueAtKeyOffset(int fd, uint64_t offset) {
    uint32_t keySize;
    ssize_t ret = pread64(fd, &keySize, sizeof(keySize), off64_t(offset));
    if (ret == 0) {
        throw std::runtime_error("unexpected EOF");
    } else if (ret < 0) {
        throw_errno();
    }
    offset += 4 + keySize;
    offset = align(offset, 4);
    uint32_t valSize;
    ret = pread64(fd, &valSize, sizeof(valSize), off64_t(offset));
    if (ret == 0) {
        throw std::runtime_error("unexpected EOF");
    } else if (ret < 0) {
        throw_errno();
    }
    if (valSize == 0) {
        return keel::Value(true, std::span<uint8_t>());
    }
    uint8_t *valBuf = new uint8_t[valSize];
    ret = pread64(fd, valBuf, valSize, off64_t(offset));
    if (ret == 0) {
        throw std::runtime_error("unexpected EOF");
    } else if (ret < 0) {
        throw_errno();
    }
    return keel::Value(false, std::span<uint8_t>(valBuf, valSize));
}

std::optional<off64_t> SSTable::searchKeyChunkOffset(keel::Key key) {
    return searchKeyChunkOffset(key, false);
}


std::optional<off64_t> SSTable::searchKeyChunkOffset(keel::Key key, bool allowHigher) {
    // returns the highest offset less than or equal to this key
    // if allowHigher is true, if the key is smaller than the smallest key in this SSTable, return the first key
    if (allowHigher) {
        keel::Key lowerBound = getKeyAtOffset(this->fd, 0);
        int cmp_result = compare_keys(key, lowerBound);
        lowerBound.free();
        if (cmp_result <= 0) {
            return 0;
        }
    }
    uint64_t ilo = 0,
             ihi = this->index.getNumEntries() - 1; // index low, and index high
    uint64_t olo = this->index.getOffsetAtIndex(0),
             ohi = this->index.getOffsetAtIndex(ihi);
    keel::Key klo = getKeyAtOffset(this->fd, olo);
    keel::Key khi;
    int clo, chi;
    clo = compare_keys(key, klo);
    if (clo < 0) {
        klo.free();
        return std::optional<off64_t>();
    } else if (clo == 0) {
        klo.free();
        return olo;
    }
    klo.free();

    khi = getKeyAtOffset(this->fd, ohi);
    chi = compare_keys(key, khi);
    if (chi > 0) {
        khi.free();
        return std::optional<off64_t>();
    } else if (chi == 0) {
        khi.free();
        return ohi;
    }
    khi.free();

    uint64_t imid, omid;
    keel::Key kmid;
    while (ilo < ihi) {
        imid = (ilo + ihi) / 2;
        omid = this->index.getOffsetAtIndex(imid);
        kmid = getKeyAtOffset(this->fd, omid);
        int cmp_result = compare_keys(key, kmid);
        kmid.free();
        if (cmp_result == 0) {
            ilo = imid;
            break;
        } else if (cmp_result < 0) {
            assert(ihi - ilo > 1);
            ihi = imid - 1;
        } else {
            if (ihi - ilo == 1) {
                ohi = this->index.getOffsetAtIndex(ihi);
                khi = getKeyAtOffset(this->fd, ohi);
                cmp_result = compare_keys(key, khi);
                khi.free();
                if (cmp_result < 0) {
                    // ilo is correct
                } else {
                    ilo = ihi;
                }
                break;
            } else {
                ilo = imid;
            }
        }
    }
    return this->index.getOffsetAtIndex(ilo);
}

keel::Key SSTable::getFirstKey() {
    uint32_t keySize;
    bool eof = readAtOffset(this->fd, reinterpret_cast<uint8_t*>(&keySize), 4, 0);
    if (eof) {
        throw std::runtime_error("unexpected EOF while reading key length at offset 0");
    }
    uint8_t* keyData = new uint8_t[keySize]();
    eof = readAtOffset(this->fd, keyData, keySize, 4);
    if (eof) {
        delete[] keyData;
        throw std::runtime_error("unexpected EOF while reading key data at offset 0");
    }
    return Key(keyData, keySize);
}

std::optional<Value> SSTable::getOne(keel::Key key) {
    std::optional<off64_t> binSearchResult = this->searchKeyChunkOffset(key);
    if (!binSearchResult.has_value()) {
        return std::optional<Value>();
    }
    off64_t offset = binSearchResult.value_or(
        0); // redundant, since it anyway will have a value
    std::optional<std::pair<uint64_t, KVPair>> linResult = linearSearchKey(key, offset, SSTABLE_SPINDEX_CHUNK_SIZE, true);
    if (linResult.has_value()) {
        linResult->second.getKey().free();
        return linResult->second.getValue();
    } else {
        return std::optional<Value>();
    }
}

std::optional<SSTable::SSTCursor*> SSTable::getRange(keel::Key low, keel::Key hi) {
    std::optional<off64_t> binSearchResult = this->searchKeyChunkOffset(low, true);
    if (!binSearchResult.has_value()) {
        return std::optional<SSTable::SSTCursor*>();
    }
    std::optional<std::pair<uint64_t, KVPair>> linResult = linearSearchKey(low, binSearchResult.value_or(0), SSTABLE_SPINDEX_CHUNK_SIZE+1, false);
    if (!linResult.has_value()) {
        return std::optional<SSTable::SSTCursor*>();
    }
    uint64_t startOffset = linResult->first;
    linResult->second.free();
    return new SSTCursor(this->fd, startOffset, hi);
}

std::optional<const KVPair> SSTable::SSTCursor::getNext() {
    if (this->done) {
        return std::optional<const KVPair>();
    }
    uint32_t keySize, valSize;
    uint8_t *keyBuf, *valBuf;
    bool eof;

    this->keys_read++;
    if (max_keys > 0 && this->keys_read >= max_keys) {
        done = true;
        return std::optional<const KVPair>();
    }

    read_key:
    eof = readAtOffset(this->fd, reinterpret_cast<uint8_t*>(&keySize), 4, offset);
    if (eof) {
        done = true;
        return std::optional<const KVPair>();
    }

    if (keySize == 0) {
        offset = align(offset, SSTABLE_PAGE_SIZE);
        goto read_key;
    }

    keyBuf = new uint8_t[keySize]();
    eof = readAtOffset(this->fd, keyBuf, keySize, offset + 4);
    if (eof) {
        throw std::runtime_error("Unexpected EOF while reading key bytes\n");
    }

    Key curKey = Key(keyBuf, keySize);
    if (this->upper_bound.size() > 0 && compare_keys(curKey, this->upper_bound) > 0) {
        delete[] keyBuf;
        done = true;
        return std::optional<const KVPair>();
    }

    uint64_t valOffset = align(offset + 4 + keySize, 4);

    eof = readAtOffset(this->fd, reinterpret_cast<uint8_t*>(&valSize), 4, valOffset);
    if (eof) {
        throw std::runtime_error("Unexpected EOF while reading val size\n");
    }

    if (valSize == 0) {
        this->offset = align(valOffset + 4 + valSize, 4);
        return KVPair(Key(keyBuf, keySize), Value(true, std::span<uint8_t>()));
    }

    valBuf = new uint8_t[valSize]();
    eof = readAtOffset(this->fd, valBuf, valSize, valOffset + 4);
    if (eof) {
        throw std::runtime_error("Unexpected EOF while reading value bytes\n");
    }

    this->offset = align(valOffset + 4 + valSize, 4);
    return KVPair(Key(keyBuf, keySize), Value(false, std::span<uint8_t>(valBuf, valSize)));
}

SSTable::SSTCursor::~SSTCursor() {
    return;
}

SSTable::SSTCursor* SSTable::getAll() {
    return new SSTable::SSTCursor(this->fd);
}
} // namespace keel