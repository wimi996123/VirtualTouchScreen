#ifndef VSCREEN_HOST_COM_PTR_H
#define VSCREEN_HOST_COM_PTR_H

#include <windows.h>

#include <utility>

namespace vscreen::host {

/* 极简 COM 智能指针，避免引入 WRL；只覆盖本项目所需语义。 */
template <typename T>
class ComPtr {
public:
    ComPtr() = default;
    explicit ComPtr(T *ptr) : ptr_(ptr) {}
    ~ComPtr() { Reset(); }

    ComPtr(const ComPtr &) = delete;
    ComPtr &operator=(const ComPtr &) = delete;

    ComPtr(ComPtr &&other) noexcept : ptr_(other.ptr_) { other.ptr_ = nullptr; }
    ComPtr &operator=(ComPtr &&other) noexcept
    {
        if (this != &other) {
            Reset();
            ptr_ = other.ptr_;
            other.ptr_ = nullptr;
        }
        return *this;
    }

    T *Get() const { return ptr_; }
    T **GetAddressOf() { return &ptr_; }
    T *const *GetAddressOf() const { return &ptr_; }
    T *operator->() const { return ptr_; }
    explicit operator bool() const { return ptr_ != nullptr; }

    void Attach(T *ptr)
    {
        Reset();
        ptr_ = ptr;
    }

    /* 用于接管 COM 回调中借用的接口指针，并增加引用计数。 */
    void AttachAddRef(T *ptr)
    {
        Reset();
        ptr_ = ptr;
        if (ptr_) {
            ptr_->AddRef();
        }
    }

    T *Detach()
    {
        T *result = ptr_;
        ptr_ = nullptr;
        return result;
    }

    void Reset()
    {
        if (ptr_) {
            ptr_->Release();
            ptr_ = nullptr;
        }
    }

private:
    T *ptr_ = nullptr;
};

} // namespace vscreen::host

#endif
