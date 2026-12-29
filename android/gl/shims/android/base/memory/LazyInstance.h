#pragma once
namespace android { namespace base {
template <class T> struct LazyInstance {
    T *operator->() { static T t; return &t; }
};
} }
