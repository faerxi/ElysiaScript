#pragma once

#include "type.hpp"

#include <mutex>
#include <shared_mutex>
#include <utility>

template<typename T>
class raw_ptr;

template<typename T>
class owned_ref;

template<typename T>
class weak_ptr;

template<typename T>
class strong_ptr
{
public:

private:
    friend class weak_ptr<T>;

    strong_ptr(std::shared_lock<std::shared_mutex>& lock, T* ptr)
        : _lock(std::move(lock)), _ptr(ptr)
    {}

    std::shared_lock<std::shared_mutex> _lock;
    T* _ptr = nullptr;
};

template<typename T>
class weak_ptr
{
public:
    weak_ptr() noexcept = default;
    weak_ptr(std::nullptr_t) noexcept
    {}

    strong_ptr<T> lock() const noexcept
    {
        if (!_ctrl) return {};

        std::scoped_lock lock(_ctrl->list_mtx);

    }

private:
    struct control_block
    {
        mutable std::shared_mutex rw;
        std::mutex list_mtx;
        std::atomic<int> gen;
        weak_ptr* head = nullptr;
    };

    control_block* _ctrl;
    T* _ptr;
};

template<typename T>
class owned_ref
{
public:
    owned_ref() noexcept = default;

private:
    using control_block = weak_ptr<T>::control_block;

    void move_from(owned_ref& other) noexcept(std::is_nothrow_move_constructible_v<T>)
    {
        std::scoped_lock lock(_ctrl->rw, other._ctrl->rw);
        if (!other._valid) return;

        ::new (static_cast<void*>(_storage)) T(std::move(*other.ptr()));
        _valid = true;

        other.ptr()->~T();
        other._valid = false;
        other._ctrl.gen.fetch_add(1, std::memory_order_release);

        std::scoped_lock list_lock(other._ctrl->list_mtx);
        auto* n = other._ctrl->head;
        while (n)
        {
            auto* next = n->next;
            n->_ctrl = nullptr;
            n->_ptr = nullptr;
            n->_gen = 0;
            n->_prev = n->_next = nullptr;
            n = next;
        }
        other._ctrl->head = nullptr;
    }

    template<typename Self>
    auto* ptr(Self& self) noexcept
    {
        auto* laundered_ptr = std::launder(reinterpret_cast<T const*>(_storage));
        return mirror_cv_like(self, laundered_ptr);
    }

    control_block _ctrl;
    alignas(T) unsigned char _storage[sizeof(T)];
    bool _valid = false;
};