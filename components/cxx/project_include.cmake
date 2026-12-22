# Sub-projects with a custom toolchain (e.g. ULP) do not use the IDF
# toolchain response file machinery. Skip flag manipulation.
if(IDF_CUSTOM_TOOLCHAIN)
    return()
endif()

if(NOT CONFIG_IDF_TARGET_LINUX)
    idf_toolchain_remove_flags(CXX_COMPILE_OPTIONS "-D_GLIBCXX_HAVE_ATOMIC_LOCK_POLICY=1"
                                                   "-specs=.*atomic_lock_policy.specs")
    if(CONFIG_COMPILER_CXX_ATOMIC_LOCK_POLICY)
        if(NOT CONFIG_LIBC_PICOLIBC)
            idf_toolchain_add_flags(CXX_COMPILE_OPTIONS "-D_GLIBCXX_HAVE_ATOMIC_LOCK_POLICY=1")
        elseif(CONFIG_IDF_TOOLCHAIN_GCC)
            __idf_gcc_specs_option(_atomic_lock_policy_specs atomic_lock_policy.specs)
            idf_toolchain_add_flags(CXX_COMPILE_OPTIONS "${_atomic_lock_policy_specs}")
        endif()
    endif()
endif()
