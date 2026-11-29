#pragma once

#include <cstddef>
#include <cstring>
#include <new>

#include <base/fn.h>
#include <base/traits.h>
#include <base/utility.h>

#include "types.h"

namespace music {

namespace detail {

template <class T>
inline constexpr bool is_fn_ref_v = false;

template <class S>
inline constexpr bool is_fn_ref_v<FnRef<S>> = true;

template <class F>
concept NullableCallable = base::is_pointer_v<base::remove_cvref_t<F>> || base::is_member_pointer_v<base::remove_cvref_t<F>> ||
                           requires { typename base::remove_cvref_t<F>::is_nullable_callable; };

template <class R, class F, class... Args>
consteval bool valid_callable_return() {
    if constexpr (base::is_void_v<R>) {
        return true;
    } else {
        using Result = base::invoke_result_t<F, Args...>;
        return !base::reference_converts_from_temporary_v<R, Result>;
    }
}

template <class R, class F, class... Args>
constexpr R invoke_r_or_void(F &&fn, Args &&...args) {
    if constexpr (base::is_void_v<R>) {
        base::invoke(base::forward<F>(fn), base::forward<Args>(args)...);
    } else {
        return base::invoke(base::forward<F>(fn), base::forward<Args>(args)...);
    }
}

// Rejects reference_wrapper<UniqueFn<SameSig>> (and const) via a structural .get() check
// to avoid libc++ reference_wrapper converting-constructor constraint recursion without <functional>.
template <class T, class Self>
concept SelfRefWrapper = requires(const T &w) {
    typename T::type;
    requires base::is_same_v<base::remove_cv_t<typename T::type>, Self>;
    requires base::is_same_v<decltype(w.get()), typename T::type &>;
};

template <class R, bool IsConst, bool IsNoexcept, class... Args>
struct UniqueFnBase {
    using is_nullable_callable = void;

    UniqueFnBase() noexcept = default;

    UniqueFnBase(base::nullptr_t) noexcept {}

    UniqueFnBase(UniqueFnBase &&other) noexcept {
        if (other.ops_) {
            std::memcpy(buf_, other.buf_, k_sbo_size);
            ops_ = base::exchange(other.ops_, nullptr);
        }
    }

    UniqueFnBase(const UniqueFnBase &) = delete;
    UniqueFnBase &operator=(const UniqueFnBase &) = delete;

    ~UniqueFnBase() {
        // A target destructor can install another target while the wrapper is being destroyed.
        while (ops_) {
            reset();
        }
    }

    UniqueFnBase &operator=(UniqueFnBase &&other) noexcept {
        if (this != &other) {
            const Ops *old_ops = ops_;
            void *old_ptr = nullptr;
            if (old_ops && old_ops->destroy) {
                std::memcpy(&old_ptr, buf_, sizeof(old_ptr));
            }
            if (other.ops_) {
                std::memcpy(buf_, other.buf_, k_sbo_size);
            }
            ops_ = base::exchange(other.ops_, nullptr);
            if (old_ops && old_ops->destroy) {
                old_ops->destroy(old_ptr);
            }
        }
        return *this;
    }

    template <class F>
    static consteval bool valid_target() {
        using Decayed = base::decay_t<F>;
        if constexpr (is_fn_ref_v<Decayed> || !base::is_constructible_v<Decayed, F>) {
            return false;
        } else {
            using Target = base::conditional_t<IsConst, const Decayed, Decayed>;
            constexpr bool invocable =
                IsNoexcept ? base::is_nothrow_invocable_r_v<R, Target &, Args...> : base::is_invocable_r_v<R, Target &, Args...>;
            if constexpr (!invocable) {
                return false;
            } else {
                return valid_callable_return<R, Target &, Args...>();
            }
        }
    }

    void reset() noexcept {
        if (const Ops *ops = base::exchange(ops_, nullptr)) {
            if (ops->destroy) {
                void *ptr = nullptr;
                std::memcpy(&ptr, buf_, sizeof(ptr));
                ops->destroy(ptr);
            }
        }
    }

    explicit operator bool() const noexcept { return ops_ != nullptr; }

private:
    static constexpr base::usize k_sbo_size = 3 * sizeof(void *);
    static constexpr base::usize k_sbo_align = alignof(void *);
    using InvokeByte = base::conditional_t<IsConst, const std::byte, std::byte>;

    struct Ops {
        R (*invoke)(InvokeByte *, Args &&...) noexcept(IsNoexcept);
        void (*destroy)(void *) noexcept;
    };

    // Trivially copyable, trivially move-constructible, and trivially destructible targets are
    // implicit-lifetime types that relocate via memcpy with no user code running during moves or reset.
    template <class T>
    static constexpr bool fits_inline = sizeof(T) <= k_sbo_size && alignof(T) <= k_sbo_align && base::is_trivially_copyable_v<T> &&
                                        base::is_trivially_move_constructible_v<T> && base::is_trivially_destructible_v<T>;

    template <class T, class Byte>
    static auto *target(Byte *buf) noexcept {
        using Target = base::conditional_t<base::is_const_v<Byte>, const T, T>;
        if constexpr (fits_inline<T>) {
            return std::launder(reinterpret_cast<Target *>(buf));
        } else {
            void *ptr = nullptr;
            std::memcpy(&ptr, buf, sizeof(ptr));
            return static_cast<Target *>(ptr);
        }
    }

    template <class T>
    static void destroy_heap(void *ptr) noexcept {
        ::delete static_cast<T *>(ptr);
    }

    template <class T>
    static constexpr Ops target_ops{
        [](InvokeByte *buf, Args &&...args) noexcept(IsNoexcept) -> R {
            return music::detail::invoke_r_or_void<R>(*target<T>(buf), base::forward<Args>(args)...);
        },
        fits_inline<T> ? nullptr : &destroy_heap<T>,
    };

protected:
    alignas(k_sbo_align) std::byte buf_[k_sbo_size];
    const Ops *ops_ = nullptr;

    template <class F>
    void emplace(F &&fn) {
        if constexpr (NullableCallable<F>) {
            if (!fn) {
                return;
            }
        }

        using Decayed = base::decay_t<F>;
        if constexpr (fits_inline<Decayed>) {
            ::new (static_cast<void *>(buf_)) Decayed(base::forward<F>(fn));
        } else {
            void *ptr = ::new Decayed(base::forward<F>(fn));
            std::memcpy(buf_, &ptr, sizeof(ptr));
        }
        ops_ = &target_ops<Decayed>;
    }

    template <class F>
    void assign(F &&fn) {
        UniqueFnBase tmp;
        tmp.emplace(base::forward<F>(fn));
        *this = base::move(tmp);
    }
};

} // namespace detail

// Owning move-only callable with inline storage for small, trivially relocatable targets.
// Empty function pointers, member pointers, and nullable wrappers yield an empty UniqueFn.
template <class Sig>
struct UniqueFn;

template <class R, class... Args>
struct UniqueFn<R(Args...)> : detail::UniqueFnBase<R, false, false, Args...> {
    using Base = detail::UniqueFnBase<R, false, false, Args...>;
    using Base::Base;
    using Base::operator bool;
    using Base::reset;

    UniqueFn() noexcept = default;
    UniqueFn(UniqueFn &&) noexcept = default;
    UniqueFn &operator=(UniqueFn &&) noexcept = default;

    UniqueFn &operator=(base::nullptr_t) noexcept {
        this->reset();
        return *this;
    }

    template <class F>
        requires(!base::SameAs<base::remove_cvref_t<F>, UniqueFn> && !base::SameAs<base::remove_cvref_t<F>, base::nullptr_t> &&
                 !detail::SelfRefWrapper<base::remove_cvref_t<F>, UniqueFn> && Base::template valid_target<F>())
    UniqueFn(F &&fn) {
        this->emplace(base::forward<F>(fn));
    }

    template <class F>
        requires(!base::SameAs<base::remove_cvref_t<F>, UniqueFn> && !base::SameAs<base::remove_cvref_t<F>, base::nullptr_t> &&
                 !detail::SelfRefWrapper<base::remove_cvref_t<F>, UniqueFn> && Base::template valid_target<F>())
    UniqueFn &operator=(F &&fn) {
        this->assign(base::forward<F>(fn));
        return *this;
    }

    R operator()(Args... args) { return this->ops_->invoke(this->buf_, base::forward<Args>(args)...); }
};

template <class R, class... Args>
struct UniqueFn<R(Args...) const> : detail::UniqueFnBase<R, true, false, Args...> {
    using Base = detail::UniqueFnBase<R, true, false, Args...>;
    using Base::Base;
    using Base::operator bool;
    using Base::reset;

    UniqueFn() noexcept = default;
    UniqueFn(UniqueFn &&) noexcept = default;
    UniqueFn &operator=(UniqueFn &&) noexcept = default;

    UniqueFn &operator=(base::nullptr_t) noexcept {
        this->reset();
        return *this;
    }

    template <class F>
        requires(!base::SameAs<base::remove_cvref_t<F>, UniqueFn> && !base::SameAs<base::remove_cvref_t<F>, base::nullptr_t> &&
                 !detail::SelfRefWrapper<base::remove_cvref_t<F>, UniqueFn> && Base::template valid_target<F>())
    UniqueFn(F &&fn) {
        this->emplace(base::forward<F>(fn));
    }

    template <class F>
        requires(!base::SameAs<base::remove_cvref_t<F>, UniqueFn> && !base::SameAs<base::remove_cvref_t<F>, base::nullptr_t> &&
                 !detail::SelfRefWrapper<base::remove_cvref_t<F>, UniqueFn> && Base::template valid_target<F>())
    UniqueFn &operator=(F &&fn) {
        this->assign(base::forward<F>(fn));
        return *this;
    }

    R operator()(Args... args) const { return this->ops_->invoke(this->buf_, base::forward<Args>(args)...); }
};

template <class R, class... Args>
struct UniqueFn<R(Args...) noexcept> : detail::UniqueFnBase<R, false, true, Args...> {
    using Base = detail::UniqueFnBase<R, false, true, Args...>;
    using Base::Base;
    using Base::operator bool;
    using Base::reset;

    UniqueFn() noexcept = default;
    UniqueFn(UniqueFn &&) noexcept = default;
    UniqueFn &operator=(UniqueFn &&) noexcept = default;

    UniqueFn &operator=(base::nullptr_t) noexcept {
        this->reset();
        return *this;
    }

    template <class F>
        requires(!base::SameAs<base::remove_cvref_t<F>, UniqueFn> && !base::SameAs<base::remove_cvref_t<F>, base::nullptr_t> &&
                 !detail::SelfRefWrapper<base::remove_cvref_t<F>, UniqueFn> && Base::template valid_target<F>())
    UniqueFn(F &&fn) {
        this->emplace(base::forward<F>(fn));
    }

    template <class F>
        requires(!base::SameAs<base::remove_cvref_t<F>, UniqueFn> && !base::SameAs<base::remove_cvref_t<F>, base::nullptr_t> &&
                 !detail::SelfRefWrapper<base::remove_cvref_t<F>, UniqueFn> && Base::template valid_target<F>())
    UniqueFn &operator=(F &&fn) {
        this->assign(base::forward<F>(fn));
        return *this;
    }

    R operator()(Args... args) noexcept { return this->ops_->invoke(this->buf_, base::forward<Args>(args)...); }
};

template <class R, class... Args>
struct UniqueFn<R(Args...) const noexcept> : detail::UniqueFnBase<R, true, true, Args...> {
    using Base = detail::UniqueFnBase<R, true, true, Args...>;
    using Base::Base;
    using Base::operator bool;
    using Base::reset;

    UniqueFn() noexcept = default;
    UniqueFn(UniqueFn &&) noexcept = default;
    UniqueFn &operator=(UniqueFn &&) noexcept = default;

    UniqueFn &operator=(base::nullptr_t) noexcept {
        this->reset();
        return *this;
    }

    template <class F>
        requires(!base::SameAs<base::remove_cvref_t<F>, UniqueFn> && !base::SameAs<base::remove_cvref_t<F>, base::nullptr_t> &&
                 !detail::SelfRefWrapper<base::remove_cvref_t<F>, UniqueFn> && Base::template valid_target<F>())
    UniqueFn(F &&fn) {
        this->emplace(base::forward<F>(fn));
    }

    template <class F>
        requires(!base::SameAs<base::remove_cvref_t<F>, UniqueFn> && !base::SameAs<base::remove_cvref_t<F>, base::nullptr_t> &&
                 !detail::SelfRefWrapper<base::remove_cvref_t<F>, UniqueFn> && Base::template valid_target<F>())
    UniqueFn &operator=(F &&fn) {
        this->assign(base::forward<F>(fn));
        return *this;
    }

    R operator()(Args... args) const noexcept { return this->ops_->invoke(this->buf_, base::forward<Args>(args)...); }
};

} // namespace music
