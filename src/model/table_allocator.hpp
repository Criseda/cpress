// TableAllocator: allocates the model's large tables, on large pages where
// the operating system grants them; and TableArray, a fixed-size table in
// that memory.
//
// Why large pages: a random lookup in a gigabyte of 4 KiB pages almost
// always misses the TLB and walks the page table first; with 2 MiB pages
// the walks mostly hit. About 13% faster on enwik8.
//
// They change translation, never contents, so never a prediction. Not
// getting them is not an error, only slower.
//
// Blocks of kLargePageBytes or more may be rounded up to whole large pages;
// a table still sees, and memory_bytes() still counts, the size it asked
// for. Every block is aligned to kCacheLineBytes.
//
// The platform code is in src/table_memory.cpp.
#pragma once

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <new>
#include <type_traits>

namespace cpress::model {

// The size of a large page on x86-64 and on ARM64 with 4 KiB base pages, and
// the smallest block worth one.
inline constexpr std::size_t kLargePageBytes = std::size_t{2} << 20;

inline constexpr std::size_t kCacheLineBytes = 64;

namespace detail {

// A block of at least `bytes`, aligned to kCacheLineBytes, on large pages if
// granted and `bytes` >= kLargePageBytes. Contents unspecified. Throws
// std::bad_alloc if there is no memory.
[[nodiscard]] void* allocate_table(std::size_t bytes);

// Frees a block from allocate_table(`bytes`), with the same `bytes`.
void deallocate_table(void* block, std::size_t bytes) noexcept;

// For tests: while `refused` is true, allocate_table() asks for no large
// pages. Blocks allocated either way may be freed either way.
void refuse_large_pages(bool refused) noexcept;

}  // namespace detail

// For the benchmark: bytes granted on large pages so far by this process.
// Windows only; Linux grants them later, page by page, so there it is 0.
[[nodiscard]] std::uint64_t large_page_bytes_granted() noexcept;

// Blocks for `count` elements of T, in the shape of a standard allocator's
// allocate() and deallocate(). It has no state.
template <typename T>
class TableAllocator {
public:
    static_assert(alignof(T) <= kCacheLineBytes);

    // Throws std::bad_alloc if there is no memory, or if `count` elements
    // would not fit in a std::size_t of bytes.
    [[nodiscard]] T* allocate(std::size_t count) {
        if (count > std::numeric_limits<std::size_t>::max() / sizeof(T)) throw std::bad_alloc();
        return static_cast<T*>(detail::allocate_table(count * sizeof(T)));
    }

    void deallocate(T* pointer, std::size_t count) noexcept {
        detail::deallocate_table(pointer, count * sizeof(T));
    }
};

// A model table: a fixed number of value-initialised elements from
// TableAllocator. Not a std::vector, because libstdc++ initialises a vector
// with a custom allocator element by element, which was slow in the
// unoptimised sanitizer build. Neither copied nor moved: tables stay where
// they were built.
template <typename T>
class TableArray {
public:
    static_assert(std::is_trivially_default_constructible_v<T> &&
                      std::is_trivially_destructible_v<T>,
                  "a table of plain values: zeroed once, never destroyed one by one");

    // Allocates `size` elements, all zero. Throws std::bad_alloc if there is
    // no memory.
    explicit TableArray(std::size_t size)
        : elements_(TableAllocator<T>().allocate(size), Free{.size = size}) {
        std::uninitialized_value_construct_n(elements_.get(), size);
    }

    TableArray(const TableArray&) = delete;
    TableArray& operator=(const TableArray&) = delete;
    TableArray(TableArray&&) = delete;
    TableArray& operator=(TableArray&&) = delete;
    ~TableArray() = default;

    [[nodiscard]] T& operator[](std::size_t i) noexcept {
        assert(i < size());
        return elements_[i];
    }
    [[nodiscard]] const T& operator[](std::size_t i) const noexcept {
        assert(i < size());
        return elements_[i];
    }

    [[nodiscard]] std::size_t size() const noexcept {
        return elements_.get_deleter().size;
    }
    [[nodiscard]] T* data() noexcept {
        return elements_.get();
    }
    [[nodiscard]] const T* data() const noexcept {
        return elements_.get();
    }
    [[nodiscard]] T* begin() noexcept {
        return data();
    }
    [[nodiscard]] T* end() noexcept {
        return data() + size();
    }
    [[nodiscard]] const T* begin() const noexcept {
        return data();
    }
    [[nodiscard]] const T* end() const noexcept {
        return data() + size();
    }

private:
    // Returns the block to TableAllocator, which needs its size.
    struct Free {
        std::size_t size;
        void operator()(T* elements) const noexcept {
            TableAllocator<T>().deallocate(elements, size);
        }
    };

    std::unique_ptr<T[], Free> elements_;  // NOLINT(*-avoid-c-arrays): an owned block of `size`
};

}  // namespace cpress::model
