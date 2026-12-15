/**
 * @file src/platform/windows/com_ptr.h
 * @brief Windows COM ownership helpers shared by capture and device enumeration.
 */
#pragma once

// platform includes
#include <propidl.h>

// local includes
#include "src/utility.h"

namespace platf {
  /**
   * @brief Drop one owned COM reference.
   * @param object Interface supplied by a COM API.
   */
  template<class T>
  void release_com(T *object) {
    object->Release();
  }

  /** @brief Own a COM interface returned through a pointer or an output parameter. */
  template<class T>
  using com_ptr_t = util::safe_ptr<T, &release_com<T>>;

  /** @brief Free the buffer returned by a COM task allocator. */
  struct task_free_t {
    /**
     * @brief Return a task-allocated buffer to COM.
     * @param buffer String or format descriptor returned by the device.
     */
    void operator()(void *buffer) const {
      CoTaskMemFree(buffer);
    }
  };

  /** @brief Own a typed buffer allocated by COM, including WASAPI endpoint IDs. */
  template<class T>
  using task_ptr_t = util::uniq_ptr<T, task_free_t>;

  /** @brief Own the value returned by a property store and clear it exactly once. */
  struct prop_var_t {
    prop_var_t() = default;
    prop_var_t(const prop_var_t &) = delete;
    prop_var_t &operator=(const prop_var_t &) = delete;

    /** @brief Release the contents of the variant, including any owned strings. */
    ~prop_var_t() {
      PropVariantClear(&prop);
    }

    PROPVARIANT prop {};  ///< A new variant starts as VT_EMPTY.
  };
}  // namespace platf
