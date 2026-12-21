#pragma once

#include <QString>
#include <QtAlgorithms>
#include <algorithm>
#include <cstdint>
#include <functional>
#include <vector>

// A set of rows with one bit for each, as a search can match most of a trace
class RowSet {
public:
    void reset(uint64_t rows) {
        words.assign((size_t)((rows + 63) / 64), 0);
        total = 0;
    }

    void insert(uint64_t row) {
        words[(size_t)(row / 64)] |= 1ull << (row % 64);     // each row is only added once
        total++;
    }

    uint64_t count() const { return total; }

    // The first row of the set in [from, to), or -1
    int64_t next(uint64_t from, uint64_t to = UINT64_MAX) const {
        to = std::min<uint64_t>(to, words.size() * 64);
        if (from >= to) return -1;

        size_t w = (size_t)(from / 64);
        uint64_t bits = words[w] & (~0ull << (from % 64));
        while (!bits) {
            if (++w * 64 >= to) return -1;
            bits = words[w];
        }
        const uint64_t row = w * 64 + qCountTrailingZeroBits((quint64)bits);
        return row < to ? (int64_t)row : -1;
    }

    // The last row of the set before the given one, or -1
    int64_t previous(uint64_t before) const {
        before = std::min<uint64_t>(before, words.size() * 64);
        if (!before) return -1;

        size_t w = (size_t)((before - 1) / 64);
        uint64_t bits = words[w] & (~0ull >> (63 - (before - 1) % 64));
        while (!bits) {
            if (!w) return -1;
            bits = words[--w];
        }
        return (int64_t)(w * 64 + 63 - qCountLeadingZeroBits((quint64)bits));
    }

private:
    std::vector<uint64_t> words;
    uint64_t total = 0;
};

// A model too large to be searched cell by cell, or that shows only a part of its rows at a time.
// Rows are counted over all of them here. PanelWidget uses this if the model of its view has it
class IRowSearch {
public:
    using Matcher = std::function<bool(const QString&)>;

    virtual ~IRowSearch() = default;

    virtual uint64_t totalRows() const = 0;
    virtual uint64_t firstShownRow() const = 0;
    // Makes the model show the row, and returns where in the model it is then
    virtual int showRow(uint64_t row) = 0;

    virtual void beginSearch(Matcher matcher) = 0;
    // Adds the matching rows in [from, to)
    virtual void searchRows(uint64_t from, uint64_t to, RowSet& found) = 0;
    // Changes when found rows are no longer valid. Showing other rows does not change it
    virtual uint64_t rowsVersion() const = 0;
};
