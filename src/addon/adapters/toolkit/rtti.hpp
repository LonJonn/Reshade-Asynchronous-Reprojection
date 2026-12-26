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

struct Section {
    std::uint32_t rva = 0, size = 0;
    bool holds(std::uint64_t r) const { return size && r >= rva && r < std::uint64_t(rva) + size; }
    bool holds_range(std::uint64_t r, std::uint32_t n) const {
        return size && r >= rva && r + n <= std::uint64_t(rva) + size;
    }
};

struct Image {
    const std::uint8_t* base = nullptr;  // as mapped in memory (RVA offsets from base)
    std::uint64_t pointers = 0;          // base address that embedded pointers count from (== base in a live module)
    Section text, rdata, data;
    std::uint32_t import_rva = 0, import_size = 0;
};

struct VtableRva {
    std::uint32_t rva = 0;  // 0: not found (RVA of slot 0)
    int count = 0;          // its functions (up to the first entry that is not code of the module)
};

inline Image image_of(const std::uint8_t* base, std::uint64_t pointers = 0) {
    Image m;
    if (!base) return m;
    const auto dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew <= 0) return m;
    const auto nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE || nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC) return m;
    m.base = base;
    m.pointers = pointers ? pointers : reinterpret_cast<std::uint64_t>(base);
    const IMAGE_SECTION_HEADER* s = IMAGE_FIRST_SECTION(nt);
    for (unsigned i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++s) {
        const auto name = reinterpret_cast<const char*>(s->Name);
        if (std::strncmp(name, ".text", IMAGE_SIZEOF_SHORT_NAME) == 0) m.text = {s->VirtualAddress, s->Misc.VirtualSize};
        else if (std::strncmp(name, ".rdata", IMAGE_SIZEOF_SHORT_NAME) == 0) m.rdata = {s->VirtualAddress, s->Misc.VirtualSize};
        else if (std::strncmp(name, ".data", IMAGE_SIZEOF_SHORT_NAME) == 0) m.data = {s->VirtualAddress, s->Misc.VirtualSize};
    }
    const IMAGE_DATA_DIRECTORY& imp = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    m.import_rva = imp.VirtualAddress;
    m.import_size = imp.Size;
    return m;
}

// decorated: the type's name as the compiler records it, e.g. ".?AVCRender@@". The primary table (the one at offset 0 of
// the object). Works on a live module, a read-only SEC_IMAGE_NO_EXECUTE mapping, or a synthetic test image.
inline VtableRva find_vtable(const Image& m, const char* decorated) {
    if (!m.base || !m.rdata.size || !m.data.size || !m.text.size || !decorated || !*decorated) return {};
    const std::size_t length = std::strlen(decorated) + 1;
    // The type descriptor: two pointers, then the name.
    std::uint32_t type = 0;
    for (const Section s : {m.data, m.rdata}) {
        const std::uint32_t end = s.rva + s.size;
        for (std::uint32_t r = s.rva; !type && r + 16 + length <= end; r += 8)
            if (std::memcmp(m.base + r + 16, decorated, length) == 0) type = r;
        if (type) break;
    }
    if (!type) return {};
    // The complete object locator of that type at offset 0: signature 1, offset, cdOffset, type, class, itself.
    std::uint32_t locator = 0;
    const std::uint32_t rdata_end = m.rdata.rva + m.rdata.size;
    for (std::uint32_t r = m.rdata.rva; r + 24 <= rdata_end; r += 4) {
        std::uint32_t w[6];
        std::memcpy(w, m.base + r, sizeof(w));
        if (w[0] == 1 && w[1] == 0 && w[3] == type && w[5] == r) { locator = r; break; }
    }
    if (!locator) return {};
    // The table: the pointer to the locator, then the functions.
    const std::uint64_t want = m.pointers + locator;
    for (std::uint32_t r = m.rdata.rva; r + 16 <= rdata_end; r += 8) {
        std::uint64_t p = 0;
        std::memcpy(&p, m.base + r, sizeof(p));
        if (p != want) continue;
        VtableRva v;
        v.rva = r + 8;
        while (v.rva + std::uint32_t(v.count + 1) * 8 <= rdata_end) {
            std::uint64_t fn = 0;
            std::memcpy(&fn, m.base + v.rva + std::size_t(v.count) * 8, sizeof(fn));
            if (fn < m.pointers || !m.text.holds(fn - m.pointers)) break;
            ++v.count;
        }
        return v;
    }
    return {};
}

inline Vtable find_vtable(HMODULE module, const char* decorated) {
    const auto base = reinterpret_cast<const std::uint8_t*>(module);
    const VtableRva vr = find_vtable(image_of(base), decorated);
    if (!vr.rva) return {};
    return {reinterpret_cast<void**>(const_cast<std::uint8_t*>(base + vr.rva)), vr.count};
}

// The length of the function that starts at `code`, as the exception table records it (0: none, or `code` is inside one).
inline std::uint32_t function_length(const void* code) {
    DWORD64 image = 0;
    const PRUNTIME_FUNCTION f = RtlLookupFunctionEntry(reinterpret_cast<DWORD64>(code), &image, nullptr);
    if (!f || image + f->BeginAddress != reinterpret_cast<DWORD64>(code)) return 0;
    return f->EndAddress - f->BeginAddress;
}

}  // namespace fw::adapters::rtti
