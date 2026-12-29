# mtmd fixes its thread count when a projector loads. Add a setter so DAN can leave room for busy programs.
# Only mtmd.cpp is rebuilt. If mtmd changes shape, the count stays as loaded.
set(_mtmd_cpp "${LLAMA_DIR}/tools/mtmd/mtmd.cpp")
if(EXISTS "${_mtmd_cpp}")
  file(READ "${_mtmd_cpp}" _mtmd_src)
  set(_mtmd_ok FALSE)
  if(_mtmd_src MATCHES "matrixchat_mtmd_set_threads")
    set(_mtmd_ok TRUE)
  elseif(_mtmd_src MATCHES "struct mtmd_context {" AND _mtmd_src MATCHES "\n    int n_threads;" AND _mtmd_src MATCHES "ctx->n_threads")
    file(APPEND "${_mtmd_cpp}" "\nextern \"C\" void matrixchat_mtmd_set_threads(mtmd_context * ctx, int n) { ctx->n_threads = n; }\n")
    set(_mtmd_ok TRUE)
  endif()
  if(_mtmd_ok)
    set_property(SOURCE src/vision_engine.cpp APPEND PROPERTY COMPILE_DEFINITIONS MATRIXCHAT_MTMD_THREADS)
  endif()
endif()

# Add a setter for an abort callback, so cancelling can stop image encoding partway through.
if(EXISTS "${_mtmd_cpp}")
  set(_mtmd_ok FALSE)
  if(_mtmd_src MATCHES "matrixchat_mtmd_set_abort")
    set(_mtmd_ok TRUE)
  elseif(EXISTS "${LLAMA_DIR}/tools/mtmd/mtmd-subcontext.h" AND _mtmd_src MATCHES "struct mtmd_context {" AND _mtmd_src MATCHES "std::unique_ptr<mtmd_backends> backends;")
    file(READ "${LLAMA_DIR}/tools/mtmd/mtmd-subcontext.h" _mtmd_sub)
    if(_mtmd_sub MATCHES "ggml_backend_t backend_cpu")
      file(APPEND "${_mtmd_cpp}" [=[

extern "C" void matrixchat_mtmd_set_abort(mtmd_context * ctx, bool (*cb)(void *), void * data) {
    if (!ctx->backends || !ctx->backends->backend_cpu) return;
    ggml_backend_t b = ctx->backends->backend_cpu;
    ggml_backend_reg_t reg = ggml_backend_dev_backend_reg(ggml_backend_get_device(b));
    auto * set = reg ? (ggml_backend_set_abort_callback_t) ggml_backend_reg_get_proc_address(reg, "ggml_backend_set_abort_callback") : nullptr;
    if (set) set(b, cb, data);
}
]=])
      set(_mtmd_ok TRUE)
    endif()
  endif()
  if(_mtmd_ok)
    set_property(SOURCE src/vision_engine.cpp APPEND PROPERTY COMPILE_DEFINITIONS MATRIXCHAT_MTMD_ABORT)
  endif()
endif()
