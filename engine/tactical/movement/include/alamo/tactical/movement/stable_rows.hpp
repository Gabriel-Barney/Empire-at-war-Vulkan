// An ordered list of large records that stay where they are: inserting or erasing a row shifts one pointer per later row
// instead of the records (a movement unit is 1.7 KB, and a dying carrier takes well over a hundred units with it, #2141).
// Rows are read by index and in order like a std::vector's; a reference to a row stays valid until that row is erased.
#pragma once
#include <cstddef>
#include <memory>
#include <utility>
#include <vector>

namespace alamo::tactical::movement {

template <class T>
class StableRows {
    template <class Row>
    class Iterator {
    public:
        explicit Iterator(T* const* at) : at_(at) {}
        Row& operator*() const { return **at_; }
        Iterator& operator++() {
            ++at_;
            return *this;
        }
        friend bool operator==(const Iterator&, const Iterator&) = default;

    private:
        T* const* at_;
    };

public:
    size_t size() const { return rows_.size(); }
    bool empty() const { return rows_.empty(); }
    T& operator[](size_t i) { return *rows_[i]; }
    const T& operator[](size_t i) const { return *rows_[i]; }
    auto begin() { return Iterator<T>(rows_.data()); }
    auto end() { return Iterator<T>(rows_.data() + rows_.size()); }
    auto begin() const { return Iterator<const T>(rows_.data()); }
    auto end() const { return Iterator<const T>(rows_.data() + rows_.size()); }

    T& insert(size_t at, T row) {
        if (free_.empty()) add_chunk();
        T* place = free_.back();
        *place = std::move(row);
        rows_.insert(rows_.begin() + static_cast<std::ptrdiff_t>(at), place);
        free_.pop_back();
        return *place;
    }
    void erase(size_t at) {
        T* place = rows_[at];
        rows_.erase(rows_.begin() + static_cast<std::ptrdiff_t>(at));
        *place = T{};  // frees what the row owned
        free_.push_back(place);
    }

private:
    static constexpr size_t kChunk = 64;  // rows made together lie together
    void add_chunk() {
        chunks_.push_back(std::make_unique<T[]>(kChunk));
        for (size_t i = kChunk; i-- > 0;) free_.push_back(&chunks_.back()[i]);
    }
    std::vector<std::unique_ptr<T[]>> chunks_;
    std::vector<T*> rows_;  // in order
    std::vector<T*> free_;
};

}  // namespace alamo::tactical::movement
