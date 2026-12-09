// The goal sort of retail's Commit (0x6c8710) and Resolve_Category (0x6c8970): both sort every category vector through
// 0x7229d0 -> 0x720eb0(first, last, count, 0x7220c0) [H] (docs/re/GOAL_PASS_ORDER.md). 0x720eb0 is the MSVC STL introsort
// (_Sort_unchecked) and is not stable: ties land where its partitions put them, not in insertion order. The port runs the
// same algorithm step for step so that desire ties land where retail's do; it does not depend on the host's std::sort.
//
//   0x720eb0  loop: count <= 32 -> insertion sort 0x720180; ideal <= 0 -> heap sort (0x720360 make_heap, 0x720cf0 pops);
//             else partition 0x720650, ideal = ideal/2 + ideal/4, recurse into the smaller side, loop on the larger.
//   0x720650  pivot = median guess 0x720560 (median of three; a ninther when count - 1 > 40, step = count >> 3), then a fat
//             partition that grows the equal range [pfirst, plast) around the pivot.
//   0x720180  insertion sort: a value less than the first moves to the front (move_backward), else a linear scan back.
//
// `less(a, b)` is the strict weak order (retail 0x7220c0: eff(b) < eff(a), i.e. descending). Header-only, iterator-generic.
#pragma once
#include <algorithm>
#include <cstddef>

#include <utility>

namespace alamo::ai::retail_sort {

namespace detail {

template <class It, class Less>
void med3(It first, It mid, It last, Less& less) {  // 0x720560
    using std::swap;
    if (less(*mid, *first)) swap(*mid, *first);
    if (less(*last, *mid)) {
        swap(*last, *mid);
        if (less(*mid, *first)) swap(*mid, *first);
    }
}

template <class It, class Less>
void guess_median(It first, It mid, It last, Less& less) {  // 0x720650 head; `last` is inclusive
    const std::ptrdiff_t count = last - first;
    if (count > 40) {
        const std::ptrdiff_t step = (count + 1) >> 3, two = step << 1;
        detail::med3(first, first + step, first + two, less);
        detail::med3(mid - step, mid, mid + step, less);
        detail::med3(last - two, last - step, last, less);
        detail::med3(first + step, mid, last - step, less);
    } else {
        detail::med3(first, mid, last, less);
    }
}

template <class It, class Less>
std::pair<It, It> partition_by_median(It first, It last, Less& less) {  // 0x720650
    using std::swap;
    It mid = first + ((last - first) >> 1);
    detail::guess_median(first, mid, last - 1, less);
    It pfirst = mid;
    It plast = pfirst + 1;
    while (first < pfirst && !less(*(pfirst - 1), *pfirst) && !less(*pfirst, *(pfirst - 1))) --pfirst;
    while (plast < last && !less(*plast, *pfirst) && !less(*pfirst, *plast)) ++plast;
    It gfirst = plast;
    It glast = pfirst;
    for (;;) {
        for (; gfirst < last; ++gfirst) {
            if (less(*pfirst, *gfirst)) continue;
            if (less(*gfirst, *pfirst)) break;
            if (plast != gfirst) swap(*plast, *gfirst);
            ++plast;
        }
        for (; first < glast; --glast) {
            if (less(*(glast - 1), *pfirst)) continue;
            if (less(*pfirst, *(glast - 1))) break;
            if (--pfirst != glast - 1) swap(*pfirst, *(glast - 1));
        }
        if (glast == first && gfirst == last) return {pfirst, plast};
        if (glast == first) {  // no room at the bottom: rotate the pivot range up
            if (plast != gfirst) swap(*pfirst, *plast);
            ++plast;
            swap(*pfirst, *gfirst);
            ++pfirst;
            ++gfirst;
        } else if (gfirst == last) {  // no room at the top: rotate the pivot range down
            if (--glast != --pfirst) swap(*glast, *pfirst);
            swap(*pfirst, *--plast);
        } else {
            swap(*gfirst, *--glast);
            ++gfirst;
        }
    }
}

template <class It, class Less>
void insertion_sort(It first, It last, Less& less) {  // 0x720180
    if (first == last) return;
    for (It mid = first; ++mid != last;) {
        It hole = mid;
        auto val = std::move(*mid);
        if (less(val, *first)) {
            std::move_backward(first, mid, ++hole);
            *first = std::move(val);
        } else {
            for (It prev = hole; less(val, *--prev); hole = prev) *hole = std::move(*prev);
            *hole = std::move(val);
        }
    }
}

template <class It, class T, class Less>
void push_heap_by_index(It first, std::ptrdiff_t hole, std::ptrdiff_t top, T&& val, Less& less) {
    for (std::ptrdiff_t idx = (hole - 1) >> 1; top < hole && less(*(first + idx), val); idx = (hole - 1) >> 1) {
        *(first + hole) = std::move(*(first + idx));
        hole = idx;
    }
    *(first + hole) = std::move(val);
}

template <class It, class T, class Less>
void pop_heap_hole_by_index(It first, std::ptrdiff_t hole, std::ptrdiff_t bottom, T&& val, Less& less) {  // 0x720cf0
    const std::ptrdiff_t top = hole;
    std::ptrdiff_t idx = hole;
    const std::ptrdiff_t max_non_leaf = (bottom - 1) >> 1;
    while (idx < max_non_leaf) {
        idx = 2 * idx + 2;
        if (less(*(first + idx), *(first + (idx - 1)))) --idx;
        *(first + hole) = std::move(*(first + idx));
        hole = idx;
    }
    if (idx == max_non_leaf && bottom % 2 == 0) {
        *(first + hole) = std::move(*(first + (bottom - 1)));
        hole = bottom - 1;
    }
    detail::push_heap_by_index(first, hole, top, std::move(val), less);
}

template <class It, class Less>
void heap_sort(It first, It last, Less& less) {  // 0x720360 make_heap, then the pop loop
    const std::ptrdiff_t bottom = last - first;
    for (std::ptrdiff_t hole = bottom >> 1; hole > 0;) {
        --hole;
        auto val = std::move(*(first + hole));
        detail::pop_heap_hole_by_index(first, hole, bottom, std::move(val), less);
    }
    for (; last - first >= 2; --last) {
        It back = last - 1;
        auto val = std::move(*back);
        *back = std::move(*first);
        detail::pop_heap_hole_by_index(first, 0, back - first, std::move(val), less);
    }
}

template <class It, class Less>
void sort_loop(It first, It last, std::ptrdiff_t ideal, Less& less) {  // 0x720eb0
    for (;;) {
        if (last - first <= 32) {
            detail::insertion_sort(first, last, less);
            return;
        }
        if (ideal <= 0) {
            detail::heap_sort(first, last, less);
            return;
        }
        const std::pair<It, It> m = detail::partition_by_median(first, last, less);
        ideal = (ideal >> 1) + (ideal >> 2);
        if (m.first - first < last - m.second) {
            detail::sort_loop(first, m.first, ideal, less);
            first = m.second;
        } else {
            detail::sort_loop(m.second, last, ideal, less);
            last = m.first;
        }
    }
}

}  // namespace detail

// Sorts [first, last) as retail's 0x720eb0 does: the first call passes ideal = count (0x7229d0).
template <class It, class Less>
void sort(It first, It last, Less less) {
    detail::sort_loop(first, last, last - first, less);
}

}  // namespace alamo::ai::retail_sort
