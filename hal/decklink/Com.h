// Small helpers for the DeckLink SDK's COM-style interfaces (Linux).
#pragma once

#include <DeckLinkAPI.h>

#include <atomic>
#include <cstdlib>
#include <cstring>
#include <string>
#include <utility>

namespace avsync::hal::decklink {

// Owning pointer: releases the interface when it goes out of scope.
template <class T>
class Com {
public:
    Com() = default;
    explicit Com(T* p) : p_(p) {}
    ~Com() { reset(); }
    Com(const Com&) = delete;
    Com& operator=(const Com&) = delete;
    Com(Com&& o) noexcept : p_(std::exchange(o.p_, nullptr)) {}
    Com& operator=(Com&& o) noexcept {
        if (this != &o) {
            reset();
            p_ = std::exchange(o.p_, nullptr);
        }
        return *this;
    }

    T* get() const { return p_; }
    T* operator->() const { return p_; }
    explicit operator bool() const { return p_ != nullptr; }
    T** put() {
        reset();
        return &p_;
    }
    void** putVoid() { return reinterpret_cast<void**>(put()); }
    void reset() {
        if (p_) {
            p_->Release();
            p_ = nullptr;
        }
    }

private:
    T* p_ = nullptr;
};

// On Linux the SDK returns strings allocated with malloc; the caller frees them.
inline std::string takeString(const char* s) {
    if (!s) return {};
    std::string out(s);
    std::free(const_cast<char*>(s));
    return out;
}

inline std::string fourcc(uint32_t v) {
    std::string s;
    for (int shift = 24; shift >= 0; shift -= 8) {
        char c = static_cast<char>((v >> shift) & 0xFF);
        s += (c >= 32 && c < 127) ? c : '?';
    }
    return s;
}

inline bool sameIid(const REFIID& a, const REFIID& b) { return std::memcmp(&a, &b, sizeof(REFIID)) == 0; }

inline bool isIUnknown(const REFIID& iid) {
    static const unsigned char kUnknown[16] = {0, 0, 0, 0, 0, 0, 0, 0, 0xC0, 0, 0, 0, 0, 0, 0, 0x46};
    static_assert(sizeof(REFIID) == 16, "unexpected REFIID size");
    return std::memcmp(&iid, kUnknown, 16) == 0;
}

// Base for callback objects we implement. Lifetime is owned by our code (objects
// outlive the streams they are registered with), so Release never deletes.
template <class I>
class CallbackBase : public I {
public:
    explicit CallbackBase(REFIID iid) : iid_(iid) {}
    HRESULT QueryInterface(REFIID iid, LPVOID* ppv) override {
        if (!ppv) return E_NOINTERFACE;
        if (sameIid(iid, iid_) || isIUnknown(iid)) {
            *ppv = static_cast<I*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    ULONG AddRef() override { return ++ref_; }
    ULONG Release() override { return --ref_; }

private:
    REFIID iid_;
    std::atomic<ULONG> ref_{1};
};

}  // namespace avsync::hal::decklink
