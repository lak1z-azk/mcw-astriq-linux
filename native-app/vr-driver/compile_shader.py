from pathlib import Path
import ctypes as c
import ctypes.util

p = Path(__file__).resolve().parent
lib = c.CDLL(
    ctypes.util.find_library("shaderc_shared")
    or ctypes.util.find_library("shaderc")
    or "libshaderc_shared.so.1"
)
lib.shaderc_compiler_initialize.restype = c.c_void_p
lib.shaderc_compile_into_spv.restype = c.c_void_p
lib.shaderc_compile_into_spv.argtypes = [
    c.c_void_p,
    c.c_char_p,
    c.c_size_t,
    c.c_int,
    c.c_char_p,
    c.c_char_p,
    c.c_void_p,
]
lib.shaderc_result_get_compilation_status.argtypes = [c.c_void_p]
lib.shaderc_result_get_error_message.argtypes = [c.c_void_p]
lib.shaderc_result_get_error_message.restype = c.c_char_p
lib.shaderc_result_get_length.argtypes = [c.c_void_p]
lib.shaderc_result_get_length.restype = c.c_size_t
lib.shaderc_result_get_bytes.argtypes = [c.c_void_p]
lib.shaderc_result_get_bytes.restype = c.c_void_p
lib.shaderc_result_release.argtypes = [c.c_void_p]
lib.shaderc_compiler_release.argtypes = [c.c_void_p]
compiler = lib.shaderc_compiler_initialize()
source = (p / "foveate_nv12.comp").read_bytes()
result = lib.shaderc_compile_into_spv(compiler, source, len(source), 2, b"foveate_nv12.comp", b"main", None)
if lib.shaderc_result_get_compilation_status(result):
    raise RuntimeError(lib.shaderc_result_get_error_message(result).decode())
blob = c.string_at(lib.shaderc_result_get_bytes(result), lib.shaderc_result_get_length(result))
assert len(blob) % 4 == 0
(p / "foveate_nv12.spv").write_bytes(blob)
words = [int.from_bytes(blob[i : i + 4], "little") for i in range(0, len(blob), 4)]
(p / "foveate_nv12_spv.h").write_text(
    "#pragma once\n#include <cstdint>\ninline constexpr uint32_t foveate_nv12_spv[]={"
    + ",".join(hex(v) for v in words)
    + "};\n"
)
lib.shaderc_result_release(result)
lib.shaderc_compiler_release(compiler)
print("Compiled GPU foveation/NV12 shader:", len(blob), "bytes")
