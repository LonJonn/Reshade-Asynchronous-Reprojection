#pragma once
// A class's virtual function table found in a loaded module by its MSVC x64 run-time type information: no symbols and no
// byte signatures, so it holds across builds that keep the class. For adapters that hook an engine's virtual functions
// (the exe's own tables, patched in place).
#include <windows.h>
#include <cstdint>
#include <cstring>
#include <initializer_list>

namespace fw::adapters::rtti {

struct Vtable {
    void** table = nullptr;  // nullptr: not found
    int count = 0;           // its functions (up to the first entry that is not code of the module)
};

struct Range {
    const std::uint8_t* begin = nullptr;
    const std::uint8_t* end = nullptr;
    bool holds(const void* p) const { return p >= begin && p < end; }
};

inline Range section(HMODULE module, const char* name) {
    const auto base = reinterpret_cast<const std::uint8_t*>(module);
    const auto nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + reinterpret_cast<const IMAGE_DOS_HEADER*>(base)->e_lfanew);
    const IMAGE_SECTION_HEADER* s = IMAGE_FIRST_SECTION(nt);
    for (unsigned i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++s)
        if (std::strncmp(reinterpret_cast<const char*>(s->Name), name, IMAGE_SIZEOF_SHORT_NAME) == 0)
            return {base + s->VirtualAddress, base + s->VirtualAddress + s->Misc.VirtualSize};
    return {};
}

// decorated: the type's name as the compiler records it, e.g. ".?AVCRender@@". The primary table (the one at offset 0 of
// the object). Looks in .rdata and .data, where MSVC's linker puts both.
inline Vtable find_vtable(HMODULE module, const char* decorated) {
    const auto base = reinterpret_cast<const std::uint8_t*>(module);
    const Range rdata = section(module, ".rdata"), data = section(module, ".data"), text = section(module, ".text");
    if (!rdata.begin || !data.begin || !text.begin) return {};
    const std::size_t length = std::strlen(decorated) + 1;
    // The type descriptor: two pointers, then the name.
    std::uint32_t type = 0;
    for (const Range r : {data, rdata}) {
        for (const std::uint8_t* p = r.begin; !type && p + 16 + length <= r.end; p += 8)
            if (std::memcmp(p + 16, decorated, length) == 0) type = static_cast<std::uint32_t>(p - base);
        if (type) break;
    }
    if (!type) return {};
    // The complete object locator of that type at offset 0: signature 1, offset, cdOffset, type, class, itself.
    const std::uint8_t* locator = nullptr;
    for (const std::uint8_t* p = rdata.begin; p + 24 <= rdata.end; p += 4) {
        std::uint32_t w[6];
        std::memcpy(w, p, sizeof(w));
        if (w[0] == 1 && w[1] == 0 && w[3] == type && w[5] == static_cast<std::uint32_t>(p - base)) { locator = p; break; }
    }
    if (!locator) return {};
    // The table: the pointer to the locator, then the functions.
    for (const std::uint8_t* p = rdata.begin; p + 16 <= rdata.end; p += 8) {
        if (*reinterpret_cast<const std::uint8_t* const*>(p) != locator) continue;
        Vtable v;
        v.table = reinterpret_cast<void**>(const_cast<std::uint8_t*>(p + 8));
        while (reinterpret_cast<const std::uint8_t*>(v.table + v.count + 1) <= rdata.end && text.holds(v.table[v.count])) ++v.count;
        return v;
    }
    return {};
}

// The length of the function that starts at `code`, as the exception table records it (0: none, or `code` is inside one).
inline std::uint32_t function_length(const void* code) {
    DWORD64 image = 0;
    const PRUNTIME_FUNCTION f = RtlLookupFunctionEntry(reinterpret_cast<DWORD64>(code), &image, nullptr);
    if (!f || image + f->BeginAddress != reinterpret_cast<DWORD64>(code)) return 0;
    return f->EndAddress - f->BeginAddress;
}

}  // namespace fw::adapters::rtti
