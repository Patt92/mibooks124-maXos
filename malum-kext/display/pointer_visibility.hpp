#pragma once
/* The pointer disappears while a finger on the screen moves it, and comes back with the next movement of a mouse or touchpad. */
namespace ravyn::display {
inline bool g_pointer_hidden = false;
inline void pointer_hidden(bool hidden) noexcept { __atomic_store_n(&g_pointer_hidden, hidden, __ATOMIC_RELAXED); }
inline bool pointer_hidden() noexcept { return __atomic_load_n(&g_pointer_hidden, __ATOMIC_RELAXED); }
} // namespace ravyn::display
