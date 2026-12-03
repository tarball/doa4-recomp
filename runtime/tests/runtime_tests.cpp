// Runtime unit tests: page heap bookkeeping and the memory exports called the way recompiled code calls them.
#include "audio/xma.h"
#include "config.h"
#include "disc_image.h"
#include "gpu/d3d12/texture_cache.h"
#include "gpu/shader/hlsl.h"
#include "gpu/shader/shader.h"
#include "guest_abi.h"
#include "guest_memory.h"
#include "imports.h"
#include "kernel/module.h"
#include "kernel/objects.h"
#include "kernel/status.h"
#include "kernel/threads.h"
#include "module/crt_exports.h"
#include "netplay/frame.h"
#include "netplay/protocol.h"
#include "netplay/replay.h"
#include "netplay/session.h"
#include "netplay/session_testing.h"
#include "page_heap.h"
#include "settings.h"
#include "keyboard.h"
#include "settings_file.h"
#include "swimsuit/breasts.h"
#include "swimsuit/highlights.h"
#include "swimsuit/swimsuits.h"
#include "swimsuit/tnmodel.h"
#include "util/image.h"
#include "version_patch.h"
#include "vfs/iso_device.h"
#include "vfs/vfs.h"
#include "xam/achievement_file.h"
#include "xam/achievements.h"
#include "xam/spa.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <csetjmp>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <thread>
#include <vector>

#include <windows.h>
#include <winioctl.h>
#include <d3dcompiler.h>
#include <dxgi1_4.h>

static int g_checks = 0;
static int g_failures = 0;

#define CHECK(cond, ...)                                    \
    do                                                      \
    {                                                       \
        g_checks++;                                         \
        if (!(cond))                                        \
        {                                                   \
            g_failures++;                                   \
            printf("FAIL %s:%d: %s", __func__, __LINE__, #cond); \
            printf(" | " __VA_ARGS__);                      \
            printf("\n");                                   \
        }                                                   \
    } while (0)

// ---------------------------------------------------------------------------------------------
// PageHeap

static void test_heap_alloc_alignment_and_order()
{
    PageHeap heap(0x40000000, 0x01000000, 0x10000); // 16 MB of 64 KB pages
    const uint32_t a = heap.Alloc(0x10000, 0, true, 4, false);
    const uint32_t b = heap.Alloc(0x18000, 0, true, 4, false); // rounds up to 2 pages
    CHECK(a == 0x40000000, "a=%08X", a);
    CHECK(b == 0x40010000, "b=%08X", b);
    const uint32_t c = heap.Alloc(0x10000, 0x100000, true, 4, false); // 1 MB alignment
    CHECK(c == 0x40100000, "c=%08X", c);
    const uint32_t top = heap.Alloc(0x20000, 0, true, 4, true);
    CHECK(top == 0x40FE0000, "top=%08X", top);
    const uint32_t top2 = heap.Alloc(0x10000, 0x100000, true, 4, true);
    CHECK(top2 == 0x40F00000, "top2=%08X", top2);
}

static void test_heap_range_and_exhaustion()
{
    PageHeap heap(0x70000000, 0x00100000, 0x10000); // 16 pages
    const uint32_t a = heap.AllocRange(0x70080000, 0x700A0000, 0x20000, 0, true, 4, true);
    CHECK(a == 0x70080000, "a=%08X", a);
    CHECK(heap.AllocRange(0x70080000, 0x700A0000, 0x10000, 0, true, 4, false) == 0, "range is full");
    CHECK(heap.Alloc(0x00100000, 0, true, 4, false) == 0, "whole heap no longer fits");
    CHECK(heap.Alloc(0x80000, 0, true, 4, false) == 0x70000000, "bottom half fits");
    CHECK(heap.Alloc(0x60000, 0, true, 4, true) == 0x700A0000, "top 6 pages fit");
    CHECK(heap.Alloc(0x10000, 0, true, 4, false) == 0, "heap exhausted");
}

static void test_heap_fixed_commit_release()
{
    PageHeap heap(0x00000000, 0x00100000, 0x1000);
    CHECK(!heap.AllocFixed(0x10000, 0x3000, false, true, 4), "commit without reserve on free pages fails");
    CHECK(heap.AllocFixed(0x10000, 0x3000, true, false, 4), "reserve");
    CHECK(heap.QueryProtect(0x10000) == 0, "reserved pages have no protection");
    CHECK(!heap.AllocFixed(0x10000, 0x1000, true, false, 4), "can't reserve twice");
    CHECK(heap.AllocFixed(0x11000, 0x1000, false, true, 2), "commit inside reservation");
    CHECK(heap.QueryProtect(0x11000) == 2, "committed page protect");
    CHECK(!heap.AllocFixed(0x12000, 0x2000, false, true, 4), "commit spilling past reservation fails");

    PageHeap::RegionInfo info{};
    CHECK(heap.QueryRegion(0x10000, info), "query");
    CHECK(info.baseAddress == 0x10000 && info.regionSize == 0x1000 && info.state == PageHeap::State::Reserved, "first page: %08X %X", info.baseAddress, info.regionSize);
    CHECK(heap.QueryRegion(0x11800, info) && info.baseAddress == 0x11000 && info.state == PageHeap::State::Committed && info.allocationBase == 0x10000,
        "committed page region base=%08X alloc=%08X", info.baseAddress, info.allocationBase);
    CHECK(heap.QueryRegion(0x13000, info) && info.state == PageHeap::State::Free && info.allocationBase == 0 && info.regionSize == 0xED000,
        "free run size=%X", info.regionSize);

    CHECK(!heap.Release(0x11000), "release needs the region base");
    uint32_t released = 0;
    CHECK(heap.Release(0x10000, &released) && released == 0x3000, "released=%X", released);
    CHECK(heap.QueryRegion(0x10000, info) && info.state == PageHeap::State::Free, "free after release");
}

static void test_heap_decommit_and_protect()
{
    PageHeap heap(0x00000000, 0x00010000, 0x1000);
    const uint32_t a = heap.Alloc(0x4000, 0, true, 4, false);
    CHECK(heap.Decommit(a + 0x1000, 0x1000), "decommit one page");
    CHECK(heap.QueryProtect(a + 0x1000) == 0 && heap.QueryProtect(a) == 4, "only that page decommitted");
    CHECK(!heap.Protect(a, 0x4000, 2), "can't protect a reserved page");
    CHECK(heap.Protect(a + 0x2000, 0x2000, 2) && heap.QueryProtect(a + 0x3000) == 2, "protect committed pages");
}

static void test_heap_top_of_address_space()
{
    // Heaps near the top of the address space; make sure 64-bit math handles them.
    PageHeap heap(0xF0000000, 0x0FD00000, 0x1000);
    const uint32_t a = heap.Alloc(0x1000, 0, true, 4, true);
    CHECK(a == 0xFFCFF000, "a=%08X", a);
    PageHeap full(0xFFFF0000, 0x10000, 0x1000);
    CHECK(full.Alloc(0x10000, 0, true, 4, false) == 0xFFFF0000, "heap ending exactly at 4 GB");
}

// ---------------------------------------------------------------------------------------------
// Exports, called through the generated-code ABI.

// Exports DOA4 doesn't import (DOAX2's), which the generated code doesn't declare.
PPC_EXTERN_FUNC(__imp__KeInitializeSemaphore);
PPC_EXTERN_FUNC(__imp__KeReleaseSemaphore);
PPC_EXTERN_FUNC(__imp__NtCreateSemaphore);
PPC_EXTERN_FUNC(__imp__NtReleaseSemaphore);
PPC_EXTERN_FUNC(__imp__KeWaitForMultipleObjects);
PPC_EXTERN_FUNC(__imp__KeResumeThread);
PPC_EXTERN_FUNC(__imp__XamCreateEnumeratorHandle);
PPC_EXTERN_FUNC(__imp__XamGetPrivateEnumStructureFromHandle);
PPC_EXTERN_FUNC(__imp__XexGetModuleHandle);
PPC_EXTERN_FUNC(__imp__XexGetProcedureAddress);

// A guest stack for calls with more than eight arguments.
static uint32_t ArgumentStack()
{
    static uint32_t stack = guest::SystemAlloc(0x1000);
    return stack;
}

struct Call
{
    std::unique_ptr<PPCContext> ctx = [] {
        auto context = std::make_unique<PPCContext>();
        context->fpscr.loadFromHost();
        return context;
    }();

    template <typename... Args>
    uint32_t operator()(PPCFunc* function, Args... args)
    {
        const uint64_t values[] = { uint64_t(args)... };
        PPCRegister* regs[] = { &ctx->r3, &ctx->r4, &ctx->r5, &ctx->r6, &ctx->r7, &ctx->r8, &ctx->r9, &ctx->r10 };
        for (size_t i = 0; i < sizeof...(Args) && i < 8; i++)
            regs[i]->u64 = values[i];
        // Later arguments go in the caller's parameter save area: 8-byte slots from r1 + 0x50, the value in the low word.
        if constexpr (sizeof...(Args) > 8)
        {
            ctx->r1.u64 = ArgumentStack() + 0x800;
            for (size_t i = 8; i < sizeof...(Args); i++)
                guest::StoreU32(uint32_t(ctx->r1.u32 + 0x54 + (i - 8) * 8), uint32_t(values[i]));
        }
        function(*ctx, guest::g_base);
        return ctx->r3.u32;
    }
};

// Scratch guest memory for in/out arguments.
static uint32_t Scratch()
{
    static uint32_t scratch = guest::SystemAlloc(0x1000);
    return scratch;
}

static void test_nt_allocate_and_free()
{
    Call call;
    const uint32_t basePtr = Scratch(), sizePtr = Scratch() + 4;

    guest::StoreU32(basePtr, 0);
    guest::StoreU32(sizePtr, 0x1801);
    uint32_t result = call(__imp__NtAllocateVirtualMemory, basePtr, sizePtr, 0x3000 /* reserve|commit */, 4, 0);
    const uint32_t address = guest::LoadU32(basePtr);
    CHECK(result == status::kSuccess, "status=%08X", result);
    CHECK(address >= 0x10000 && address < 0x40000000 && address % 0x1000 == 0, "4 KB heap address %08X", address);
    // From the top of the heap: DOA4 relocates files loaded there, which only works above their offsets.
    CHECK(address >= 0x30000000, "4 KB pages are allocated top-down: %08X", address);
    CHECK(guest::LoadU32(sizePtr) == 0x2000, "size rounded to pages: %X", guest::LoadU32(sizePtr));
    CHECK(guest::ToHost(address)[0x1FFF] == 0, "zeroed");

    // Query
    const uint32_t infoPtr = Scratch() + 0x100;
    result = call(__imp__NtQueryVirtualMemory, address + 0x1000, infoPtr, 0);
    CHECK(result == status::kSuccess, "query status=%08X", result);
    CHECK(guest::LoadU32(infoPtr + 0) == address + 0x1000, "BaseAddress %08X", guest::LoadU32(infoPtr));
    CHECK(guest::LoadU32(infoPtr + 4) == address, "AllocationBase");
    CHECK(guest::LoadU32(infoPtr + 12) == 0x1000, "RegionSize %X", guest::LoadU32(infoPtr + 12));
    CHECK(guest::LoadU32(infoPtr + 16) == 0x1000, "State MEM_COMMIT");
    CHECK(guest::LoadU32(infoPtr + 20) == 4, "Protect");

    // Release
    guest::StoreU32(sizePtr, 0);
    result = call(__imp__NtFreeVirtualMemory, basePtr, sizePtr, 0x8000 /* release */, 0);
    CHECK(result == status::kSuccess && guest::LoadU32(sizePtr) == 0x2000, "release status=%08X size=%X", result, guest::LoadU32(sizePtr));
    CHECK(call(__imp__NtFreeVirtualMemory, basePtr, sizePtr, 0x8000, 0) == status::kMemoryNotAllocated, "double free fails");
}

static void test_nt_allocate_large_pages_and_fixed()
{
    Call call;
    const uint32_t basePtr = Scratch(), sizePtr = Scratch() + 4;

    guest::StoreU32(basePtr, 0);
    guest::StoreU32(sizePtr, 0x10000);
    uint32_t result = call(__imp__NtAllocateVirtualMemory, basePtr, sizePtr, 0x20002000 /* large pages, reserve */, 4, 0);
    const uint32_t address = guest::LoadU32(basePtr);
    CHECK(result == status::kSuccess && address >= 0x40000000 && address < 0x7F000000 && address % 0x10000 == 0, "large-page reserve at %08X", address);
    CHECK(call(__imp__MmQueryAddressProtect, address) == 0, "reserved, not committed");

    // Commit the reservation in place.
    guest::StoreU32(basePtr, address + 0x10);
    guest::StoreU32(sizePtr, 0x100);
    result = call(__imp__NtAllocateVirtualMemory, basePtr, sizePtr, 0x20001000 /* large pages, commit */, 4, 0);
    CHECK(result == status::kSuccess && guest::LoadU32(basePtr) == address && guest::LoadU32(sizePtr) == 0x10000,
        "commit in place: %08X %X", guest::LoadU32(basePtr), guest::LoadU32(sizePtr));
    CHECK(call(__imp__MmQueryAddressProtect, address + 0x8000) == 4, "now committed");

    // Committing outside any reservation fails.
    guest::StoreU32(basePtr, 0x3F000000);
    guest::StoreU32(sizePtr, 0x1000);
    CHECK(call(__imp__NtAllocateVirtualMemory, basePtr, sizePtr, 0x1000, 4, 0) == status::kNoMemory, "commit of free pages without reserve");

    CHECK(call(__imp__NtAllocateVirtualMemory, basePtr, sizePtr, 0x4000 /* decommit isn't an allocation type */, 4, 0) == status::kInvalidParameter, "bad type");

    // A 4 KB request at an address in the 64 KB heap is refused.
    guest::StoreU32(basePtr, 0x50000000);
    CHECK(call(__imp__NtAllocateVirtualMemory, basePtr, sizePtr, 0x3000, 4, 0) == status::kAccessDenied, "page size mismatch");
}

static void test_physical_memory()
{
    Call call;
    // 64 KB pages (A0000000 view), 1 MB, 64 KB aligned.
    const uint32_t a = call(__imp__MmAllocatePhysicalMemoryEx, 0, 0x100000, 0x20000004, 0, 0xFFFFFFFF, 0);
    CHECK(a >= 0xA0000000 && a < 0xC0000000 && a % 0x10000 == 0, "A0 view: %08X", a);
    CHECK(call(__imp__MmGetPhysicalAddress, a) == a - 0xA0000000, "physical of A0 address");

    // 4 KB pages come from the A0000000 view too (on hardware, the E0000000 view) and never overlap
    // its other physical ranges.
    const uint32_t e = call(__imp__MmAllocatePhysicalMemoryEx, 0, 0x2000, 4, 0, 0xFFFFFFFF, 0);
    const uint32_t ePhys = call(__imp__MmGetPhysicalAddress, e);
    CHECK(e >= 0xA0000000 && e < 0xC0000000 && ePhys == e - 0xA0000000, "4 KB pages: %08X phys %08X", e, ePhys);
    const uint32_t aPhys = a - 0xA0000000;
    CHECK(ePhys + 0x2000 <= aPhys || ePhys >= aPhys + 0x100000, "physical ranges overlap: A %08X 4 KB %08X", aPhys, ePhys);

    // They're 4 KB granular: sixteen fit in a 64 KB physical window.
    uint32_t pages[16];
    bool allFit = true;
    for (uint32_t& page : pages)
    {
        page = call(__imp__MmAllocatePhysicalMemoryEx, 0, 0x1000, 4, 0x03000000, 0x0300FFFF, 0);
        allFit = allFit && page != 0;
    }
    CHECK(allFit, "sixteen 4 KB pages in 64 KB");
    for (const uint32_t page : pages)
        call(__imp__MmFreePhysicalMemory, 0, page);

    // Every view of a physical page is the same memory: D3D reads and patches vertex shaders through
    // C0000000 addresses of 4 KB-page allocations.
    guest::StoreU32(guest::kSharedViewC + ePhys + 0x10, 0x12345678);
    CHECK(guest::LoadU32(e + 0x10) == 0x12345678, "C0 alias of a 4 KB page: %08X", guest::LoadU32(e + 0x10));
    MEMORY_BASIC_INFORMATION memory{};
    CHECK(VirtualQuery(guest::ToHost(guest::kViewE), &memory, sizeof(memory)) && memory.State == MEM_RESERVE, "E0000000 isn't mapped: %lX",
        memory.State);

    // Constrained physical range.
    const uint32_t low = call(__imp__MmAllocatePhysicalMemoryEx, 0, 0x1000, 4, 0x01000000, 0x01FFFFFF, 0x10000);
    const uint32_t lowPhys = call(__imp__MmGetPhysicalAddress, low);
    CHECK(low != 0 && lowPhys >= 0x01000000 && lowPhys + 0x1000 <= 0x02000000 && lowPhys % 0x10000 == 0, "constrained: phys %08X", lowPhys);

    // 16 MB pages.
    const uint32_t c = call(__imp__MmAllocatePhysicalMemoryEx, 0, 0x100, 0x80000004, 0, 0xFFFFFFFF, 0);
    CHECK(c >= 0xC0000000 && c < 0xE0000000 && c % 0x1000000 == 0, "C0 view: %08X", c);

    CHECK(call(__imp__MmAllocatePhysicalMemoryEx, 0, 0x1000, 0x01 /* no access */, 0, 0xFFFFFFFF, 0) == 0, "needs a readable protection");

    call(__imp__MmFreePhysicalMemory, 0, a);
    const uint32_t again = call(__imp__MmAllocatePhysicalMemoryEx, 0, 0x100000, 0x20000004, 0, 0xFFFFFFFF, 0);
    CHECK(again == a, "freed physical range is reused (top-down): %08X vs %08X", again, a);

    // The GPU sees physical memory through the A0000000 view.
    CHECK(guest::PhysicalToGuest(ePhys) == e, "4 KB page from the GPU: %08X", guest::PhysicalToGuest(ePhys));
    CHECK(guest::PhysicalToGuest(aPhys) == a, "A0 page from the GPU: %08X", guest::PhysicalToGuest(aPhys));

    // NtFreeVirtualMemory can't release physical memory (DOA4 tries, then keeps using it).
    const uint32_t basePtr = Scratch(), sizePtr = Scratch() + 4;
    guest::StoreU32(basePtr, e);
    guest::StoreU32(sizePtr, 0);
    CHECK(call(__imp__NtFreeVirtualMemory, basePtr, sizePtr, 0x8000, 0) == status::kMemoryNotAllocated, "NtFreeVirtualMemory of physical memory");
    CHECK(call(__imp__MmQueryAddressProtect, e) == 4, "still allocated after NtFreeVirtualMemory");
    call(__imp__MmFreePhysicalMemory, 0, e);
    CHECK(call(__imp__MmQueryAddressProtect, e) == 0, "freed by MmFreePhysicalMemory");
}

static void test_xam_alloc()
{
    Call call;
    const uint32_t out = Scratch() + 8;
    CHECK(call(__imp__XamAlloc, 0, 0x30, out) == xerror::kSuccess && guest::LoadU32(out) != 0, "XamAlloc");
    const uint32_t p = guest::LoadU32(out);
    CHECK(call(__imp__XamFree, p) == xerror::kSuccess, "XamFree");
    CHECK(call(__imp__XamAlloc, 0x00100000, 0x30, out) == xerror::kSuccess && guest::LoadU32(out) >= 0xA0000000 && guest::LoadU32(out) < 0xC0000000,
        "physical XamAlloc: %08X", guest::LoadU32(out));
}

// ---------------------------------------------------------------------------------------------
// Kernel basics

static uint32_t StoreAnsi(uint32_t address, const char* text)
{
    memcpy(guest::ToHost(address), text, strlen(text) + 1);
    return address;
}

static void test_strings()
{
    Call call;
    const uint32_t text = StoreAnsi(Scratch() + 0x200, "hello");
    const uint32_t ansi = Scratch() + 0x300;
    call(__imp__RtlInitAnsiString, ansi, text);
    CHECK(guest::LoadU32(ansi) == 0x00050006 && guest::LoadU32(ansi + 4) == text, "ANSI_STRING %08X %08X", guest::LoadU32(ansi), guest::LoadU32(ansi + 4));

    // Unicode "Hi!" (big-endian UTF-16) to ANSI with allocation.
    const uint32_t wide = Scratch() + 0x400;
    const uint16_t chars[] = { 'H', 'i', '!', 0 };
    for (int i = 0; i < 4; i++)
        *guest::Translate<be<uint16_t>>(wide + i * 2) = chars[i];
    const uint32_t unicode = Scratch() + 0x500;
    call(__imp__RtlInitUnicodeString, unicode, wide);
    CHECK(guest::LoadU32(unicode) == 0x00060008, "UNICODE_STRING lengths %08X", guest::LoadU32(unicode));
    CHECK(call(__imp__RtlUnicodeStringToAnsiString, ansi, unicode, 1) == status::kSuccess, "convert");
    const char* converted = guest::Translate<char>(guest::LoadU32(ansi + 4));
    CHECK(converted && strcmp(converted, "Hi!") == 0 && guest::LoadU32(ansi) >> 16 == 3, "converted '%s'", converted ? converted : "(null)");
    call(__imp__RtlFreeAnsiString, ansi);
    CHECK(guest::LoadU32(ansi + 4) == 0, "freed buffer cleared");
}

// vswprintf keeps UTF-16 outside ASCII, in the format (DOAX2 formats its money after its own currency sign), in wide
// %s strings and in %c, and still formats numbers and narrow (%hs) strings.
static void test_wide_printf()
{
    Call call;
    const uint32_t memory = guest::SystemAlloc(0x400);
    const auto storeWide = [](uint32_t address, const std::u16string& text) {
        for (size_t i = 0; i <= text.size(); i++)
            *guest::Translate<be<uint16_t>>(address + uint32_t(i) * 2) = i < text.size() ? uint16_t(text[i]) : 0;
        return address;
    };
    const uint32_t format = storeWide(memory, u"%d %s|%hs|%c|%5d");
    const uint32_t wideArgument = storeWide(memory + 0x80, u"Zéro");
    const uint32_t narrowArgument = StoreAnsi(memory + 0xC0, "abc");
    const uint32_t arguments = memory + 0x100, out = memory + 0x200;
    const uint64_t slots[] = { 300000, wideArgument, narrowArgument, 0x3042, 42 };
    for (size_t i = 0; i < std::size(slots); i++)
        *guest::Translate<be<uint64_t>>(arguments + uint32_t(i) * 8) = slots[i];
    const uint32_t length = uint32_t(call(__imp__vswprintf, out, format, arguments));
    const std::u16string expected = u"" u"300000 Zéro|abc|あ|   42";
    std::u16string text;
    for (uint32_t i = 0; i < 64 && *guest::Translate<be<uint16_t>>(out + i * 2) != 0; i++)
        text.push_back(char16_t(uint16_t(*guest::Translate<be<uint16_t>>(out + i * 2))));
    CHECK(text == expected && length == expected.size(), "%zu units (returned %u), first %04X", text.size(), length, text.empty() ? 0u : uint32_t(text[0]));
}

static void test_time()
{
    Call call;
    const uint32_t time = Scratch() + 0x600, fields = Scratch() + 0x610, back = Scratch() + 0x620;
    *guest::Translate<be<uint64_t>>(time) = 0x01C60C7E21ECFDB0ull; // 2005-12-29 13:45:30.123 (Thursday)
    call(__imp__RtlTimeToTimeFields, time, fields);
    const auto* f = guest::Translate<be<uint16_t>>(fields);
    CHECK(f[0] == 2005 && f[1] == 12 && f[2] == 29 && f[3] == 13 && f[4] == 45 && f[5] == 30 && f[6] == 123 && f[7] == 4,
        "%u-%u-%u %u:%u:%u.%u wd%u", uint16_t(f[0]), uint16_t(f[1]), uint16_t(f[2]), uint16_t(f[3]), uint16_t(f[4]), uint16_t(f[5]), uint16_t(f[6]), uint16_t(f[7]));
    CHECK(call(__imp__RtlTimeFieldsToTime, fields, back) == 1 && *guest::Translate<be<uint64_t>>(back) == 0x01C60C7E21ECFDB0ull, "round trip");

    // KeQueryPerformanceFrequency returns a 64-bit value in r3.
    call(__imp__KeQueryPerformanceFrequency);
    CHECK(call.ctx->r3.u64 == 50000000, "frequency %llu", (unsigned long long)call.ctx->r3.u64);

    const uint64_t start = DOA4QueryTimeBase();
    Sleep(100);
    const uint64_t ticks = DOA4QueryTimeBase() - start;
    CHECK(ticks > 4500000 && ticks < 6500000, "100 ms at 50 MHz = %llu ticks", (unsigned long long)ticks);
}

static void test_memory_ulong()
{
    Call call;
    const uint32_t buffer = Scratch() + 0x700;
    call(__imp__RtlFillMemoryUlong, buffer, 16, 0xDEADBEEF);
    CHECK(guest::ToHost(buffer)[0] == 0xDE && guest::LoadU32(buffer + 12) == 0xDEADBEEF, "fill is big-endian");
    guest::StoreU32(buffer + 8, 0);
    CHECK(call(__imp__RtlCompareMemoryUlong, buffer, 16, 0xDEADBEEF) == 8, "matches until the first difference");
}

static void test_module()
{
    Call call;
    imports::ResolveSlots();
    if (!kernel::InitializeExecutableModule("private/default.xex", uint32_t(PPC_IMAGE_BASE), uint32_t(PPC_IMAGE_SIZE)))
    {
        printf("skipping module tests: private/default.xex not found (run from the repo root)\n");
        return;
    }

    const uint32_t handleVariable = imports::VariableAddress("XexExecutableModuleHandle");
    const uint32_t entry = guest::LoadU32(handleVariable);
    const uint32_t header = guest::LoadU32(entry + 0x58);
    CHECK(header == kernel::ExecutableXexHeader() && guest::LoadU32(header) == 0x58455832, "handle -> entry -> XEX2 header");
    CHECK(guest::LoadU32(entry + 0x3C) == 0x827929B0, "entry point in loader entry");

    CHECK(call(__imp__RtlImageXexHeaderField, header, 0x00010100) == 0x827929B0, "inline value (entry point)");
    const uint32_t execution = call(__imp__RtlImageXexHeaderField, header, 0x00040006);
    CHECK(execution && guest::LoadU32(execution + 12) == 0x544307D1, "execution info -> title id %08X", execution ? guest::LoadU32(execution + 12) : 0);
    CHECK(call(__imp__RtlImageXexHeaderField, header, 0x00020401) == 0, "absent header (default heap size)");

    CHECK(call(__imp__XexCheckExecutablePrivilege, 9) == 1, "system flags 0x200 -> privilege 9");
    CHECK(call(__imp__XexCheckExecutablePrivilege, 6) == 0, "privilege 6 not set");
}

// ---------------------------------------------------------------------------------------------
// Synchronization and threads. Host functions registered in the lookup table act as guest code.

static constexpr uint32_t kFakeCode = uint32_t(PPC_CODE_BASE); // inside PPC_CODE range, so the lookup table covers it

static uint32_t RegisterGuestFunction(uint32_t index, PPCFunc* function)
{
    const uint32_t address = kFakeCode + index * 4;
    PPC_LOOKUP_FUNC(guest::g_base, address) = function;
    return address;
}

static constexpr int64_t kNoWait = 0;

static uint32_t TimeoutPtr(int64_t value)
{
    const uint32_t address = Scratch() + 0x800;
    *guest::Translate<be<int64_t>>(address) = value;
    return address;
}

static void test_events()
{
    Call call;
    const uint32_t out = Scratch() + 0x810;
    CHECK(call(__imp__NtCreateEvent, out, 0, 1 /* synchronization */, 0) == status::kSuccess, "create sync event");
    const uint32_t sync = guest::LoadU32(out);
    CHECK(call(__imp__NtCreateEvent, out, 0, 0 /* notification */, 1) == status::kSuccess, "create notification event");
    const uint32_t manual = guest::LoadU32(out);

    CHECK(call(__imp__NtWaitForSingleObjectEx, sync, 0, 0, TimeoutPtr(kNoWait)) == status::kTimeout, "unsignaled poll times out");
    call(__imp__NtSetEvent, sync, 0);
    CHECK(call(__imp__NtWaitForSingleObjectEx, sync, 0, 0, TimeoutPtr(kNoWait)) == status::kSuccess, "signaled");
    CHECK(call(__imp__NtWaitForSingleObjectEx, sync, 0, 0, TimeoutPtr(kNoWait)) == status::kTimeout, "auto-reset after one wait");

    CHECK(call(__imp__NtWaitForSingleObjectEx, manual, 0, 0, TimeoutPtr(kNoWait)) == status::kSuccess &&
          call(__imp__NtWaitForSingleObjectEx, manual, 0, 0, TimeoutPtr(kNoWait)) == status::kSuccess, "manual reset stays signaled");

    // Wait any returns the index of the first signaled object; wait all needs every one.
    const uint32_t handles = Scratch() + 0x820;
    guest::StoreU32(handles, sync);
    guest::StoreU32(handles + 4, manual);
    CHECK(call(__imp__NtWaitForMultipleObjectsEx, 2, handles, 1, 0, 0, TimeoutPtr(kNoWait)) == status::kSuccess + 1, "wait any -> index 1");
    CHECK(call(__imp__NtWaitForMultipleObjectsEx, 2, handles, 0, 0, 0, TimeoutPtr(kNoWait)) == status::kTimeout, "wait all needs both");

    const auto start = GetTickCount64();
    CHECK(call(__imp__NtWaitForSingleObjectEx, sync, 0, 0, TimeoutPtr(-500000 /* 50 ms */)) == status::kTimeout, "relative timeout");
    const auto elapsed = GetTickCount64() - start;
    CHECK(elapsed >= 40 && elapsed < 500, "waited %llu ms", (unsigned long long)elapsed);

    CHECK(call(__imp__NtClose, sync) == status::kSuccess && call(__imp__NtClose, sync) == status::kInvalidHandle, "close once");
    call(__imp__NtClose, manual);
}

// Guest thread bodies.
static std::atomic<int> g_threadRuns{ 0 };

static void ThreadReturnsContextPlusOne(PPCContext& ctx, uint8_t*)
{
    g_threadRuns++;
    // r13 points at this thread's PCR, whose current-thread field is its KTHREAD.
    const uint32_t kthread = guest::LoadU32(ctx.r13.u32 + 0x100);
    guest::StoreU32(Scratch() + 0x900, kthread == kernel::CurrentKThread() ? 1 : 0);
    guest::StoreU32(Scratch() + 0x904, guest::LoadU32(kthread + 0x14C)); // thread id
    ctx.r3.u64 = ctx.r3.u64 + 1;
}

static void XapiStartupCallsStart(PPCContext& ctx, uint8_t* base)
{
    // xapiStartup(start, context): call start(context), then exit with its result.
    const uint32_t start = ctx.r3.u32;
    ctx.r3.u64 = ctx.r4.u64;
    (PPC_LOOKUP_FUNC(base, start))(ctx, base);
}

static void ThreadTerminatesEarly(PPCContext& ctx, uint8_t* base)
{
    ctx.r3.u64 = 0x1234;
    __imp__ExTerminateThread(ctx, base);
    ctx.r3.u64 = 0xBAD; // unreachable
}

static uint32_t g_section = 0, g_counter = 0;

static void ThreadIncrementsUnderLock(PPCContext& ctx, uint8_t* base)
{
    for (int i = 0; i < 50000; i++)
    {
        ctx.r3.u64 = g_section;
        __imp__RtlEnterCriticalSection(ctx, base);
        guest::StoreU32(g_counter, guest::LoadU32(g_counter) + 1); // non-atomic on purpose
        ctx.r3.u64 = g_section;
        __imp__RtlLeaveCriticalSection(ctx, base);
    }
    ctx.r3.u64 = 0;
}

static void ThreadUsesTls(PPCContext& ctx, uint8_t* base)
{
    const uint32_t slot = ctx.r3.u32;
    ctx.r3.u64 = slot;
    ctx.r4.u64 = 0x7777;
    __imp__KeTlsSetValue(ctx, base);
    ctx.r3.u64 = slot;
    __imp__KeTlsGetValue(ctx, base);
}

static uint32_t WaitForThread(Call& call, uint32_t handle)
{
    return call(__imp__NtWaitForSingleObjectEx, handle, 0, 0, TimeoutPtr(-50000000 /* 5 s */));
}

static uint32_t ThreadExitCode(uint32_t handle)
{
    auto thread = kernel::LookupHandleAs<kernel::GuestThread>(handle);
    return thread ? thread->ExitCode() : 0xFFFFFFFF;
}

static void test_threads()
{
    Call call;
    const uint32_t handlePtr = Scratch() + 0x830, idPtr = Scratch() + 0x834;
    const uint32_t body = RegisterGuestFunction(0, ThreadReturnsContextPlusOne);
    const uint32_t startup = RegisterGuestFunction(1, XapiStartupCallsStart);

    // Plain thread: start(context).
    CHECK(call(__imp__ExCreateThread, handlePtr, 0, idPtr, 0, body, 41, 0) == status::kSuccess, "create");
    uint32_t handle = guest::LoadU32(handlePtr);
    CHECK(WaitForThread(call, handle) == status::kSuccess, "thread handle signaled on exit");
    CHECK(ThreadExitCode(handle) == 42, "exit code %u", ThreadExitCode(handle));
    CHECK(guest::LoadU32(Scratch() + 0x900) == 1, "PCR current thread is the thread's KTHREAD");
    CHECK(guest::LoadU32(Scratch() + 0x904) == guest::LoadU32(idPtr), "KTHREAD thread id matches ExCreateThread's");
    call(__imp__NtClose, handle);

    // Through the XAPI startup routine, with an affinity byte in the flags.
    CHECK(call(__imp__ExCreateThread, handlePtr, 0x10000, idPtr, startup, body, 99, 0x04000000) == status::kSuccess, "create via startup");
    handle = guest::LoadU32(handlePtr);
    CHECK(WaitForThread(call, handle) == status::kSuccess && ThreadExitCode(handle) == 100, "startup path exit %u", ThreadExitCode(handle));
    call(__imp__NtClose, handle);

    // Created suspended: doesn't run until resumed.
    const int runsBefore = g_threadRuns;
    CHECK(call(__imp__ExCreateThread, handlePtr, 0, idPtr, 0, body, 1, kernel::kCreateSuspended) == status::kSuccess, "create suspended");
    handle = guest::LoadU32(handlePtr);
    Sleep(50);
    CHECK(g_threadRuns == runsBefore, "suspended thread didn't run");
    CHECK(call(__imp__NtWaitForSingleObjectEx, handle, 0, 0, TimeoutPtr(kNoWait)) == status::kTimeout, "not finished");
    const uint32_t countPtr = Scratch() + 0x838;
    CHECK(call(__imp__NtResumeThread, handle, countPtr) == status::kSuccess && guest::LoadU32(countPtr) == 1, "resume (previous count 1)");
    CHECK(WaitForThread(call, handle) == status::kSuccess && g_threadRuns == runsBefore + 1, "ran after resume");
    call(__imp__NtClose, handle);

    // The same through its KTHREAD.
    CHECK(call(__imp__ExCreateThread, handlePtr, 0, idPtr, 0, body, 1, kernel::kCreateSuspended) == status::kSuccess, "create suspended");
    handle = guest::LoadU32(handlePtr);
    CHECK(call(__imp__ObReferenceObjectByHandle, handle, 0, countPtr) == status::kSuccess, "KTHREAD of the handle");
    const uint32_t kthread = guest::LoadU32(countPtr);
    CHECK(call(__imp__KeResumeThread, kthread) == 1, "KeResumeThread: previous count 1");
    CHECK(WaitForThread(call, handle) == status::kSuccess && g_threadRuns == runsBefore + 2, "ran after KeResumeThread");
    call(__imp__ObDereferenceObject, kthread);
    call(__imp__NtClose, handle);

    // ExTerminateThread unwinds out of the thread with its exit code.
    const uint32_t terminator = RegisterGuestFunction(2, ThreadTerminatesEarly);
    call(__imp__ExCreateThread, handlePtr, 0, idPtr, 0, terminator, 0, 0);
    handle = guest::LoadU32(handlePtr);
    CHECK(WaitForThread(call, handle) == status::kSuccess && ThreadExitCode(handle) == 0x1234, "ExTerminateThread exit 0x%X", ThreadExitCode(handle));
    call(__imp__NtClose, handle);

    // TLS values are per thread.
    const uint32_t slot = call(__imp__KeTlsAlloc);
    CHECK(slot < kernel::kTlsSlotCount, "TLS slot %u", slot);
    call(__imp__KeTlsSetValue, slot, 0x1111);
    const uint32_t tlsBody = RegisterGuestFunction(3, ThreadUsesTls);
    call(__imp__ExCreateThread, handlePtr, 0, idPtr, 0, tlsBody, slot, 0);
    handle = guest::LoadU32(handlePtr);
    CHECK(WaitForThread(call, handle) == status::kSuccess && ThreadExitCode(handle) == 0x7777, "thread sees its own TLS value");
    CHECK(call(__imp__KeTlsGetValue, slot) == 0x1111, "caller's TLS value unchanged");
    call(__imp__KeTlsFree, slot);
    call(__imp__NtClose, handle);
}

static void test_critical_section_contention()
{
    Call call;
    g_section = guest::KernelAlloc(0x1C);
    g_counter = guest::KernelAlloc(4);
    call(__imp__RtlInitializeCriticalSection, g_section);
    CHECK(int32_t(guest::LoadU32(g_section + 0x10)) == -1, "lock count starts at -1");

    const uint32_t body = RegisterGuestFunction(4, ThreadIncrementsUnderLock);
    uint32_t handles[4];
    for (uint32_t& handle : handles)
    {
        call(__imp__ExCreateThread, Scratch() + 0x840, 0, 0, 0, body, 0, 0);
        handle = guest::LoadU32(Scratch() + 0x840);
    }
    for (uint32_t handle : handles)
    {
        CHECK(WaitForThread(call, handle) == status::kSuccess, "worker finished");
        call(__imp__NtClose, handle);
    }
    CHECK(guest::LoadU32(g_counter) == 4 * 50000, "counter %u (lost updates mean the lock failed)", guest::LoadU32(g_counter));
    CHECK(int32_t(guest::LoadU32(g_section + 0x10)) == -1 && guest::LoadU32(g_section + 0x18) == 0, "released: lock count -1, no owner");

    // Recursion on one thread.
    call(__imp__RtlEnterCriticalSection, g_section);
    call(__imp__RtlEnterCriticalSection, g_section);
    CHECK(int32_t(guest::LoadU32(g_section + 0x14)) == 2, "recursion count 2");
    call(__imp__RtlLeaveCriticalSection, g_section);
    call(__imp__RtlLeaveCriticalSection, g_section);
    CHECK(int32_t(guest::LoadU32(g_section + 0x10)) == -1, "fully released");
    CHECK(call(__imp__RtlTryEnterCriticalSection, g_section) == 1, "try-enter when free");
    call(__imp__RtlLeaveCriticalSection, g_section);
}

static uint32_t g_pulseEvent = 0;
static std::atomic<int> g_pulseWoken{ 0 };

static void ThreadWaitsForPulse(PPCContext& ctx, uint8_t* base)
{
    ctx.r3.u64 = g_pulseEvent;
    ctx.r4.u64 = 0;
    ctx.r5.u64 = 0;
    ctx.r6.u64 = TimeoutPtr(-20000000); // 2 s
    __imp__NtWaitForSingleObjectEx(ctx, base);
    if (ctx.r3.u32 == status::kSuccess)
        g_pulseWoken++;
}

// The runtime implements it, but games that don't import it (DOAX2) don't have it in the generated declarations.
PPC_EXTERN_FUNC(__imp__KeTryToAcquireSpinLockAtRaisedIrql);

static void test_pulse_and_spinlock()
{
    Call call;
    call(__imp__NtCreateEvent, Scratch() + 0x850, 0, 0 /* notification */, 0);
    g_pulseEvent = guest::LoadU32(Scratch() + 0x850);
    const uint32_t body = RegisterGuestFunction(5, ThreadWaitsForPulse);
    uint32_t handles[2];
    for (uint32_t& handle : handles)
    {
        call(__imp__ExCreateThread, Scratch() + 0x854, 0, 0, 0, body, 0, 0);
        handle = guest::LoadU32(Scratch() + 0x854);
    }
    Sleep(100); // let both start waiting
    call(__imp__NtPulseEvent, g_pulseEvent, 0);
    for (uint32_t handle : handles)
    {
        WaitForThread(call, handle);
        call(__imp__NtClose, handle);
    }
    CHECK(g_pulseWoken == 2, "pulse woke %d of 2 waiters", g_pulseWoken.load());
    CHECK(call(__imp__NtWaitForSingleObjectEx, g_pulseEvent, 0, 0, TimeoutPtr(kNoWait)) == status::kTimeout, "event non-signaled after pulse");
    call(__imp__NtClose, g_pulseEvent);

    const uint32_t lock = guest::KernelAlloc(4);
    const uint32_t irql = call(__imp__KfAcquireSpinLock, lock);
    CHECK(guest::LoadU32(lock) != 0, "spinlock held");
    CHECK(call(__imp__KeTryToAcquireSpinLockAtRaisedIrql, lock) == 0, "try-acquire fails while held");
    call(__imp__KfReleaseSpinLock, lock, irql);
    CHECK(guest::LoadU32(lock) == 0 && call(__imp__KeTryToAcquireSpinLockAtRaisedIrql, lock) == 1, "released and re-acquirable");
}

// A thread that suspends itself, as CRI's server thread does at the end of each pass (NtSuspendThread on itself), and one
// that resumes it, as CRI's vsync thread does at each vsync: a resume that comes as the thread suspends itself mustn't be
// lost. The suspending thread counts its rounds; the test resumes it as fast as it can until it has done them all.
PPC_EXTERN_FUNC(__imp__NtSuspendThread); // (not in the generated declarations of a game that doesn't import it)

static std::atomic<uint32_t> g_selfSuspensions{ 0 };
static std::atomic<bool> g_spinnerStop{ false };
static std::atomic<uint64_t> g_spins{ 0 };
static constexpr uint32_t kSelfSuspensionRounds = 20000;

static void ThreadSuspendsItself(PPCContext& ctx, uint8_t* base)
{
    for (uint32_t round = 0; round < kSelfSuspensionRounds; round++)
    {
        ctx.r3.u64 = kernel::kCurrentThreadHandle;
        ctx.r4.u64 = 0;
        __imp__NtSuspendThread(ctx, base);
        g_selfSuspensions++;
    }
}

static void ThreadSpins(PPCContext&, uint8_t*)
{
    while (!g_spinnerStop)
        g_spins++;
}

static void test_suspension()
{
    Call call;
    const uint32_t handlePtr = Scratch() + 0x860, countPtr = Scratch() + 0x864;
    const uint32_t body = RegisterGuestFunction(6, ThreadSuspendsItself);
    CHECK(call(__imp__ExCreateThread, handlePtr, 0, 0, 0, body, 0, 0) == status::kSuccess, "create the self-suspending thread");
    uint32_t handle = guest::LoadU32(handlePtr);
    // A resume lost as the thread suspends itself would leave it suspended for good, which the 10 s ends.
    uint32_t mostPrevious = 0;
    for (const uint64_t deadline = GetTickCount64() + 10000; g_selfSuspensions < kSelfSuspensionRounds && GetTickCount64() < deadline;)
    {
        call(__imp__NtResumeThread, handle, countPtr);
        mostPrevious = std::max(mostPrevious, guest::LoadU32(countPtr));
    }
    const uint32_t rounds = g_selfSuspensions;
    CHECK(rounds == kSelfSuspensionRounds, "the thread got through %u of its %u self-suspensions before a resume was lost", rounds,
        kSelfSuspensionRounds);
    CHECK(mostPrevious <= 1, "a resume found the suspend count at %u (at most 1: a resume of a running thread does nothing)", mostPrevious);
    if (rounds == kSelfSuspensionRounds)
        CHECK(WaitForThread(call, handle) == status::kSuccess, "the thread finished");
    call(__imp__NtClose, handle);

    // Another thread suspended and resumed: it stops, then goes on.
    const uint32_t spinner = RegisterGuestFunction(7, ThreadSpins);
    CHECK(call(__imp__ExCreateThread, handlePtr, 0, 0, 0, spinner, 0, 0) == status::kSuccess, "create the spinning thread");
    handle = guest::LoadU32(handlePtr);
    for (const uint64_t started = GetTickCount64() + 5000; g_spins == 0 && GetTickCount64() < started;)
        Sleep(1);
    CHECK(g_spins != 0, "the spinning thread runs");
    CHECK(call(__imp__NtSuspendThread, handle, countPtr) == status::kSuccess && guest::LoadU32(countPtr) == 0, "suspend (previous count 0)");
    CHECK(call(__imp__NtSuspendThread, handle, countPtr) == status::kSuccess && guest::LoadU32(countPtr) == 1, "suspend again (previous count 1)");
    Sleep(20);
    const uint64_t spinsSuspended = g_spins;
    Sleep(50);
    CHECK(g_spins == spinsSuspended, "the suspended thread stopped (%llu spins, then %llu)", (unsigned long long)spinsSuspended,
        (unsigned long long)g_spins.load());
    CHECK(call(__imp__NtResumeThread, handle, countPtr) == status::kSuccess && guest::LoadU32(countPtr) == 2, "resume (previous count 2)");
    Sleep(50);
    CHECK(g_spins == spinsSuspended, "still suspended at count 1");
    CHECK(call(__imp__NtResumeThread, handle, countPtr) == status::kSuccess && guest::LoadU32(countPtr) == 1, "resume (previous count 1)");
    const uint64_t deadline = GetTickCount64() + 5000;
    while (g_spins == spinsSuspended && GetTickCount64() < deadline)
        Sleep(1);
    CHECK(g_spins != spinsSuspended, "the resumed thread runs again");
    CHECK(call(__imp__NtResumeThread, handle, countPtr) == status::kSuccess && guest::LoadU32(countPtr) == 0, "resume of a running thread (previous count 0)");
    g_spinnerStop = true;
    CHECK(WaitForThread(call, handle) == status::kSuccess, "the spinning thread finished");
    call(__imp__NtClose, handle);
}

// Calls into guest code by address: only a function's start in the code finds a host function, whether the runtime
// calls (guest::LookupFunction) or the generated code (PPC_CALL_INDIRECT_FUNC, ppc_overrides.h, whose failures end the
// game). XenonRecomp's lookup alone reads outside its table for an address outside the code.
static void IndirectCallee(PPCContext& ctx, uint8_t*)
{
    ctx.r3.u64 = ctx.r3.u64 * 3;
}

static void test_function_lookup()
{
    const uint32_t function = RegisterGuestFunction(8, IndirectCallee);
    CHECK(guest::LookupFunction(function) == IndirectCallee, "a registered function's start");
    CHECK(guest::LookupFunction(function + 4) == nullptr, "a slot without a function");
    CHECK(guest::LookupFunction(function + 2) == nullptr && guest::LookupFunction(function + 1) == nullptr, "not a multiple of 4");
    CHECK(guest::LookupFunction(uint32_t(PPC_CODE_BASE) - 4) == nullptr, "below the code");
    CHECK(guest::LookupFunction(uint32_t(PPC_CODE_BASE + PPC_CODE_SIZE)) == nullptr, "past the code");
    CHECK(guest::LookupFunction(0) == nullptr && guest::LookupFunction(0xFFFFFFFC) == nullptr, "far outside");

    // As the generated code calls, with its ctx and base.
    PPCContext ctx{};
    uint8_t* base = guest::g_base;
    ctx.r3.u64 = 14;
    const uint32_t target = function;
    PPC_CALL_INDIRECT_FUNC(target);
    CHECK(ctx.r3.u64 == 42, "an indirect call reaches the function (r3 %llu)", (unsigned long long)ctx.r3.u64);
}

// The failures end the process, so each runs in one of its own (runtime_tests --indirect-call <hex address>, below main's
// tests): it has to end with the message naming the target, not call through a slot outside the table or a null one.
static void test_bad_indirect_calls()
{
    char executable[MAX_PATH];
    GetModuleFileNameA(nullptr, executable, MAX_PATH);
    _putenv_s(GAME_PREFIX "_HEADLESS", "1"); // no message box
    const uint32_t unregistered = uint32_t(PPC_CODE_BASE) + 0x100; // nothing registers functions in that process
    for (const uint32_t target : { uint32_t(PPC_CODE_BASE) - 4, unregistered, unregistered + 2, 0x8A000000u, 0u })
    {
        char command[MAX_PATH + 64];
        snprintf(command, sizeof(command), "\"%s\" --indirect-call %08X 2>&1", executable, target);
        FILE* child = _popen(command, "r");
        std::string output;
        char line[512];
        while (child && fgets(line, sizeof(line), child))
            output += line;
        const int status = child ? _pclose(child) : -1;
        char expected[64];
        snprintf(expected, sizeof(expected), "Invalid indirect call to 0x%08X", target);
        CHECK(status == 1 && output.find(expected) != std::string::npos, "%08X ends the process with its message (exit %d: %s)", target,
            status, output.c_str());
    }
}

// Semaphores: each wait takes one, releases can't pass the limit; by handle, and in guest memory (KSEMAPHORE) waited
// for together with an event.
static void test_semaphores()
{
    Call call;
    const uint32_t out = Scratch() + 0x860, previous = Scratch() + 0x864;
    CHECK(call(__imp__NtCreateSemaphore, out, 0, 1, 2) == status::kSuccess, "create (count 1, limit 2)");
    const uint32_t semaphore = guest::LoadU32(out);
    CHECK(call(__imp__NtWaitForSingleObjectEx, semaphore, 0, 0, TimeoutPtr(kNoWait)) == status::kSuccess, "takes the one");
    CHECK(call(__imp__NtWaitForSingleObjectEx, semaphore, 0, 0, TimeoutPtr(kNoWait)) == status::kTimeout, "none left");
    CHECK(call(__imp__NtReleaseSemaphore, semaphore, 2, previous) == status::kSuccess && guest::LoadU32(previous) == 0, "release 2 (previous 0)");
    CHECK(call(__imp__NtReleaseSemaphore, semaphore, 1, previous) == 0xC0000047, "past the limit");
    CHECK(call(__imp__NtWaitForSingleObjectEx, semaphore, 0, 0, TimeoutPtr(kNoWait)) == status::kSuccess &&
          call(__imp__NtWaitForSingleObjectEx, semaphore, 0, 0, TimeoutPtr(kNoWait)) == status::kSuccess &&
          call(__imp__NtWaitForSingleObjectEx, semaphore, 0, 0, TimeoutPtr(kNoWait)) == status::kTimeout, "two, then none");
    CHECK(call(__imp__NtCreateSemaphore, out, 0, 3, 2) == status::kInvalidParameter, "count above the limit");
    call(__imp__NtClose, semaphore);

    const uint32_t ksemaphore = guest::KernelAlloc(0x14);
    call(__imp__KeInitializeSemaphore, ksemaphore, 0, 5);
    CHECK(guest::ToHost(ksemaphore)[0] == 5 && guest::LoadU32(ksemaphore + 4) == 0 && guest::LoadU32(ksemaphore + 0x10) == 5, "type 5, count 0, limit 5");
    call(__imp__NtCreateEvent, out, 0, 0 /* notification */, 1);
    const uint32_t event = guest::LoadU32(out);
    CHECK(call(__imp__ObReferenceObjectByHandle, event, 0, out) == status::kSuccess, "event's KEVENT");
    const uint32_t objects = Scratch() + 0x870;
    guest::StoreU32(objects, ksemaphore);
    guest::StoreU32(objects + 4, guest::LoadU32(out));
    // KeWaitForMultipleObjects(count, objects, waitType (0 all, 1 any), reason, mode, alertable, timeout, wait blocks).
    CHECK(call(__imp__KeWaitForMultipleObjects, 2, objects, 1, 0, 0, 0, TimeoutPtr(kNoWait), 0) == status::kSuccess + 1, "any: the event");
    CHECK(call(__imp__KeWaitForMultipleObjects, 2, objects, 0, 0, 0, 0, TimeoutPtr(kNoWait), 0) == status::kTimeout, "all: needs the semaphore");
    CHECK(int32_t(call(__imp__KeReleaseSemaphore, ksemaphore, 0, 3, 0)) == 0, "KeReleaseSemaphore returns the previous count");
    CHECK(call(__imp__KeWaitForMultipleObjects, 2, objects, 0, 0, 0, 0, TimeoutPtr(kNoWait), 0) == status::kSuccess, "all");
    CHECK(guest::LoadU32(ksemaphore + 4) == 2, "the wait took one of 3");
    CHECK(int32_t(call(__imp__KeReleaseSemaphore, ksemaphore, 0, 4, 0)) == 2 && guest::LoadU32(ksemaphore + 4) == 2, "past the limit: unchanged");
    call(__imp__ObDereferenceObject, guest::LoadU32(objects + 4));
    call(__imp__NtClose, event);
}

// Hard disk partitions: the partition itself (named without a trailing backslash) is its raw sectors, which read back
// what was written and zeros elsewhere and answer the disk queries; a FATX superblock written there sets the cluster
// size its file system reports; and an STFS device over it (XAPI's cache:) is its file system under another name.
static void test_hard_disk_partition()
{
    const std::string folder = "build/test_hdd";
    std::error_code error;
    std::filesystem::remove_all(folder, error);
    vfs::Mount("\\Device\\Harddisk0\\TestCache", vfs::OpenHardDiskPartition("test cache", folder + "/TestCache", folder + "/TestCache.raw", { 0x80000, 0x80000000 }));
    vfs::Mount("\\Device\\Harddisk0\\TestDisk", vfs::OpenHardDiskPartition("test disk", "", folder + "/TestDisk.raw", { 0, 20ull << 30 }));

    Call call;
    const uint32_t base = Scratch() + 0xA00;
    const uint32_t name = base, attributes = base + 0x10, iosb = base + 0x20, handlePtr = base + 0x28, offset = base + 0x30;
    const uint32_t text = base + 0x40, buffer = base + 0x100, stack = base + 0x200;
    // ANSI_STRING and OBJECT_ATTRIBUTES (root, name, attributes) for a path.
    const auto setName = [&](const char* path) {
        strcpy(reinterpret_cast<char*>(guest::ToHost(text)), path);
        *guest::Translate<be<uint16_t>>(name) = uint16_t(strlen(path));
        *guest::Translate<be<uint16_t>>(name + 2) = uint16_t(strlen(path) + 1);
        guest::StoreU32(name + 4, text);
        guest::StoreU32(attributes, 0);
        guest::StoreU32(attributes + 4, name);
        guest::StoreU32(attributes + 8, 0x40);
    };
    // NtOpenFile(&handle, access, attributes, iosb, share, options): the handle, or 0.
    const auto open = [&](const char* path, uint32_t options, uint32_t* result = nullptr) -> uint32_t {
        setName(path);
        const uint32_t status = call(__imp__NtOpenFile, handlePtr, 0xC0100000, attributes, iosb, 3, options);
        if (result)
            *result = status;
        return status == status::kSuccess ? guest::LoadU32(handlePtr) : 0;
    };
    const auto at = [&](uint64_t value) {
        *guest::Translate<be<uint64_t>>(offset) = value;
        return offset;
    };

    uint32_t raw = open("\\Device\\Harddisk0\\TestCache", 0x20);
    CHECK(raw != 0, "raw partition");
    memset(guest::ToHost(buffer), 0xCC, 16);
    CHECK(call(__imp__NtReadFile, raw, 0, 0, 0, iosb, buffer, 16, at(2048)) == status::kSuccess && guest::LoadU32(iosb + 4) == 16, "read");
    CHECK(guest::LoadU32(buffer) == 0 && guest::LoadU32(buffer + 12) == 0, "never written: zeros");
    memcpy(guest::ToHost(buffer), "Josh", 4);
    CHECK(call(__imp__NtWriteFile, raw, 0, 0, 0, iosb, buffer, 4, at(2048)) == status::kSuccess, "write");
    call(__imp__NtClose, raw);
    raw = open("\\Device\\Harddisk0\\TestCache", 0x20);
    memset(guest::ToHost(buffer), 0, 16);
    call(__imp__NtReadFile, raw, 0, 0, 0, iosb, buffer, 8, at(2046));
    CHECK(memcmp(guest::ToHost(buffer), "\0\0Josh\0\0", 8) == 0, "reads back what was written");

    // NtDeviceIoControlFile(handle, event, apc, apcContext, iosb, code, input, inputLength, output, outputLength): the
    // last two are on the stack.
    call.ctx->r1.u64 = stack;
    guest::StoreU32(stack + 0x54, buffer);
    guest::StoreU32(stack + 0x5C, 16);
    CHECK(call(__imp__NtDeviceIoControlFile, raw, 0, 0, 0, iosb, 0x70000, 0, 0) == status::kSuccess, "drive geometry");
    CHECK(guest::LoadU32(buffer) == 0x80000000 / 512 && guest::LoadU32(buffer + 4) == 512, "%08X sectors of %u bytes", guest::LoadU32(buffer), guest::LoadU32(buffer + 4));
    CHECK(call(__imp__NtDeviceIoControlFile, raw, 0, 0, 0, iosb, 0x74004, 0, 0) == status::kSuccess, "partition info");
    CHECK(*guest::Translate<be<uint64_t>>(buffer) == 0x80000 && *guest::Translate<be<uint64_t>>(buffer + 8) == 0x80000000, "offset and length");

    // FileFsSizeInformation of the file system: { total units, free units, sectors per unit, bytes per sector }.
    uint32_t root = open("\\Device\\Harddisk0\\TestCache\\", 0x21);
    CHECK(root != 0, "file system root");
    CHECK(call(__imp__NtQueryVolumeInformationFile, root, iosb, buffer, 24, 3) == status::kSuccess, "size information");
    CHECK(guest::LoadU32(buffer + 0x10) * guest::LoadU32(buffer + 0x14) == 0x4000, "16 KB clusters before a format");
    CHECK(*guest::Translate<be<uint64_t>>(buffer) == 0x80000000 / 0x4000, "the partition's size in clusters");
    call(__imp__NtClose, root);
    memset(guest::ToHost(buffer), 0, 16);
    memcpy(guest::ToHost(buffer), "XTAF", 4);
    guest::StoreU32(buffer + 8, 128); // sectors per cluster
    call(__imp__NtWriteFile, raw, 0, 0, 0, iosb, buffer, 16, at(0));
    root = open("\\Device\\Harddisk0\\TestCache\\", 0x21);
    call(__imp__NtQueryVolumeInformationFile, root, iosb, buffer, 24, 3);
    CHECK(guest::LoadU32(buffer + 0x10) == 128 && guest::LoadU32(buffer + 0x14) == 512, "formatted with 64 KB clusters");
    call(__imp__NtClose, root);

    // StfsCreateDevice(parameters, size): device name at 0, the raw partition's handle at 0x18; returns the device at 0x48.
    const uint32_t parameters = base + 0x300, stfsName = base + 0x360;
    memset(guest::ToHost(parameters), 0, 0x58);
    strcpy(reinterpret_cast<char*>(guest::ToHost(stfsName)), "\\Device\\testcache0");
    *guest::Translate<be<uint16_t>>(parameters) = uint16_t(strlen("\\Device\\testcache0"));
    guest::StoreU32(parameters + 4, stfsName);
    guest::StoreU32(parameters + 0x18, raw);
    CHECK(call(__imp__StfsCreateDevice, parameters, 0x58) == status::kSuccess && guest::LoadU32(parameters + 0x48) != 0, "STFS device");
    setName("\\Device\\testcache0\\file.bin");
    guest::StoreU32(stack + 0x54, 0x60); // create options: a synchronous non-directory file
    CHECK(call(__imp__NtCreateFile, handlePtr, 0xC0100000, attributes, iosb, 0, 0x80, 0, 2 /* create */) == status::kSuccess, "a file on it");
    call(__imp__NtClose, guest::LoadU32(handlePtr));
    CHECK(std::filesystem::exists(folder + "/TestCache/file.bin", error), "is the partition's host file");

    // Its times can be set (FileBasicInformation: creation, access, write, change; 0 leaves one), through a read-only
    // handle too, as DOAX2 sets those of the files it copies; FileNetworkOpenInformation reads them back.
    const uint32_t file = open("\\Device\\testcache0\\file.bin", 0x60);
    CHECK(file != 0, "reopened read-only");
    const uint64_t mastered = 0x01C6F5F92CCA38F0ull; // 2006-10-22
    memset(guest::ToHost(buffer), 0, 0x38);
    *guest::Translate<be<uint64_t>>(buffer) = mastered;
    *guest::Translate<be<uint64_t>>(buffer + 16) = mastered + 10000000; // a second later
    CHECK(call(__imp__NtSetInformationFile, file, iosb, buffer, 0x28, 4) == status::kSuccess, "set creation and write times");
    memset(guest::ToHost(buffer), 0, 0x38);
    CHECK(call(__imp__NtQueryInformationFile, file, iosb, buffer, 0x38, 34) == status::kSuccess, "network open information");
    CHECK(*guest::Translate<be<uint64_t>>(buffer) == mastered && *guest::Translate<be<uint64_t>>(buffer + 16) == mastered + 10000000,
        "creation %016llX, write %016llX", (unsigned long long)*guest::Translate<be<uint64_t>>(buffer),
        (unsigned long long)*guest::Translate<be<uint64_t>>(buffer + 16));
    CHECK(*guest::Translate<be<uint64_t>>(buffer + 8) > mastered + 10000000, "access time unchanged (0)");
    call(__imp__NtClose, file);
    call(__imp__NtClose, raw);

    // Partition0, the whole disk, has no file system.
    raw = open("\\Device\\Harddisk0\\TestDisk", 0x20);
    CHECK(raw != 0, "raw disk");
    call(__imp__NtClose, raw);
    uint32_t result = 0;
    CHECK(open("\\Device\\Harddisk0\\TestDisk\\", 0x21, &result) == 0 && result == 0xC000014F, "no file system: 0x%08X", result);

    vfs::RemoveSymbolicLink("\\Device\\testcache0");
    vfs::Unmount("\\Device\\Harddisk0\\TestCache");
    vfs::Unmount("\\Device\\Harddisk0\\TestDisk");
}

// SHA-1, and console signatures that verify exactly what was signed.
static void test_crypto()
{
    Call call;
    const uint32_t data = Scratch() + 0xB00, digest = Scratch() + 0xB40, valid = Scratch() + 0xB60, signature = Scratch() + 0xC00;
    memcpy(guest::ToHost(data), "abc", 3);
    static const uint8_t kAbc[20] = { 0xA9, 0x99, 0x3E, 0x36, 0x47, 0x06, 0x81, 0x6A, 0xBA, 0x3E, 0x25, 0x71, 0x78, 0x50, 0xC2, 0x6C, 0x9C, 0xD0, 0xD8, 0x9D };
    // XeCryptSha(input1, size1, input2, size2, input3, size3, digest, digestSize).
    call(__imp__XeCryptSha, data, 3, 0, 0, 0, 0, digest, 20);
    CHECK(memcmp(guest::ToHost(digest), kAbc, 20) == 0, "SHA-1 of \"abc\"");
    memset(guest::ToHost(digest), 0, 20);
    call(__imp__XeCryptSha, data, 1, data + 1, 1, data + 2, 1, digest, 20);
    CHECK(memcmp(guest::ToHost(digest), kAbc, 20) == 0, "the same in three parts");

    CHECK(call(__imp__XeKeysConsolePrivateKeySign, digest, signature) == 1, "sign");
    CHECK(call(__imp__XeKeysConsoleSignatureVerification, digest, signature, valid) == 1 && guest::LoadU32(valid) == 1, "verifies");
    guest::ToHost(signature + 0x1A8)[3] ^= 1;
    CHECK(call(__imp__XeKeysConsoleSignatureVerification, digest, signature, valid) == 1 && guest::LoadU32(valid) == 0, "a changed signature doesn't");
}

// An enumerator an XAM app serves, as DOAX2's XMP library makes one for the user's playlists: its private structure (a
// 24-byte header, then the bytes the title and the app share), referenced until ObDereferenceObject, and nothing to
// enumerate (success with no items, which ends the radio menu's search).
static void test_app_enumerator()
{
    Call call;
    const uint32_t memory = guest::SystemAlloc(0x100);
    const uint32_t handleOut = memory, structureOut = memory + 4, countOut = memory + 8, buffer = memory + 0x10;
    const uint64_t created = call(__imp__XamCreateEnumeratorHandle, 0xFFFFFFFF, 0xFA, 0x70026, 0x70027, 5544, 1, 0, handleOut);
    CHECK(created == 0, "create: %llu", (unsigned long long)created);
    const uint32_t handle = guest::LoadU32(handleOut);
    CHECK(call(__imp__XamGetPrivateEnumStructureFromHandle, handle, structureOut) == 0, "private structure");
    const uint32_t structure = guest::LoadU32(structureOut);
    CHECK(structure && guest::LoadU32(structure) == 0xFA && guest::LoadU32(structure + 4) == 0x70026 && guest::LoadU32(structure + 16) == 1,
        "header at %08X: app %X, open %X", structure, structure ? guest::LoadU32(structure) : 0, structure ? guest::LoadU32(structure + 4) : 0);
    CHECK(structure && guest::LoadU32(structure + 24) == 0 && guest::LoadU32(structure + 24 + 5540) == 0, "shared bytes zeroed");
    CHECK(call(__imp__XamEnumerate, handle, 0, buffer, 820, countOut, 0) == 0 && guest::LoadU32(countOut) == 0, "nothing");
    call(__imp__ObDereferenceObject, structure);
    CHECK(call(__imp__NtClose, handle) == status::kSuccess, "close");
}

// Writes a NUL-terminated ASCII string as big-endian UTF-16 and returns its address.
static uint32_t WriteWide(uint32_t address, const char* string)
{
    for (size_t i = 0;; i++)
    {
        *guest::Translate<be<uint16_t>>(address + uint32_t(i) * 2) = uint16_t(string[i]);
        if (!string[i])
            return address;
    }
}

// The next notification a listener gets within `milliseconds`: { ID, parameter }, or { 0xFFFFFFFF, 0 }.
static std::pair<uint32_t, uint32_t> NextNotification(uint32_t listener, uint32_t milliseconds)
{
    Call call;
    const uint32_t out = Scratch() + 0x900;
    for (uint32_t waited = 0;; waited += 5)
    {
        if (call(__imp__XNotifyGetNext, listener, 0, out, out + 4) == 1)
            return { guest::LoadU32(out), guest::LoadU32(out + 4) };
        if (waited >= milliseconds)
            return { 0xFFFFFFFF, 0 };
        Sleep(5);
    }
}

// System UIs (ui.cpp) answer at once. Where the game has their XN_SYS_UI notifications (GAME_SYSTEM_UI_NOTIFICATIONS:
// DOAX2's XBOX LIVE menu waits for them), opened with the call and closed on the listener's first poll after that finds
// nothing else (at the game's own pace, so two machines in a netplay session go through them alike); DOA4 has none. A new
// listener of the system area first hears who is signed in. A message box asking a player who isn't signed in (DOA4's
// player 2, asked to sign in to save) is answered with its last button, declining.
static void test_system_ui()
{
    Call call;
    const uint32_t memory = guest::SystemAlloc(0x400);
    const uint32_t overlapped = memory, result = memory + 0x20, eventOut = memory + 0x24, buttons = memory + 0x28, text = memory + 0x100,
                   buffer = memory + 0x300;
    using Notification = std::pair<uint32_t, uint32_t>;
    const Notification none(0xFFFFFFFF, 0);

    const uint32_t listener = call(__imp__XamNotifyCreateListener, 1 /* system */, 0);
    CHECK(NextNotification(listener, 0) == Notification(0x0A, 1), "XN_SYS_SIGNINCHANGED: user 0 is signed in");
    CHECK(NextNotification(listener, 0) == none, "nothing else");
    // A UI's notifications: open on the next poll, closed on the poll after one that finds nothing; or none.
    const auto openedThenClosed = [&]() {
        if (!GAME_SYSTEM_UI_NOTIFICATIONS)
            return NextNotification(listener, 0) == none;
        return NextNotification(listener, 0) == Notification(0x09, 1) && NextNotification(listener, 0) == none &&
               NextNotification(listener, 0) == Notification(0x09, 0) && NextNotification(listener, 0) == none;
    };

    // The sign-in UI: the player backs out.
    CHECK(call(__imp__XamShowSigninUI, 1, 2) == 0, "sign-in UI");
    CHECK(openedThenClosed(), "sign-in UI: XN_SYS_UI opened, then closed (%s)", GAME_SYSTEM_UI_NOTIFICATIONS ? "notified" : "none");

    // A message box with an XOVERLAPPED: completed before the call returns, with the focused button.
    CHECK(call(__imp__NtCreateEvent, eventOut, 0, 0 /* notification */, 0) == status::kSuccess, "event");
    const uint32_t event = guest::LoadU32(eventOut);
    memset(guest::ToHost(overlapped), 0, 0x1C);
    guest::StoreU32(overlapped + 12, event);
    guest::StoreU32(buttons, WriteWide(text + 0x40, "OK"));
    guest::StoreU32(buttons + 4, WriteWide(text + 0x60, "Cancel"));
    guest::StoreU32(result, 0xFFFFFFFF);
    const uint32_t shown = call(__imp__XamShowMessageBoxUI, 0, WriteWide(text, "Title"), WriteWide(text + 0x20, "Text"), 2, buttons, 1, 0, result,
        overlapped);
    CHECK(shown == 997 && guest::LoadU32(overlapped) == 0 && guest::LoadU32(result) == 1, "answered at once: %u, %u, button %u", shown,
        guest::LoadU32(overlapped), guest::LoadU32(result));
    CHECK(call(__imp__NtWaitForSingleObjectEx, event, 0, 0, TimeoutPtr(kNoWait)) == status::kSuccess, "its event set");
    CHECK(openedThenClosed(), "message box: opened, then closed");

    // Player 2 isn't signed in: the last button, declining.
    guest::StoreU32(result, 0xFFFFFFFF);
    call(__imp__XamShowMessageBoxUI, 1, WriteWide(text, "Sign In"), WriteWide(text + 0x20, "Player2"), 2, buttons, 0, 3, result, 0);
    CHECK(guest::LoadU32(result) == 1, "player 2: button %u", guest::LoadU32(result));
    CHECK(openedThenClosed(), "player 2's message box: opened and closed");

    // The keyboard gives its default text, cut to the buffer.
    memset(guest::ToHost(overlapped), 0, 0x1C);
    const uint32_t typed = call(__imp__XamShowKeyboardUI, 0, 0, WriteWide(text, "Default name"), 0, 0, buffer, 8, overlapped);
    bool same = true;
    for (uint32_t i = 0; i < 7; i++)
        same = same && *guest::Translate<be<uint16_t>>(buffer + i * 2) == uint16_t("Default"[i]);
    CHECK(typed == 997 && guest::LoadU32(overlapped) == 0 && same && *guest::Translate<be<uint16_t>>(buffer + 14) == 0, "keyboard: \"Default\"");

    // Two UIs before a poll: both open, and one close after the queue runs dry.
    call(__imp__XamShowSigninUI, 1, 2);
    if (GAME_SYSTEM_UI_NOTIFICATIONS)
        CHECK(NextNotification(listener, 0) == Notification(0x09, 1), "the keyboard opened");
    CHECK(openedThenClosed(), "two UIs: closed once");

    call(__imp__NtClose, event);
    call(__imp__NtClose, listener);
}

// Profile settings: the dashboard's defaults, no value for the others; the size first (ERROR_INSUFFICIENT_BUFFER).
static void test_profile_settings()
{
    Call call;
    const uint32_t memory = guest::SystemAlloc(0x400);
    const uint32_t ids = memory, size = memory + 0x10, buffer = memory + 0x20;
    const uint32_t settingIds[] = { 0x10040003 /* vibration */, 0x402C0011 /* motto */, 0x10040015 /* difficulty */, 0x63E83FFF /* title's own */ };
    for (uint32_t i = 0; i < 4; i++)
        guest::StoreU32(ids + i * 4, settingIds[i]);
    guest::StoreU32(size, 0);
    CHECK(call(__imp__XamUserReadProfileSettings, 0, 0, 0, 0, 4, ids, size, 0, 0) == 122 && guest::LoadU32(size) == 8 + 4 * 40 + 4,
        "size: %u", guest::LoadU32(size));
    CHECK(call(__imp__XamUserReadProfileSettings, 0, 0, 0, 0, 4, ids, size, buffer, 0) == 0, "read");
    CHECK(guest::LoadU32(buffer) == 4 && guest::LoadU32(buffer + 4) == buffer + 8, "4 settings after the header");
    const auto setting = [&](uint32_t i) { return buffer + 8 + i * 40; };
    CHECK(guest::LoadU32(setting(0)) == 1 && guest::LoadU32(setting(0) + 8) == 0 && guest::LoadU32(setting(0) + 16) == 0x10040003 &&
        *guest::ToHost(setting(0) + 24) == 1 && guest::LoadU32(setting(0) + 32) == 3, "vibration: on (default)");
    const uint32_t motto = guest::LoadU32(setting(1) + 36);
    CHECK(guest::LoadU32(setting(1)) == 1 && *guest::ToHost(setting(1) + 24) == 4 && guest::LoadU32(setting(1) + 32) == 2 &&
        motto >= buffer + 8 + 160 && motto < buffer + 8 + 164 && *guest::Translate<be<uint16_t>>(motto) == 0, "motto: empty");
    CHECK(guest::LoadU32(setting(2)) == 1 && guest::LoadU32(setting(2) + 32) == 0, "difficulty: normal");
    CHECK(guest::LoadU32(setting(3)) == 0 && *guest::ToHost(setting(3) + 24) == 6 && guest::LoadU32(setting(3) + 32) == 0, "the title's own: none");
    CHECK(call(__imp__XamUserReadProfileSettings, 0, 1, 0, 0, 4, ids, size, buffer, 0) == 1317, "user 1 isn't signed in");
}

// Timers: due once or every period, set and cancelled.
static void test_timers()
{
    Call call;
    const uint32_t out = Scratch() + 0x810, due = Scratch() + 0x830, state = Scratch() + 0x838;
    CHECK(call(__imp__NtCreateTimer, out, 0, 1 /* synchronization */) == status::kSuccess, "create a synchronization timer");
    const uint32_t periodic = guest::LoadU32(out);
    *guest::Translate<be<int64_t>>(due) = -200000; // 20 ms from now
    CHECK(call(__imp__NtSetTimerEx, periodic, due, 0, 1, 0, 0, 20, state) == status::kSuccess && *guest::ToHost(state) == 0, "set: 20 ms, every 20 ms");
    CHECK(call(__imp__NtWaitForSingleObjectEx, periodic, 0, 0, TimeoutPtr(kNoWait)) == status::kTimeout, "not due yet");
    const auto start = GetTickCount64();
    CHECK(call(__imp__NtWaitForSingleObjectEx, periodic, 0, 0, TimeoutPtr(-10000000 /* 1 s */)) == status::kSuccess, "due");
    CHECK(call(__imp__NtWaitForSingleObjectEx, periodic, 0, 0, TimeoutPtr(-10000000)) == status::kSuccess, "due again");
    const auto elapsed = GetTickCount64() - start;
    CHECK(elapsed >= 25 && elapsed < 500, "two periods in %llu ms", (unsigned long long)elapsed);
    CHECK(call(__imp__NtCancelTimer, periodic, state) == status::kSuccess, "cancel");
    CHECK(call(__imp__NtWaitForSingleObjectEx, periodic, 0, 0, TimeoutPtr(-1000000 /* 100 ms */)) == status::kTimeout, "not due after that");

    CHECK(call(__imp__NtCreateTimer, out, 0, 0 /* notification */) == status::kSuccess, "create a notification timer");
    const uint32_t once = guest::LoadU32(out);
    *guest::Translate<be<int64_t>>(due) = -100000; // 10 ms
    CHECK(call(__imp__NtSetTimerEx, once, due, 0, 1, 0, 0, 0, 0) == status::kSuccess, "set: 10 ms, once");
    CHECK(call(__imp__NtWaitForSingleObjectEx, once, 0, 0, TimeoutPtr(-10000000)) == status::kSuccess &&
        call(__imp__NtWaitForSingleObjectEx, once, 0, 0, TimeoutPtr(kNoWait)) == status::kSuccess, "due, and stays signaled");
    *guest::Translate<be<int64_t>>(due) = -100000000; // 10 s
    CHECK(call(__imp__NtSetTimerEx, once, due, 0, 1, 0, 0, 0, state) == status::kSuccess && *guest::ToHost(state) == 1, "set again: was signaled");
    CHECK(call(__imp__NtWaitForSingleObjectEx, once, 0, 0, TimeoutPtr(kNoWait)) == status::kTimeout, "and isn't now");
    CHECK(call(__imp__NtClose, periodic) == status::kSuccess && call(__imp__NtClose, once) == status::kSuccess, "close");
}

// Xbox Live: session objects (whose creation XAM's Live app then refuses), and empty achievement and leaderboard enumerations.
static void test_live_offline()
{
    Call call;
    const uint32_t memory = guest::SystemAlloc(0x400);
    const uint32_t handleOut = memory, objectOut = memory + 4, sizeOut = memory + 8, countOut = memory + 12, buffer = memory + 0x10,
                   spec = memory + 0x100;
    CHECK(call(__imp__XamSessionCreateHandle, handleOut) == 0, "session handle");
    const uint32_t session = guest::LoadU32(handleOut);
    CHECK(call(__imp__XamSessionRefObjByHandle, session, objectOut) == 0 && guest::LoadU32(objectOut) != 0, "its object");
    call(__imp__ObDereferenceObject, guest::LoadU32(objectOut));
    CHECK(call(__imp__NtClose, session) == status::kSuccess && call(__imp__XamSessionRefObjByHandle, session, objectOut) == 6, "closed");

    CHECK(call(__imp__XamUserCreateAchievementEnumerator, 0, 0, 0x0009000000000001ull, 0xFFFFFFFF, 0, 50, sizeOut, handleOut) == 0 &&
        guest::LoadU32(sizeOut) == 50 * (0x24 + 66 + 202 + 202), "achievements: %u bytes for 50", guest::LoadU32(sizeOut));
    uint32_t handle = guest::LoadU32(handleOut);
    CHECK(call(__imp__XamEnumerate, handle, 0, buffer, 0x40, countOut, 0) == 18 && guest::LoadU32(countOut) == 0, "none");
    call(__imp__NtClose, handle);

    memset(guest::ToHost(spec), 0, 136);
    guest::StoreU32(spec, 1);     // view
    guest::StoreU32(spec + 4, 2); // columns
    CHECK(call(__imp__XamUserCreateStatsEnumerator, 0, 1, 1, 10, 1, spec, sizeOut, handleOut) == 0 &&
        guest::LoadU32(sizeOut) == 8 + 16 + 10 * (48 + 2 * 24), "leaderboard: %u bytes", guest::LoadU32(sizeOut));
    handle = guest::LoadU32(handleOut);
    CHECK(call(__imp__XamEnumerate, handle, 0, buffer, 0x40, countOut, 0) == 18 && guest::LoadU32(countOut) == 0, "no rows");
    call(__imp__NtClose, handle);
}

// RtlRaiseException: a thread name for the debugger (MSVC's 0x406D1388) goes on. (The others end the game.)
static void test_raise_exception()
{
    Call call;
    const uint32_t record = guest::SystemAlloc(0x60);
    memset(guest::ToHost(record), 0, 0x50);
    guest::StoreU32(record, 0x406D1388);
    guest::StoreU32(record + 16, 4);
    call(__imp__RtlRaiseException, record);
    CHECK(true, "returned");
}

// The music player (XAM app 0xFA, through XMsg): a title playlist played, its status and current song, next, stop and
// delete; and the state changes notified to listeners of the XMP area.
static void test_music_player()
{
    Call call;
    const uint32_t memory = guest::SystemAlloc(0x2000);
    const uint32_t args = memory, out = memory + 0x40, storage = memory + 0x100, songs = memory + 0x300, text = memory + 0x400;
    const uint32_t info = memory + 0x800, notification = memory + 0x60;
    const auto wide = [](uint32_t address, const char* string) {
        for (size_t i = 0;; i++)
        {
            *guest::Translate<be<uint16_t>>(address + uint32_t(i) * 2) = uint16_t(string[i]);
            if (!string[i])
                return address;
        }
    };
    const auto message = [&](uint32_t id, std::initializer_list<uint32_t> values) {
        uint32_t i = 0;
        for (uint32_t value : values)
            guest::StoreU32(args + 4 * i++, value);
        return call(__imp__XMsgInProcessCall, 0xFA, id, args, 4 * i);
    };

    const uint32_t listener = call(__imp__XamNotifyCreateListener, 0x20 /* XMP */, 0);
    CHECK(listener != 0, "listener");

    CHECK(message(0x7002E, { 2, 2, out }) == 0 && guest::LoadU32(out) == 4 + 2 * 128, "storage for 2 songs: %u", guest::LoadU32(out));
    // XMP_SONGDESCRIPTOR: path, title, artist, album, album artist, genre, track, duration, format.
    const char* titles[] = { "First", "Second" };
    for (uint32_t i = 0; i < 2; i++)
    {
        const uint32_t descriptor = songs + i * 36;
        memset(guest::ToHost(descriptor), 0, 36);
        guest::StoreU32(descriptor, wide(text + i * 0x100, i ? "GAME:\\b.mp3" : "GAME:\\a.mp3"));
        guest::StoreU32(descriptor + 4, wide(text + i * 0x100 + 0x40, titles[i]));
        guest::StoreU32(descriptor + 24, i + 1);
        guest::StoreU32(descriptor + 28, 1000 * (i + 1));
    }
    const uint32_t handles = out + 4, playlistOut = out + 12;
    CHECK(message(0x7000D, { 2, storage, 260, songs, 2, 0, 0, handles, playlistOut }) == 0, "create the playlist");
    const uint32_t playlist = guest::LoadU32(playlistOut), second = guest::LoadU32(handles + 4);
    CHECK(playlist == storage && guest::LoadU32(handles) != 0 && second != 0 && second != guest::LoadU32(handles), "its handle and the songs'");

    CHECK(message(0x70002, { 2, playlist, second }) == 0, "play from the second song");
    CHECK(message(0x70009, { 2, out }) == 0 && guest::LoadU32(out) == 1, "playing: %u", guest::LoadU32(out));
    CHECK(call(__imp__XNotifyGetNext, listener, 0, notification, notification + 4) == 1 && guest::LoadU32(notification) == 0x0A000001 &&
          guest::LoadU32(notification + 4) == 1, "notified: state changed to playing");
    CHECK(call(__imp__XNotifyGetNext, listener, 0, notification, notification + 4) == 0, "only once");
    const auto infoTitle = [&] {
        std::string title;
        for (uint32_t i = 0; i < 40 && *guest::Translate<be<uint16_t>>(info + 576 + i * 2) != 0; i++)
            title.push_back(char(uint16_t(*guest::Translate<be<uint16_t>>(info + 576 + i * 2))));
        return title;
    };
    CHECK(message(0x7000E, { 2, 0, info }) == 0 && infoTitle() == "Second" && guest::LoadU32(info + 980) == 2000, "current song: \"%s\"", infoTitle().c_str());
    CHECK(message(0x70006, { 2 }) == 0 && message(0x7000E, { 2, 0, info }) == 0 && infoTitle() == "First", "next wraps around: \"%s\"", infoTitle().c_str());
    CHECK(message(0x70005, { 2 }) == 0 && message(0x70009, { 2, out }) == 0 && guest::LoadU32(out) == 2, "paused");
    CHECK(message(0x70004, { 2, 0 }) == 0 && message(0x70009, { 2, out }) == 0 && guest::LoadU32(out) == 0, "stopped");
    CHECK(message(0x7000E, { 2, 0, info }) != 0, "no current song");
    CHECK(message(0x70013, { 2, playlist }) == 0, "delete");
    CHECK(message(0x70013, { 2, playlist }) == 0x80070490 && message(0x70002, { 2, playlist, 0 }) == 0x80070490, "gone");
    uint32_t notifications = 0;
    while (call(__imp__XNotifyGetNext, listener, 0x0A000001, notification, notification + 4) == 1)
        notifications++;
    CHECK(notifications == 3, "state changes after the first: next, pause, stop (%u)", notifications);
    call(__imp__NtClose, listener);
    guest::SystemFree(memory);
}

// XMA contexts through the decoder's registers, as DOAX2's XAudio drives them: the context array's physical address
// in ContextArrayAddress gives a context's index, a kick fills its output ring (with silence here) and uses up its
// input, and a clear resets its buffers.
static void test_xma_registers()
{
    Call call;
    // Decoded as silence (the input here is zeros, which FFmpeg can't decode); set before the first kick reads it.
    _putenv_s(GAME_PREFIX "_XMA_SILENT", "1");
    guest::ReserveFixed(audio::kXmaRegisterPage, audio::kXmaRegisterPageSize, guest::kPageReadWrite);
    audio::InitializeXmaRegisters();
    const uint32_t arrayPhysical = *reinterpret_cast<const uint32_t*>(guest::ToHost(audio::kXmaRegisterPage + 0x1800)); // little endian
    const uint32_t out = Scratch() + 0x880;
    CHECK(call(__imp__XMACreateContext, out) == status::kSuccess, "create");
    const uint32_t context = guest::LoadU32(out);
    const uint32_t index = (guest::PhysicalAddress(context) - arrayPhysical) >> 6;
    CHECK(index < 320 && guest::PhysicalAddress(context) == arrayPhysical + index * 64, "index %u from the register", index);

    // Mono, 48 kHz: input buffer 0 of 2 packets, valid; an output ring of 8 blocks (2 frames of 512 samples), valid.
    const uint32_t input = guest::AllocPhysical(0x1000, 0x1000, guest::kPageReadWrite, 0, 0x1FFFFFFF, 0x1000);
    const uint32_t output = guest::AllocPhysical(0x1000, 0x1000, guest::kPageReadWrite, 0, 0x1FFFFFFF, 0x1000);
    memset(guest::ToHost(output), 0xCC, 0x800);
    const auto word = [context](uint32_t i) { return guest::LoadU32(context + i * 4); };
    guest::StoreU32(context + 0, 2 | 1u << 20 | 8u << 22); // input 0: 2 packets, valid; 8 output blocks
    guest::StoreU32(context + 4, 3u << 27 | 1u << 31);     // 48 kHz, mono, output valid
    guest::StoreU32(context + 8, 32);                       // read offset: after the first packet's header
    guest::StoreU32(context + 20, guest::PhysicalAddress(input));
    guest::StoreU32(context + 28, guest::PhysicalAddress(output));
    const uint32_t kick = audio::kXmaRegisterPage + 0x1940 + index / 32 * 4, clear = audio::kXmaRegisterPage + 0x1A80 + index / 32 * 4;
    XmaRegisterWrite(kick, 1u << (index % 32));
    CHECK(guest::ToHost(output)[0] == 0 && guest::ToHost(output)[0x7FF] == 0, "the ring is full of silence");
    CHECK((word(0) >> 27) == 0 && !(word(1) >> 31), "write offset wrapped to the read offset: full, output invalid (%08X %08X)", word(0), word(1));
    CHECK(word(2) == 32, "two frames haven't used a packet up yet: read offset %u", word(2));

    // The game reads both frames (its read offset stays at the write offset) and makes the output valid again: two
    // frames more, and the 4th uses the first packet up.
    guest::StoreU32(context + 4, word(1) | 1u << 31);
    memset(guest::ToHost(output), 0xCC, 0x800);
    XmaRegisterWrite(kick, 1u << (index % 32));
    CHECK(guest::ToHost(output)[0] == 0 && guest::ToHost(output)[0x7FF] == 0 && (word(0) >> 27) == 0 && !(word(1) >> 31), "two frames more (%08X)", word(0));
    CHECK(word(2) == 16384 + 32, "the 4th frame moved on to packet 2: read offset %u", word(2));

    XmaRegisterWrite(clear, 1u << (index % 32));
    CHECK(!(word(0) & (3u << 20)) && (word(0) >> 27) == 0 && !(word(1) >> 31) && (word(9) & 0x1F) == 0, "cleared: no valid buffers, offsets 0");
    call(__imp__XMAReleaseContext, context);
    guest::FreePhysical(input);
    guest::FreePhysical(output);
}

// XAM and the kernel by name, and their exports by ordinal: the title's import thunks.
static void test_system_modules()
{
    Call call;
    const uint32_t text = Scratch() + 0xB80, handle = Scratch() + 0xBA0, procedure = Scratch() + 0xBA4;
    strcpy(reinterpret_cast<char*>(guest::ToHost(text)), "xam.xex");
    CHECK(call(__imp__XexGetModuleHandle, text, handle) == status::kSuccess && guest::LoadU32(handle) != 0, "xam.xex");
    const uint32_t xam = guest::LoadU32(handle);
    const uint32_t thunk = imports::FunctionThunk("Xam", 1); // NetDll_WSAStartup
    CHECK(thunk != 0, "the game imports XAM's ordinal 1");
    CHECK(call(__imp__XexGetProcedureAddress, xam, 1, procedure) == status::kSuccess && guest::LoadU32(procedure) == thunk, "its thunk");
    CHECK(call(__imp__XexGetProcedureAddress, xam, 0x50, procedure) == 0xC000007A && guest::LoadU32(procedure) == 0, "an ordinal it doesn't import");
    strcpy(reinterpret_cast<char*>(guest::ToHost(text)), "XBOXKRNL.EXE");
    CHECK(call(__imp__XexGetModuleHandle, text, handle) == status::kSuccess && guest::LoadU32(handle) != 0 && guest::LoadU32(handle) != xam, "xboxkrnl.exe");
    strcpy(reinterpret_cast<char*>(guest::ToHost(text)), "xbdm.xex");
    CHECK(call(__imp__XexGetModuleHandle, text, handle) == 0xC0000135, "no such module");
}

// ---------------------------------------------------------------------------------------------
// Shaders

// The shader binaries precompilation finds in the executable: with and without constant tables, all parsed and
// translated, with nothing the translation can't express but the format 0 fetches of D3D's vertex shader templates
// (bound copies get their formats), and vertex fetches addressing the vertex their full fetch indexed. Pixel shaders'
// centroid variants (their last two interpolators) declare those interpolators so and no others, and the smallest
// compiles, as do the smallest vertex and pixel shaders with products translated with Xenos products and DEBUG_NAN's
// counts. Uses the game's executable, when private/default.pe is there.
static void test_shader_binaries()
{
    std::ifstream file("private/default.pe", std::ios::binary);
    if (!file)
    {
        printf("  skipped: no private/default.pe\n");
        return;
    }
    const std::vector<uint8_t> image((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    uint32_t vertex = 0, pixel = 0, translated = 0, centroids = 0;
    bool particleShader = false;
    std::string smallestCentroid, smallestProducts[2], distanceFieldVariant, paletteVariant;
    for (const gpu::shader::ShaderBinary& binary : gpu::shader::FindShaderBinaries(image.data(), image.size()))
    {
        const bool isVertex = binary.stage == gpu::ShaderStage::kVertex;
        (isVertex ? vertex : pixel)++;
        const gpu::shader::ParsedShader parsed = gpu::shader::Parse(binary.stage, binary.ucode.data(), uint32_t(binary.ucode.size()));
        CHECK(parsed.valid, "%s at 0x%zX: %s", isVertex ? "vs" : "ps", binary.offset, parsed.error.c_str());
        if (!parsed.valid)
            continue;
        const gpu::shader::HlslResult result = gpu::shader::TranslateToHlsl(parsed);
        translated += !result.source.empty();
        for (const std::string& what : result.unsupported)
            CHECK(isVertex && what == "unsupported vertex format 0", "%s at 0x%zX: %s", isVertex ? "vs" : "ps", binary.offset, what.c_str());
        // Vertex fetches address the vertex the last full fetch indexed: mini fetches don't re-read the index register,
        // which a fetch between them may have written. DOA4's particle shader BCE21477 (behind the menus and in attract
        // mode) writes 1.0 into its index register r0.x with its first mini fetch, so its second read every vertex's
        // texture coordinates from vertex 1. (DOAX2's ground shader 1427337B fetches its lightmap coordinates after
        // writing its index register: Tranquil Beach's sand came out white.)
        const auto count = [&](const char* text) {
            size_t n = 0;
            for (size_t at = result.source.find(text); at != std::string::npos; at = result.source.find(text, at + 1))
                n++;
            return n;
        };
        const size_t fetches = count("uint xe_address = ");
        CHECK(count("uint xe_address = (xe_vf.x & 0xFFFFFFFCu) + uint(xe_vfetch_index * ") == fetches, "%s at 0x%zX: a vertex fetch not using the full fetch's index",
            isVertex ? "vs" : "ps", binary.offset);
        if (parsed.hash == 0xBCE214771AF666CFull)
        {
            particleShader = true;
            CHECK(fetches == 3 && count("xe_vfetch_index = int(") == 1, "vs BCE21477: %zu fetches, %zu index reads (expected 3 and 1)", fetches,
                count("xe_vfetch_index = int("));
        }
        if (!isVertex && parsed.tempCount >= 3)
        {
            const uint32_t last = std::min(parsed.tempCount, 16u) - 1; // the last interpolator it loads
            gpu::shader::TranslationOptions options;
            options.centroidInterpolators = 3u << (last - 1);
            const std::string source = gpu::shader::TranslateToHlsl(parsed, options).source;
            const auto declaration = [](bool centroid, uint32_t i) {
                char text[64];
                snprintf(text, sizeof(text), "%sfloat4 interpolator%u : TEXCOORD%u;", centroid ? "centroid " : "    ", i, i);
                return std::string(text);
            };
            const bool declared = source.find(declaration(true, last - 1)) != std::string::npos &&
                source.find(declaration(true, last)) != std::string::npos && source.find(declaration(false, last - 2)) != std::string::npos;
            CHECK(declared, "ps at 0x%zX: centroid interpolators %u and %u not declared so", binary.offset, last - 1, last);
            centroids += declared;
            if (smallestCentroid.empty() || source.size() < smallestCentroid.size())
                smallestCentroid = source;
        }
        // Sharper 2D: the text shader (8FA79551, gpu/sharp2d.h) reads a distance field as coverage in its variant, and
        // nothing else changes the translation.
        if (parsed.hash == 0x8FA795511F4B6509ull)
        {
            CHECK(result.source.find("XeDistanceCoverage") == std::string::npos, "ps 8FA79551 translated with a distance field by default");
            gpu::shader::TranslationOptions options;
            options.distanceFieldFetches = 1;
            distanceFieldVariant = gpu::shader::TranslateToHlsl(parsed, options).source;
            CHECK(distanceFieldVariant.find("xe_texel = XeDistanceCoverage(xe_texel);") != std::string::npos,
                "ps 8FA79551's distance field variant doesn't read coverage from it");
        }
        // The paletted art's shader (ACA1B6D7) reads the art's colors from its index fetch, tf0, and its palette fetch, tf1,
        // returns them without sampling.
        if (parsed.hash == 0xACA1B6D797FF4B77ull)
        {
            CHECK(result.source.find("xe_palette_texel") == std::string::npos, "ps ACA1B6D7 translated with its palette bypassed by default");
            gpu::shader::TranslationOptions options;
            options.paletteIndexFetch = 0;
            options.paletteFetch = 1;
            paletteVariant = gpu::shader::TranslateToHlsl(parsed, options).source;
            CHECK(paletteVariant.find("xe_palette_texel = xe_texel;") != std::string::npos &&
                    paletteVariant.find("float4 xe_texel = xe_palette_texel;") != std::string::npos,
                "ps ACA1B6D7's palette variant doesn't read the colors in place of the palette");
        }
        gpu::shader::TranslationOptions products;
        products.xenosProducts = true;
        products.debugNan = 2;
        const std::string source = gpu::shader::TranslateToHlsl(parsed, products).source;
        std::string& smallest = smallestProducts[isVertex ? 0 : 1];
        if (source.find("XeMul(") != std::string::npos && source.find("XeDot(") != std::string::npos &&
            (smallest.empty() || source.size() < smallest.size()))
            smallest = source;
    }
    // DOA4's: 341 vertex and 185 pixel shaders, 241 of them without a constant table.
    CHECK(vertex == 341 && pixel == 185 && translated == vertex + pixel, "%u vertex, %u pixel, %u translated", vertex, pixel, translated);
    CHECK(!distanceFieldVariant.empty(), "pixel shader 8FA79551 (text) not found");
    CHECK(!paletteVariant.empty(), "pixel shader ACA1B6D7 (paletted art) not found");
    CHECK(centroids > 0, "no pixel shader with 3 interpolators or more");
    CHECK(particleShader, "vertex shader BCE21477 (the menus' particles) not found");
    CHECK(!smallestProducts[0].empty() && !smallestProducts[1].empty(), "no vertex or pixel shader with products");
    auto compile = [](const std::string& source, const char* target, const char* what) {
        ID3DBlob* bytecode = nullptr;
        ID3DBlob* errors = nullptr;
        const HRESULT compiled = D3DCompile(source.data(), source.size(), what, nullptr, nullptr, "main", target,
            D3DCOMPILE_ENABLE_UNBOUNDED_DESCRIPTOR_TABLES, 0, &bytecode, &errors);
        CHECK(SUCCEEDED(compiled), "the smallest %s doesn't compile: %s", what, errors ? static_cast<const char*>(errors->GetBufferPointer()) : "");
        if (bytecode)
            bytecode->Release();
        if (errors)
            errors->Release();
    };
    compile(smallestCentroid, "ps_5_1", "centroid variant");
    compile(smallestProducts[0], "vs_5_1", "vertex shader with Xenos products and DEBUG_NAN");
    compile(smallestProducts[1], "ps_5_1", "pixel shader with Xenos products and DEBUG_NAN");
    compile(distanceFieldVariant, "ps_5_1", "text shader's distance field variant");
    compile(paletteVariant, "ps_5_1", "paletted art shader's variant");
    printf("  %u pixel shaders' centroid variants declared\n", centroids);
}

// ---------------------------------------------------------------------------------------------
// Sharper 2D

// Runs the compute shader that makes one of sharper 2D's textures (TextureCache::Derived) on Direct3D 12's software device
// (WARP), with the cache's own root signature and pipelines: the source (`format`, `width` x `height` texels of `bytes`
// bytes each), the palette (256 RGBA texels) or none, made `factor` times larger (a distance field: its own factor), and
// reads back what it made, a row at a time. Empty if there's no device.
struct DerivedTexels
{
    uint32_t width = 0, height = 0, bytes = 0;
    std::vector<uint8_t> texels;
    const uint8_t* At(uint32_t x, uint32_t y) const { return &texels[(size_t(y) * width + x) * bytes]; }
};

static DerivedTexels RunDerive(gpu::d3d12::TextureCache::Derived kind, DXGI_FORMAT format, uint32_t width, uint32_t height,
    const std::vector<uint8_t>& source, const std::vector<uint8_t>& palette, uint32_t factor)
{
    using gpu::d3d12::ComPtr;
    using gpu::d3d12::TextureCache;
    struct Device
    {
        ComPtr<ID3D12Device> device;
        ComPtr<ID3D12CommandQueue> queue;
        ComPtr<ID3D12CommandAllocator> allocator;
        ComPtr<ID3D12GraphicsCommandList> list;
        ComPtr<ID3D12Fence> fence;
        ComPtr<ID3D12RootSignature> rootSignature;
        ComPtr<ID3D12PipelineState> distanceField, upscale;
        uint64_t fenceValue = 0;
    };
    static Device* const shared = [] {
        auto* d = new Device;
        ComPtr<IDXGIFactory4> factory;
        ComPtr<IDXGIAdapter> warp;
        if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))) || FAILED(factory->EnumWarpAdapter(IID_PPV_ARGS(&warp))) ||
            FAILED(D3D12CreateDevice(warp.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&d->device))))
            return d;
        D3D12_COMMAND_QUEUE_DESC queue{};
        queue.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
        if (FAILED(d->device->CreateCommandQueue(&queue, IID_PPV_ARGS(&d->queue))) ||
            FAILED(d->device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&d->allocator))) ||
            FAILED(d->device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, d->allocator.Get(), nullptr, IID_PPV_ARGS(&d->list))) ||
            FAILED(d->device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&d->fence))))
        {
            d->device.Reset();
            return d;
        }
        d->list->Close();
        d->rootSignature = TextureCache::CreateDeriveRootSignature(d->device.Get());
        if (d->rootSignature)
        {
            d->distanceField = TextureCache::CreateDerivePipeline(d->device.Get(), d->rootSignature.Get(), TextureCache::Derived::kDistanceField);
            d->upscale = TextureCache::CreateDerivePipeline(d->device.Get(), d->rootSignature.Get(), TextureCache::Derived::kUpscaled);
        }
        return d;
    }();
    DerivedTexels made;
    Device& d = *shared;
    if (!d.device || !d.distanceField || !d.upscale)
        return made;
    ID3D12Device* device = d.device.Get();
    const bool field = kind == TextureCache::Derived::kDistanceField;
    if (field)
        factor = TextureCache::kDistanceFieldFactor;
    made.width = width * factor;
    made.height = height * factor;
    made.bytes = field ? 1 : 4;

    const auto texture = [&](DXGI_FORMAT textureFormat, uint32_t w, uint32_t h, bool unordered, D3D12_RESOURCE_STATES state) {
        D3D12_RESOURCE_DESC description{};
        description.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        description.Width = w;
        description.Height = h;
        description.DepthOrArraySize = 1;
        description.MipLevels = 1;
        description.Format = textureFormat;
        description.SampleDesc.Count = 1;
        description.Flags = unordered ? D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS : D3D12_RESOURCE_FLAG_NONE;
        D3D12_HEAP_PROPERTIES heap{ D3D12_HEAP_TYPE_DEFAULT };
        ComPtr<ID3D12Resource> resource;
        device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &description, state, nullptr, IID_PPV_ARGS(&resource));
        return resource;
    };
    const auto buffer = [&](D3D12_HEAP_TYPE type, uint64_t size, D3D12_RESOURCE_STATES state) {
        return gpu::d3d12::CreateBuffer(device, size, type, state);
    };
    // Uploads `data` (`pixelBytes` a texel) into a new texture, recording the copy.
    std::vector<ComPtr<ID3D12Resource>> keep;
    const auto upload = [&](DXGI_FORMAT textureFormat, uint32_t w, uint32_t h, uint32_t pixelBytes, const std::vector<uint8_t>& data) {
        ComPtr<ID3D12Resource> resource = texture(textureFormat, w, h, false, D3D12_RESOURCE_STATE_COPY_DEST);
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
        UINT64 total = 0;
        const D3D12_RESOURCE_DESC description = resource->GetDesc();
        device->GetCopyableFootprints(&description, 0, 1, 0, &footprint, nullptr, nullptr, &total);
        ComPtr<ID3D12Resource> staging = buffer(D3D12_HEAP_TYPE_UPLOAD, total, D3D12_RESOURCE_STATE_GENERIC_READ);
        uint8_t* mapped = nullptr;
        staging->Map(0, nullptr, reinterpret_cast<void**>(&mapped));
        for (uint32_t y = 0; y < h; y++)
            memcpy(mapped + footprint.Offset + size_t(y) * footprint.Footprint.RowPitch, data.data() + size_t(y) * w * pixelBytes, size_t(w) * pixelBytes);
        staging->Unmap(0, nullptr);
        D3D12_TEXTURE_COPY_LOCATION destination{ resource.Get(), D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX };
        D3D12_TEXTURE_COPY_LOCATION from{ staging.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT };
        from.PlacedFootprint = footprint;
        d.list->CopyTextureRegion(&destination, 0, 0, 0, &from, nullptr);
        const D3D12_RESOURCE_BARRIER barrier =
            gpu::d3d12::TransitionBarrier(resource.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        d.list->ResourceBarrier(1, &barrier);
        keep.push_back(staging);
        return resource;
    };

    d.allocator->Reset();
    d.list->Reset(d.allocator.Get(), nullptr);
    const uint32_t sourceBytes = format == DXGI_FORMAT_R8_UNORM ? 1 : 4;
    ComPtr<ID3D12Resource> sourceTexture = upload(format, width, height, sourceBytes, source);
    ComPtr<ID3D12Resource> paletteTexture = palette.empty() ? nullptr : upload(DXGI_FORMAT_R8G8B8A8_UNORM, 256, 1, 4, palette);
    const DXGI_FORMAT madeFormat = field ? DXGI_FORMAT_R8_UNORM : DXGI_FORMAT_R8G8B8A8_UNORM;
    ComPtr<ID3D12Resource> destination = texture(madeFormat, made.width, made.height, true, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

    gpu::d3d12::DescriptorHeap heap;
    heap.Initialize(device, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 3, 0);
    const uint32_t table = heap.AllocatePersistent(3);
    D3D12_SHADER_RESOURCE_VIEW_DESC view{};
    view.Format = format;
    view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    view.Texture2D.MipLevels = 1;
    device->CreateShaderResourceView(sourceTexture.Get(), &view, heap.Cpu(table));
    view.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    device->CreateShaderResourceView(paletteTexture.Get(), &view, heap.Cpu(table + 1));
    D3D12_UNORDERED_ACCESS_VIEW_DESC unordered{};
    unordered.Format = madeFormat;
    unordered.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
    device->CreateUnorderedAccessView(destination.Get(), nullptr, &unordered, heap.Cpu(table + 2));

    TextureCache::DeriveConstants constants{};
    constants.width = width;
    constants.height = height;
    constants.factor = factor;
    constants.spread = TextureCache::kDistanceFieldSpread;
    constants.paletted = kind == TextureCache::Derived::kPaletted;
    constants.paletteWidth = 256;
    ID3D12DescriptorHeap* heaps[] = { heap.Get() };
    d.list->SetDescriptorHeaps(1, heaps);
    d.list->SetComputeRootSignature(d.rootSignature.Get());
    d.list->SetPipelineState(field ? d.distanceField.Get() : d.upscale.Get());
    d.list->SetComputeRoot32BitConstants(0, sizeof(constants) / 4, &constants, 0);
    d.list->SetComputeRootDescriptorTable(1, heap.Gpu(table));
    d.list->Dispatch((made.width + 7) / 8, (made.height + 7) / 8, 1);

    // Read back.
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
    UINT64 total = 0;
    const D3D12_RESOURCE_DESC description = destination->GetDesc();
    device->GetCopyableFootprints(&description, 0, 1, 0, &footprint, nullptr, nullptr, &total);
    ComPtr<ID3D12Resource> readback = buffer(D3D12_HEAP_TYPE_READBACK, total, D3D12_RESOURCE_STATE_COPY_DEST);
    const D3D12_RESOURCE_BARRIER barrier =
        gpu::d3d12::TransitionBarrier(destination.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
    d.list->ResourceBarrier(1, &barrier);
    D3D12_TEXTURE_COPY_LOCATION to{ readback.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT };
    to.PlacedFootprint = footprint;
    D3D12_TEXTURE_COPY_LOCATION from{ destination.Get(), D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX };
    d.list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
    d.list->Close();
    ID3D12CommandList* lists[] = { d.list.Get() };
    d.queue->ExecuteCommandLists(1, lists);
    d.queue->Signal(d.fence.Get(), ++d.fenceValue);
    const HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    d.fence->SetEventOnCompletion(d.fenceValue, event);
    WaitForSingleObject(event, INFINITE);
    CloseHandle(event);
    uint8_t* mapped = nullptr;
    if (FAILED(readback->Map(0, nullptr, reinterpret_cast<void**>(&mapped))))
        return made;
    made.texels.resize(size_t(made.width) * made.height * made.bytes);
    for (uint32_t y = 0; y < made.height; y++)
        memcpy(&made.texels[size_t(y) * made.width * made.bytes], mapped + footprint.Offset + size_t(y) * footprint.Footprint.RowPitch,
            size_t(made.width) * made.bytes);
    readback->Unmap(0, nullptr);
    return made;
}

// The shaders that make sharper 2D's textures, on WARP: a distance field of a disk is a half at its edge and grows toward
// its center; paletted art takes its palette's colors, flat areas staying flat, its edges where the art's are, and its
// transparent texels the color of the opaque art beside them (no fringe); color art likewise.
static void test_sharp2d_derive()
{
    using gpu::d3d12::TextureCache;
    // A disk of radius 10 texels in a 32x32 coverage atlas, antialiased (coverage falls from 1 to 0 over a texel).
    std::vector<uint8_t> disk(32 * 32);
    for (uint32_t y = 0; y < 32; y++)
        for (uint32_t x = 0; x < 32; x++)
        {
            const float distance = std::sqrt((x + 0.5f - 16.0f) * (x + 0.5f - 16.0f) + (y + 0.5f - 16.0f) * (y + 0.5f - 16.0f));
            disk[y * 32 + x] = uint8_t(std::lround(std::clamp(10.5f - distance, 0.0f, 1.0f) * 255.0f));
        }
    const DerivedTexels field = RunDerive(TextureCache::Derived::kDistanceField, DXGI_FORMAT_R8_UNORM, 32, 32, disk, {}, 0);
    if (field.texels.empty())
    {
        printf("  skipped: no WARP device\n");
        return;
    }
    CHECK(field.width == 128 && field.height == 128, "a %ux%u field", field.width, field.height);
    // Along the row through the center (field texel centers at (x + 0.5) / 4 atlas texels): the outline, where the field
    // crosses a half, is 10 texels from the center, and the field rises toward it from outside and keeps rising inside.
    const uint32_t row = 64;
    float crossing = -1.0f;
    for (uint32_t x = 1; x < 64; x++)
    {
        const float a = field.At(x - 1, row)[0] / 255.0f, b = field.At(x, row)[0] / 255.0f;
        CHECK(b >= a, "the field falls at x %u (%.3f after %.3f)", x, b, a);
        if (a < 0.5f && b >= 0.5f)
            crossing = ((x - 1) + 0.5f + (0.5f - a) / (b - a)) / 4.0f;
    }
    CHECK(std::abs(16.0f - crossing - 10.0f) < 0.2f, "the outline at %.2f texels from the center (10)", 16.0f - crossing);
    CHECK(field.At(0, 0)[0] == 0 && field.At(64, 64)[0] == 255, "the field far outside %u and at the center %u", field.At(0, 0)[0],
        field.At(64, 64)[0]);

    // Paletted art: the left half index 2 (opaque red), the right half index 1 (transparent white), and a texel of index 3
    // (opaque blue) inside the red; the palette white at index 1, red at 2, blue at 3.
    std::vector<uint8_t> palette(256 * 4, 0);
    const uint8_t colors[4][4] = { { 0, 0, 0, 255 }, { 255, 255, 255, 0 }, { 230, 20, 10, 255 }, { 10, 20, 230, 255 } };
    for (uint32_t i = 0; i < 4; i++)
        memcpy(&palette[i * 4], colors[i], 4);
    std::vector<uint8_t> indices(16 * 16);
    for (uint32_t y = 0; y < 16; y++)
        for (uint32_t x = 0; x < 16; x++)
            indices[y * 16 + x] = x < 8 ? 2 : 1;
    indices[4 * 16 + 3] = 3;
    const DerivedTexels art = RunDerive(TextureCache::Derived::kPaletted, DXGI_FORMAT_R8_UNORM, 16, 16, indices, palette, 3);
    CHECK(art.width == 48 && art.height == 48, "a %ux%u upscale", art.width, art.height);
    const auto same = [](const uint8_t* texel, const uint8_t* color, int tolerance) {
        return std::abs(texel[0] - color[0]) <= tolerance && std::abs(texel[1] - color[1]) <= tolerance && std::abs(texel[2] - color[2]) <= tolerance &&
            std::abs(texel[3] - color[3]) <= tolerance;
    };
    // Flat red away from the blue texel and the edge, transparent right of the edge (at made x 24, the art's x 8).
    CHECK(same(art.At(3, 30), colors[2], 0) && same(art.At(20, 40), colors[2], 0), "flat red isn't the palette's red");
    for (uint32_t y = 0; y < 48; y++)
    {
        CHECK(art.At(23, y)[3] == 255 && art.At(24, y)[3] == 0, "the edge isn't at the art's (row %u: alpha %u and %u)", y, art.At(23, y)[3],
            art.At(24, y)[3]);
        // The transparent texel beside it red, not the palette's white: no fringe where it's sampled between them.
        CHECK(art.At(24, y)[0] > 200 && art.At(24, y)[1] < 60, "row %u's transparent texel beside the art isn't its red (%u %u %u)", y,
            art.At(24, y)[0], art.At(24, y)[1], art.At(24, y)[2]);
    }
    // The blue texel's middle stays blue, and blue only spreads within its texel's edges.
    CHECK(same(art.At(10, 13), colors[3], 0), "the blue texel's middle isn't blue");
    CHECK(art.At(7, 13)[2] < 60 && art.At(13, 13)[2] < 60, "blue spread past its texel");

    // Color art: a white square, opaque, in transparent black, upscaled twice: its inside stays white, its outside
    // transparent with white's color.
    std::vector<uint8_t> square(8 * 8 * 4, 0);
    for (uint32_t y = 2; y < 6; y++)
        for (uint32_t x = 2; x < 6; x++)
            memset(&square[(y * 8 + x) * 4], 255, 4);
    const DerivedTexels color = RunDerive(TextureCache::Derived::kUpscaled, DXGI_FORMAT_R8G8B8A8_UNORM, 8, 8, square, {}, 2);
    const uint8_t white[4] = { 255, 255, 255, 255 };
    CHECK(same(color.At(6, 6), white, 0) && color.At(3, 8)[3] == 0 && color.At(3, 8)[0] == 255, "the square's inside or outside changed");
    CHECK(color.At(4, 8)[3] == 255 && color.At(3, 8)[3] == 0, "the square's edge moved (alpha %u, %u)", color.At(4, 8)[3], color.At(3, 8)[3]);
}

// ---------------------------------------------------------------------------------------------
// Audio

// XMA streams in private/dumps (DUMP_XMA=1 records them), decoded the way contexts decode them (frames read
// and repacked) and from their packets as they are, give the same samples: every frame's 512 per channel, less
// what FFmpeg's decoder trims at the start (64) and at the end (as the last frame says, under 2048).
static void test_xma_decoding()
{
#if HAVE_FFMPEG
    struct Dump
    {
        std::filesystem::path path;
        uint32_t packets, channels, rate;
    };
    std::vector<Dump> dumps;
    std::error_code error;
    for (const auto& entry : std::filesystem::directory_iterator("private/dumps", error))
    {
        Dump dump{ entry.path() };
        uint32_t physical = 0;
        if (sscanf(entry.path().filename().string().c_str(), "xma_%8X_%u_%uch_%u.bin", &physical, &dump.packets, &dump.channels, &dump.rate) == 4)
            dumps.push_back(dump);
    }
    if (dumps.empty())
    {
        printf("  skipped: no XMA streams in private/dumps\n");
        return;
    }
    uint32_t frames = 0;
    for (const Dump& dump : dumps)
    {
        std::ifstream file(dump.path, std::ios::binary);
        const std::vector<uint8_t> data((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
        const std::string name = dump.path.filename().string();
        if (data.size() != size_t(dump.packets) * 2048 || (dump.channels != 1 && dump.channels != 2))
        {
            CHECK(false, "%s: %zu bytes", name.c_str(), data.size());
            continue;
        }
        const uint32_t buffer = guest::AllocPhysical(uint32_t(data.size()), 0x1000, guest::kPageReadWrite, 0, 0x1FFFFFFF, 0x1000);
        memcpy(guest::ToHost(buffer), data.data(), data.size());
        const uint32_t physical = guest::PhysicalAddress(buffer);
        const audio::XmaTestDecode direct = audio::DecodeXmaForTest(physical, dump.packets, dump.channels, dump.rate, true);
        const audio::XmaTestDecode repacked = audio::DecodeXmaForTest(physical, dump.packets, dump.channels, dump.rate, false);
        guest::FreePhysical(buffer);
        CHECK(direct.ok && repacked.ok, "%s: FFmpeg can't decode it (direct %d, repacked %d)", name.c_str(), direct.ok, repacked.ok);
        size_t difference = 0;
        while (difference < direct.samples.size() && difference < repacked.samples.size() && direct.samples[difference] == repacked.samples[difference])
            difference++;
        CHECK(repacked.samples == direct.samples, "%s: %zu samples repacked, %zu direct, first difference at %zu", name.c_str(), repacked.samples.size(),
            direct.samples.size(), difference);
        const size_t samples = repacked.samples.size() / dump.channels, whole = size_t(repacked.frames) * 512;
        CHECK(repacked.frames && samples + 64 <= whole && samples + 64 + 2048 > whole, "%s: %u frames, %zu samples per channel", name.c_str(),
            repacked.frames, samples);
        frames += repacked.frames;
    }
    printf("  %zu streams, %u frames\n", dumps.size(), frames);
#else
    printf("  skipped: built without FFmpeg\n");
#endif
}

// ---------------------------------------------------------------------------------------------
// Settings file

static void test_settings_file()
{
    const std::string previous = config::DataDirectory();
    const std::filesystem::path directory = std::filesystem::temp_directory_path() / "doa4_settings_test";
    std::filesystem::create_directories(directory);
    config::SetDataDirectory(directory.string());
    const std::filesystem::path file = directory / "settings.ini";
    for (const char* variable : { GAME_PREFIX "_FULLSCREEN", GAME_PREFIX "_RESOLUTION_SCALE", GAME_PREFIX "_MSAA", GAME_PREFIX "_ALPHA_TO_COVERAGE",
             GAME_PREFIX "_ANISOTROPY", GAME_PREFIX "_SHARP_TEXT", GAME_PREFIX "_UPSCALE_2D", GAME_PREFIX "_SKIP_INTRO" })
        _putenv_s(variable, "");

    // Values out of range are brought into it; unknown lines are ignored.
    std::ofstream(file) << "; comment\n[game]\ndisc_image = D:\\Games\\Dead or Alive 4 (Rev 1).iso  \r\nskip_intro = 1\n[graphics]\nfullscreen = 1\n"
                           "resolution_scale = 9\nmsaa = 6\nalpha_to_coverage = 1\nanisotropy = 12\nsharp_text = 0\nupscale_2d = 0\nunknown = 3\n";
    settings::Load();
    CHECK(settings::DiscImage() == "D:\\Games\\Dead or Alive 4 (Rev 1).iso", "disc image \"%s\"", settings::DiscImage().c_str());
    CHECK(settings::SkipIntro(), "skip_intro = 1 read");
    settings::Graphics graphics = settings::GetGraphics();
    CHECK(graphics.fullscreen && graphics.resolutionScale == 4 && graphics.msaaSamples == 4 && graphics.alphaToCoverage &&
            graphics.anisotropy == 8 && !graphics.sharpText && !graphics.upscale2d,
        "scale %u, MSAA %u, anisotropy %u, sharp text %d, upscaled 2D art %d", graphics.resolutionScale, graphics.msaaSamples, graphics.anisotropy,
        graphics.sharpText, graphics.upscale2d);

    // The environment overrides the file, and isn't saved unless the settings change; SKIP_INTRO never is.
    _putenv_s(GAME_PREFIX "_ANISOTROPY", "2");
    _putenv_s(GAME_PREFIX "_SHARP_TEXT", "1");
    _putenv_s(GAME_PREFIX "_SKIP_INTRO", "0");
    settings::Load();
    _putenv_s(GAME_PREFIX "_ANISOTROPY", "");
    _putenv_s(GAME_PREFIX "_SHARP_TEXT", "");
    _putenv_s(GAME_PREFIX "_SKIP_INTRO", "");
    CHECK(settings::GetGraphics().anisotropy == 2, "anisotropy %u", settings::GetGraphics().anisotropy);
    CHECK(settings::GetGraphics().sharpText, "SHARP_TEXT=1 overrides sharp_text = 0");
    CHECK(!settings::GetGraphics().upscale2d, "upscale_2d = 0 read");
    CHECK(!settings::SkipIntro(), "SKIP_INTRO=0 overrides skip_intro = 1");
    std::filesystem::remove(file);
    settings::Save();
    CHECK(!std::filesystem::exists(file), "saved without a change");

    // A change counts as a new version, and is what Save writes: the file gone (removed above), into the file as the game
    // read it last (review r8, L10), so its other values are its own, not the environment's overrides (anisotropy 8,
    // sharp text off).
    const uint32_t version = settings::GraphicsVersion();
    graphics = settings::GetGraphics();
    graphics.fullscreen = false;
    graphics.resolutionScale = 2;
    graphics.alphaToCoverage = false;
    settings::SetGraphics(graphics);
    CHECK(settings::GraphicsVersion() == version + 1, "version %u after %u", settings::GraphicsVersion(), version);
    settings::SetGraphics(graphics);
    CHECK(settings::GraphicsVersion() == version + 1, "setting the same values isn't a change");
    settings::Save();
    settings::Load();
    graphics = settings::GetGraphics();
    CHECK(!graphics.fullscreen && graphics.resolutionScale == 2 && graphics.msaaSamples == 4 && !graphics.alphaToCoverage &&
            graphics.anisotropy == 8 && !graphics.sharpText,
        "read back: scale %u, MSAA %u, anisotropy %u, sharp text %d", graphics.resolutionScale, graphics.msaaSamples, graphics.anisotropy,
        graphics.sharpText);
    CHECK(settings::DiscImage() == "D:\\Games\\Dead or Alive 4 (Rev 1).iso", "disc image kept: \"%s\"", settings::DiscImage().c_str());
    CHECK(settings::SkipIntro(), "skip_intro kept as the file had it, not as SKIP_INTRO did");
    // In [game], whose lines setup.ps1 and the launcher keep after the disc image they write.
    {
        std::ifstream in(file);
        const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        const size_t game = text.find("[game]\n"), skip = text.find("\nskip_intro = 1\n"), graphicsSection = text.find("[graphics]\n");
        CHECK(game != std::string::npos && skip != std::string::npos && graphicsSection != std::string::npos && game < skip &&
                skip < graphicsSection,
            "skip_intro in [game]:\n%s", text.c_str());
    }

    // Only what this run changed is written (review r8, L11): no skip_intro or disc image, which the game never changes,
    // and of the graphics the three set. Sharp text is on without its line, and written as off when it's off.
    std::ofstream(file) << "[graphics]\nanisotropy = 4\n";
    settings::Load();
    CHECK(!settings::SkipIntro() && settings::DiscImage().empty(), "no skip_intro: off");
    CHECK(settings::GetGraphics().sharpText && settings::GetGraphics().upscale2d, "no sharp_text or upscale_2d: on");
    graphics = settings::GetGraphics();
    graphics.anisotropy = 16;
    graphics.sharpText = false;
    graphics.upscale2d = false;
    settings::SetGraphics(graphics);
    settings::Save();
    {
        std::ifstream in(file);
        const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        CHECK(text.find("[game]") == std::string::npos && text.find("skip_intro") == std::string::npos && text.find("disc_image") == std::string::npos &&
                text.find("\nanisotropy = 16\n") != std::string::npos && text.find("\nsharp_text = 0\n") != std::string::npos &&
                text.find("\nupscale_2d = 0\n") != std::string::npos && text.find("fullscreen") == std::string::npos,
            "saved with what changed alone:\n%s", text.c_str());
    }
    _putenv_s(GAME_PREFIX "_SKIP_INTRO", "1");
    _putenv_s(GAME_PREFIX "_UPSCALE_2D", "1");
    settings::Load();
    _putenv_s(GAME_PREFIX "_SKIP_INTRO", "");
    _putenv_s(GAME_PREFIX "_UPSCALE_2D", "");
    CHECK(settings::GetGraphics().upscale2d, "UPSCALE_2D=1 over upscale_2d = 0");
    CHECK(settings::SkipIntro() && settings::GetGraphics().anisotropy == 16, "SKIP_INTRO=1 over skip_intro = 0");

    // The file changed while the game runs (the launcher's Options window) is what Save writes into, with the graphics
    // this run changed alone: the launcher's resolution scale and [game] kept (L11); the temporary file it writes
    // through and the lock are gone.
    std::ofstream(file) << "[game]\ndisc_image = E:\\new.iso\nskip_intro = 1\n[graphics]\nresolution_scale = 3\n";
    graphics = settings::GetGraphics();
    graphics.msaaSamples = 8;
    settings::SetGraphics(graphics);
    settings::Save();
    settings::Load();
    CHECK(settings::SkipIntro() && settings::DiscImage() == "E:\\new.iso", "the file's [game] kept: \"%s\"", settings::DiscImage().c_str());
    CHECK(settings::GetGraphics().msaaSamples == 8 && settings::GetGraphics().resolutionScale == 3, "MSAA written, the file's scale %u kept",
        settings::GetGraphics().resolutionScale);
    CHECK(!std::filesystem::exists(directory / "settings.ini.tmp") && !std::filesystem::exists(directory / "settings.ini.lock"),
        "no temporary file or lock left");

    // Review r8's L11, the two writers in turn: the launcher's Options window (SetChanged, between its loading and saving)
    // turns sharp text off while the game runs with it on; the game then changes fullscreen (Alt+Enter) and saves. Each
    // writes only its own change, so sharp text stays off. The launcher's Save with nothing changed changes nothing.
    {
        std::ofstream(file, std::ios::binary) << "; Dead or Alive 4 recomp settings\r\n[graphics]\r\nfullscreen = 0\r\nsharp_text = 1\r\nresolution_scale = 2\r\n";
        settings::Load();
        settings::file::Options before;
        {
            std::ifstream in(file, std::ios::binary);
            const std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            const settings::file::Values values = settings::file::Read(settings::file::Split(bytes).lines);
            before.graphics = values.graphics;
            before.skipIntro = values.skipIntro;
            settings::file::Options after = before;
            std::vector<std::string> unchanged = settings::file::Split(bytes).lines;
            settings::file::SetChanged(unchanged, before, after);
            CHECK(unchanged == settings::file::Split(bytes).lines, "nothing changed: no line changed");
            after.graphics.sharpText = false;
            settings::file::Text text = settings::file::Split(bytes);
            settings::file::SetChanged(text.lines, before, after);
            std::ofstream(file, std::ios::binary) << settings::file::Join(text);
        }
        graphics = settings::GetGraphics();
        CHECK(graphics.sharpText && !graphics.fullscreen, "the game's run: sharp text on, windowed");
        graphics.fullscreen = true;
        settings::SetGraphics(graphics);
        settings::Save();
        std::ifstream in(file, std::ios::binary);
        const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        CHECK(text == "; Dead or Alive 4 recomp settings\r\n[graphics]\r\nfullscreen = 1\r\nsharp_text = 0\r\nresolution_scale = 2\r\n",
            "each writer's change alone, the file's CRLF kept:\n%s", text.c_str());
    }
    // A release 7 settings.ini (the game's own Save then: LF, every line with its comment), read alike by both and kept by
    // a save that changes one value.
    {
        const std::string release7 = "; Dead or Alive 4 recomp settings\n[game]\n; The disc image the game runs from.\ndisc_image = D:\\doa4.iso\n"
                                     "; Starts at the title, without the intro (0 or 1).\nskip_intro = 0\n[graphics]\n"
                                     "; A borderless window covering the screen instead of a window (0 or 1; Alt+Enter switches).\nfullscreen = 0\n"
                                     "; Renders at this many times 1280x720 in each direction (1-4).\nresolution_scale = 2\n"
                                     "; MSAA samples for the surfaces the game multisamples (0: its own 2x, 4 or 8).\nmsaa = 4\n"
                                     "; Smooths alpha-tested edges (foliage) with MSAA (0 or 1).\nalpha_to_coverage = 1\n"
                                     "; Anisotropic texture filtering (0: off, as the game has it, 2, 4, 8 or 16).\nanisotropy = 8\n";
        std::ofstream(file, std::ios::binary) << release7;
        settings::Load();
        graphics = settings::GetGraphics();
        CHECK(settings::DiscImage() == "D:\\doa4.iso" && graphics.resolutionScale == 2 && graphics.msaaSamples == 4 && graphics.sharpText,
            "release 7's file read: %s, scale %u", settings::DiscImage().c_str(), graphics.resolutionScale);
        graphics.anisotropy = 16;
        settings::SetGraphics(graphics);
        settings::Save();
        std::ifstream in(file, std::ios::binary);
        const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        std::string expected = release7;
        expected.replace(expected.find("anisotropy = 8"), 14, "anisotropy = 16");
        CHECK(text == expected, "release 7's file with anisotropy 16 alone:\n%s", text.c_str());
    }

    // [swimsuits] (the launcher's): read, its other lines the game's choices, and kept by Save as the file has it, with
    // the lines Save doesn't write elsewhere; the names Save writes set where they are, once each (skip_intro in
    // [graphics], as an old file can have it: the last line of a name counts, wherever it is).
    const std::string swimsuitsSection = "[swimsuits]\n; The swimsuits.\nswimsuits = 1\ndoax2_disc_image = D:\\Games\\Dead or Alive Xtreme 2 (USA).iso\n"
                                         "kas = wertwo.afs:28\nhel = werone.afs:240\nlater = 3\n";
    std::ofstream(file) << "; Dead or Alive 4 recomp settings\n[game]\n; The disc image the game runs from.\ndisc_image = E:\\new.iso\n; mine\n"
                           "[graphics]\nresolution_scale = 3\nskip_intro = 1\n"
                        << swimsuitsSection;
    settings::Load();
    const settings::Swimsuits read = settings::GetSwimsuits();
    CHECK(read.on && read.discImage == "D:\\Games\\Dead or Alive Xtreme 2 (USA).iso" && read.choices.size() == 3 && read.choices.at("kas") == "wertwo.afs:28" &&
            read.choices.at("hel") == "werone.afs:240",
        "[swimsuits]: on %d, %s, %zu choices", read.on, read.discImage.c_str(), read.choices.size());
    CHECK(settings::SkipIntro() && settings::GetGraphics().resolutionScale == 3, "skip_intro in [graphics] read");
    graphics = settings::GetGraphics();
    graphics.anisotropy = 4;
    settings::SetGraphics(graphics);
    settings::Save();
    {
        std::ifstream in(file);
        const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        const size_t game = text.find("[game]\n"), mine = text.find("\n; mine\n"), skip = text.find("\nskip_intro = 1\n"),
                     graphicsAt = text.find("[graphics]\n"), swim = text.find(swimsuitsSection);
        size_t headers = 0;
        for (size_t at = 0; (at = text.find("; Dead or Alive 4 recomp settings", at)) != std::string::npos; at++)
            headers++;
        CHECK(game != std::string::npos && game < mine && mine < graphicsAt && graphicsAt < skip && graphicsAt < swim && swim != std::string::npos &&
                text.find("skip_intro", skip + 2) == std::string::npos && headers == 1 &&
                text.find("; The disc image the game runs from.") == text.rfind("; The disc image the game runs from."),
            "[swimsuits] and the comment kept, skip_intro once, where it was:\n%s", text.c_str());
    }
    settings::Load();
    CHECK(settings::GetSwimsuits().choices.size() == 3 && settings::GetSwimsuits().on, "read back");
    // Choices changed in the game: the lines of the names it owns in [swimsuits] (the girls') replaced at its end, its
    // other lines kept (its own two names, comments, and a name the game doesn't own).
    const std::vector<std::string> girls = { "tin", "kas", "hel", "hak", "lei", "aya", "lis", "cri", "kor" };
    settings::SetSwimsuitChoices({ { "kas", "werone.afs:4" }, { "aya", "werone.afs:18" } }, girls);
    CHECK(settings::GetSwimsuits().choices.size() == 2 && settings::GetSwimsuits().choices.at("kas") == "werone.afs:4");
    settings::Save();
    {
        std::ifstream in(file);
        const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        const std::string expected = "[swimsuits]\n; The swimsuits.\nswimsuits = 1\ndoax2_disc_image = D:\\Games\\Dead or Alive Xtreme 2 (USA).iso\n"
                                     "later = 3\n; Each girl's swimsuit chosen last in the game (her file prefix = a swimsuit of the disc image).\n"
                                     "kas = werone.afs:4\naya = werone.afs:18\n";
        CHECK(text.size() >= expected.size() && text.compare(text.size() - expected.size(), expected.size(), expected) == 0 &&
                text.find("hel") == std::string::npos,
            "the game's choices written:\n%s", text.c_str());
    }
    settings::Load();
    CHECK(settings::GetSwimsuits().choices.size() == 3 && settings::GetSwimsuits().choices.at("aya") == "werone.afs:18", "read back");
    // Choices alone saved: the graphics as the file has them, not this run's (which the environment may override).
    {
        std::ifstream in(file);
        std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        in.close();
        const size_t at = text.find("resolution_scale = ");
        CHECK(at != std::string::npos, "a resolution scale written");
        if (at != std::string::npos)
        {
            text.replace(at, text.find('\n', at) - at, "resolution_scale = 4");
            std::ofstream(file, std::ios::binary) << text;
        }
    }
    const uint32_t runScale = settings::GetGraphics().resolutionScale;
    settings::SetSwimsuitChoices({ { "kas", "werone.afs:6" } }, girls);
    settings::Save();
    {
        std::ifstream in(file);
        const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        CHECK(runScale != 4 && text.find("resolution_scale = 4\n") != std::string::npos && text.find("kas = werone.afs:6\n") != std::string::npos,
            "the file's graphics kept with the choices:\n%s", text.c_str());
    }
    settings::Load();
    CHECK(settings::GetGraphics().resolutionScale == 4);
    settings::SetSwimsuitChoices({}, girls);
    settings::Save();
    settings::Load();
    CHECK(settings::GetSwimsuits().choices.size() == 1 && settings::GetSwimsuits().choices.count("later") && settings::GetSwimsuits().on,
        "no girl's choice, the line the game doesn't own kept");
    // Review r8's L10: the file deleted while the game runs, then a swimsuit chosen. The new file is the one the game read
    // last with the choice in it: the swimsuits stay on, from their disc image.
    std::filesystem::remove(file);
    settings::SetSwimsuitChoices({ { "hel", "werone.afs:8" } }, girls);
    settings::Save();
    settings::Load();
    CHECK(settings::GetSwimsuits().on && settings::GetSwimsuits().discImage == "D:\\Games\\Dead or Alive Xtreme 2 (USA).iso" &&
            settings::GetSwimsuits().choices.count("hel") && settings::DiscImage() == "E:\\new.iso" && settings::GetGraphics().resolutionScale == 4,
        "the file gone: written as last read, with the choice: on %d, \"%s\", disc image \"%s\"", settings::GetSwimsuits().on,
        settings::GetSwimsuits().discImage.c_str(), settings::DiscImage().c_str());
    std::filesystem::remove(file);
    settings::Load(); // the defaults, for the tests that follow
    CHECK(!settings::GetSwimsuits().on && settings::GetSwimsuits().choices.empty(), "no file: no swimsuits");

    std::filesystem::remove_all(directory);
    config::SetDataDirectory(previous);
    settings::SetGraphics(settings::Graphics{});
}

// ---------------------------------------------------------------------------------------------
// settings.ini as the game and the launcher both read and change it (settings_file.h)

static void test_settings_text()
{
    namespace file = settings::file;
    // Line breaks: the file's own (its first line's), CRLF for a new one; a UTF-8 byte order mark dropped.
    {
        const file::Text lf = file::Split("[game]\nskip_intro = 1\r\n"), crlf = file::Split("\xEF\xBB\xBF[game]\r\nskip_intro = 1\n"), none = file::Split("");
        CHECK(!lf.crlf && lf.lines.size() == 2 && lf.lines[1] == "skip_intro = 1", "LF: %zu lines", lf.lines.size());
        CHECK(crlf.crlf && crlf.lines.size() == 2 && crlf.lines[0] == "[game]", "CRLF and a BOM: first line \"%s\"", crlf.lines.empty() ? "" : crlf.lines[0].c_str());
        CHECK(none.crlf && none.lines.empty(), "no file: no lines, CRLF");
        CHECK(file::Join(lf) == "[game]\nskip_intro = 1\n" && file::Join(crlf) == "[game]\r\nskip_intro = 1\r\n", "joined with the file's line break");
    }
    // What a file says, the same for both: sections and names in any case, an empty value as no line (the default), a
    // setting's last line wherever it is (in [swimsuits] too, where it isn't a choice), [keyboard]'s lines its own.
    {
        const file::Values v = file::Read({ "[Game]", "Skip_Intro = 1", "[graphics]", "sharp_text =", "msaa = 4", "msaa = ",
            "resolution_scale = -3", "anisotropy = 99999999999", "[swimsuits]", "fullscreen = 1", "kas = werone.afs:4", "hel =",
            "[keyboard]", "a = G, H", "start = F", "[other]", "mystery = 1", "  ; comment = 1", "[broken", "no equals" });
        CHECK(v.skipIntro, "[Game] Skip_Intro = 1 read");
        CHECK(v.graphics.sharpText && v.graphics.msaaSamples == 0, "empty values the defaults: sharp text %d, MSAA %u", v.graphics.sharpText,
            v.graphics.msaaSamples);
        CHECK(v.graphics.resolutionScale == 1 && v.graphics.anisotropy == 16, "out of range: scale %u, anisotropy %u", v.graphics.resolutionScale,
            v.graphics.anisotropy);
        CHECK(v.graphics.fullscreen && v.choices.size() == 1 && v.choices.count("kas") && !v.choices.count("fullscreen"),
            "fullscreen in [swimsuits] is the setting, not a choice; %zu choices", v.choices.size());
        CHECK(v.keyboard.size() == 2 && v.keyboard[0].first == "a" && v.keyboard[0].second == "G, H", "[keyboard]'s lines: %zu", v.keyboard.size());
        CHECK(v.unknown.size() == 1 && v.unknown[0] == "mystery", "unknown names: %zu", v.unknown.size());
    }
    // Set: every line of the name in place, a line that's already the value left as it is, a missing one added to its
    // section with its comment, a missing section made in the sections' order, the header in an empty file.
    {
        std::vector<std::string> lines = { "; mine", "[graphics]", "msaa=4", "", "[swimsuits]", "swimsuits = 0", "msaa = 0" };
        CHECK(file::Set(lines, "msaa", "4") && lines[2] == "msaa=4" && lines[6] == "msaa = 4", "msaa set in both places, the same left as spelled");
        CHECK(file::Set(lines, "sharp_text", "0") && lines[3] == "; Keeps text sharp at resolutions above 1x (0 or 1)." &&
                lines[4] == "sharp_text = 0" && lines[5].empty(),
            "a new line at its section's end, before its blank line: \"%s\"", lines.size() > 4 ? lines[4].c_str() : "");
        CHECK(file::Set(lines, "skip_intro", "1") && lines[1] == "[game]" && lines[3] == "skip_intro = 1" && lines[4] == "[graphics]",
            "[game] made before [graphics]");
        CHECK(!file::Set(lines, "a", "G"), "not a setting");
        std::vector<std::string> empty;
        file::Set(empty, "fullscreen", "1");
        CHECK(empty.size() == 4 && empty[0] == file::kHeader && empty[1] == "[graphics]" && empty[3] == "fullscreen = 1", "a new file: %zu lines",
            empty.size());
    }
    // ReplaceLines: a writer's own names and comment out, its entries at the section's end, the rest kept; a section left
    // empty taken out; a section made where there's none.
    {
        const std::string comment = "; choices";
        std::vector<std::string> lines = { "[swimsuits]", "swimsuits = 1", comment, "kas = a", "later = 3", "", "[swimsuits]", "hel = b", "[x]" };
        file::ReplaceLines(lines, "swimsuits", { "kas", "hel" }, { { "aya", "c" } }, comment);
        const std::vector<std::string> expected = { "[swimsuits]", "swimsuits = 1", "later = 3", comment, "aya = c", "", "[x]" };
        CHECK(lines == expected, "replaced: %zu lines", lines.size());
        file::ReplaceLines(lines, "keyboard", { "a" }, { { "a", "G" } }, "; keys");
        CHECK(lines.size() == 10 && lines[0] == "[keyboard]" && lines[2] == "a = G" && lines[3] == "[swimsuits]", "[keyboard] made before [swimsuits]: %zu lines",
            lines.size());
        file::ReplaceLines(lines, "keyboard", { "a" }, {}, "; keys");
        CHECK(lines == expected, "[keyboard] gone again: %zu lines", lines.size());
    }
}

// ---------------------------------------------------------------------------------------------
// The keyboard as player 1's controller (keyboard.h), and [keyboard] through settings.ini's readers and writer

static void test_keyboard()
{
    // The defaults against the table the game had before there was a mapping (xam/input.cpp's kKeyBindings, and 1 and 3
    // the triggers), each virtual key alone: the same buttons and triggers, and no stick.
    struct Old
    {
        int key;
        uint16_t button;
    };
    const Old old[] = { { 0x26, 0x0001 }, { 'W', 0x0001 }, { 0x28, 0x0002 }, { 'S', 0x0002 }, { 0x25, 0x0004 }, { 'A', 0x0004 }, { 0x27, 0x0008 },
        { 'D', 0x0008 }, { 0x0D, 0x0010 }, { 0x08, 0x0020 }, { 'Z', 0x1000 }, { 'J', 0x1000 }, { 0x20, 0x1000 }, { 'X', 0x2000 }, { 'K', 0x2000 },
        { 'C', 0x4000 }, { 'U', 0x4000 }, { 'V', 0x8000 }, { 'I', 0x8000 }, { 'Q', 0x0100 }, { 'E', 0x0200 } };
    int same = 0;
    for (int key = 0; key < 256; key++)
    {
        uint16_t buttons = 0;
        for (const Old& o : old)
            buttons |= o.key == key ? o.button : 0;
        const bool leftTrigger = key == '1', rightTrigger = key == '3';
        const keyboard::Pad pad = keyboard::Poll(keyboard::Defaults(), [&](uint8_t held) { return held == key; });
        const bool ok = pad.buttons == buttons && pad.leftTrigger == leftTrigger && pad.rightTrigger == rightTrigger && pad.leftX == keyboard::Axis::kFree &&
                        pad.leftY == keyboard::Axis::kFree && pad.rightX == keyboard::Axis::kFree && pad.rightY == keyboard::Axis::kFree &&
                        pad.any == (buttons || leftTrigger || rightTrigger);
        same += ok;
        CHECK(ok, "key %02X: buttons %04X (before %04X), triggers %d %d", key, pad.buttons, buttons, pad.leftTrigger, pad.rightTrigger);
    }
    CHECK(same == 256, "the defaults press what the keys pressed before for %d of 256 keys", same);

    // Names: settings.ini's, in any case, the caps' short ones taken too; the keys it can't use named nowhere.
    CHECK(keyboard::KeyNamed("space") == 0x20 && keyboard::KeyNamed(" Left Shift ") == 0xA0 && keyboard::KeyNamed("pgdn") == 0x22 &&
            keyboard::KeyNamed("Numpad 0") == 0x60 && keyboard::KeyNamed("semicolon") == 0xBA && keyboard::KeyNamed("F10") < 0 &&
            keyboard::KeyNamed("Escape") < 0 && keyboard::KeyNamed("Alt") < 0 && keyboard::KeyNamed("") < 0,
        "key names");
    CHECK(keyboard::KeyName(0x20) == "Space" && keyboard::ShortName(0xA1) == "R Shift" && keyboard::ShortName('G') == "G" && keyboard::Refused(0xA4) &&
            keyboard::Refused(0x79) && keyboard::Refused(0x1B) && keyboard::Refused(0xAD) && !keyboard::Refused('G') && !keyboard::Refused(0xA2),
        "names back, and the keys refused");
    for (int c = 0; c < keyboard::kControls; c++)
        CHECK(keyboard::ControlNamed(keyboard::Name(keyboard::Control(c))) == c && keyboard::Offered(keyboard::Control(c)),
            "control %d (%s) named back, and offered (DOA4 reads all of them)", c, keyboard::Name(keyboard::Control(c)));

    // A line's value: names and spacing, none, the first three, a duplicate once, unknown names skipped.
    {
        bool ok = false;
        std::vector<std::string> unknown;
        std::vector<uint8_t> keys = keyboard::Parse(" g ,H,  Left Shift", ok, &unknown);
        CHECK(ok && keys == (std::vector<uint8_t>{ 'G', 'H', 0xA0 }) && unknown.empty(), "G, H, Left Shift: %zu keys", keys.size());
        keys = keyboard::Parse("NONE", ok);
        CHECK(ok && keys.empty(), "none: no key");
        keys = keyboard::Parse("A, B, A, C, D", ok);
        CHECK(ok && keys == (std::vector<uint8_t>{ 'A', 'B', 'C' }), "the first three, A once: %zu keys", keys.size());
        keys = keyboard::Parse("Foo, Bar", ok, &unknown);
        CHECK(!ok && keys.empty() && unknown.size() == 2, "no key it knows: %zu unknown", unknown.size());
        CHECK(keyboard::Format({ 'G', 0x20 }) == "G, Space" && keyboard::Format({}) == "none", "formatted");
    }

    // [keyboard]'s lines: from the defaults; an empty value or one naming no key keeps them, none takes them away; an
    // unknown control is reported; the lines back are those that differ, in the controls' order.
    {
        std::vector<std::string> problems;
        const keyboard::Mapping m = keyboard::Read({ { "start", "F" }, { "a", "G, H" }, { "b", "" }, { "x", "Nonsense" }, { "lb", "none" },
                                                     { "shoot", "Z" }, { "right_stick_up", "I" } },
            &problems);
        CHECK(m[keyboard::kStart] == (std::vector<uint8_t>{ 'F' }) && m[keyboard::kA] == (std::vector<uint8_t>{ 'G', 'H' }) &&
                m[keyboard::kB] == keyboard::Defaults()[keyboard::kB] && m[keyboard::kX] == keyboard::Defaults()[keyboard::kX] &&
                m[keyboard::kLB].empty() && m[keyboard::kRightStickUp] == (std::vector<uint8_t>{ 'I' }),
            "read");
        CHECK(problems.size() == 3, "problems: %zu (an unknown key, its control's defaults kept, an unknown control)", problems.size());
        const auto lines = keyboard::Lines(m);
        const std::vector<std::pair<std::string, std::string>> expected = { { "a", "G, H" }, { "lb", "none" }, { "start", "F" }, { "right_stick_up", "I" } };
        CHECK(lines == expected, "lines: %zu", lines.size());
        CHECK(keyboard::Lines(keyboard::Defaults()).empty(), "the defaults: no line");
    }

    // The move rule: a key taken by another control leaves the one that had it; add appends unless it's there or full.
    {
        keyboard::Mapping m = keyboard::Defaults();
        bool changed = false;
        CHECK(keyboard::Assign(m, keyboard::kB, 'W', false, &changed) == keyboard::kDpadUp && changed && m[keyboard::kB] == (std::vector<uint8_t>{ 'W' }) &&
                m[keyboard::kDpadUp] == (std::vector<uint8_t>{ 0x26 }),
            "W moved from D-pad Up to B");
        CHECK(keyboard::Assign(m, keyboard::kB, 'W', false, &changed) == keyboard::kControls && !changed, "the same again: no change");
        CHECK(keyboard::Assign(m, keyboard::kA, 'G', true, &changed) == keyboard::kControls && !changed && m[keyboard::kA].size() == 3, "A full: no add");
        CHECK(keyboard::Assign(m, keyboard::kB, 'K', true, &changed) == keyboard::kControls && changed && m[keyboard::kB] == (std::vector<uint8_t>{ 'W', 'K' }),
            "K added to B (its own already)");
    }

    // The sticks from keys: a direction deflects its axis, both of an axis center it, none leaves it free; the clicks are
    // buttons.
    {
        keyboard::Mapping m = keyboard::Defaults();
        m[keyboard::kLeftStickUp] = { 'T' };
        m[keyboard::kLeftStickDown] = { 'G' };
        m[keyboard::kLeftStickLeft] = { 'F' };
        m[keyboard::kRightStickRight] = { 'L' };
        m[keyboard::kRightStickClick] = { 'O' };
        m[keyboard::kLeftStickClick] = { 'R' };
        const auto poll = [&](std::initializer_list<uint8_t> keys) {
            return keyboard::Poll(m, [&](uint8_t key) { return std::find(keys.begin(), keys.end(), key) != keys.end(); });
        };
        keyboard::Pad pad = poll({ 'T', 'F' });
        CHECK(pad.leftY == keyboard::Axis::kPositive && pad.leftX == keyboard::Axis::kNegative && pad.rightX == keyboard::Axis::kFree && pad.any,
            "up and left: a diagonal");
        pad = poll({ 'T', 'G' });
        CHECK(pad.leftY == keyboard::Axis::kCentered && pad.leftX == keyboard::Axis::kFree, "up and down: centered");
        pad = poll({ 'L', 'O', 'R' });
        CHECK(pad.rightX == keyboard::Axis::kPositive && pad.buttons == 0x00C0, "right stick right, both clicks: buttons %04X", pad.buttons);
    }

    // Through settings.ini: the game reads [keyboard] at Load (not as graphics settings, and keyboard names elsewhere
    // count as nothing), keeps it as it is when it saves, and the launcher's SetChanged writes only the controls that
    // differ, after the others' sections, replacing its own lines and keeping the rest.
    {
        const std::string previous = config::DataDirectory();
        const std::filesystem::path directory = std::filesystem::temp_directory_path() / "doa4_keyboard_test";
        std::filesystem::create_directories(directory);
        config::SetDataDirectory(directory.string());
        const std::filesystem::path file = directory / "settings.ini";
        std::ofstream(file, std::ios::binary) << "[graphics]\nmsaa = 4\na = Q\n[keyboard]\n; mine\nstart = F\na = G, H\n[swimsuits]\nswimsuits = 0\n";
        settings::Load();
        CHECK(settings::Keys()[keyboard::kStart] == (std::vector<uint8_t>{ 'F' }) && settings::Keys()[keyboard::kA] == (std::vector<uint8_t>{ 'G', 'H' }) &&
                settings::GetGraphics().msaaSamples == 4,
            "[keyboard] read; a in [graphics] isn't a control");
        settings::Graphics graphics = settings::GetGraphics();
        graphics.anisotropy = 16;
        settings::SetGraphics(graphics);
        settings::Save();
        std::string text;
        {
            std::ifstream in(file, std::ios::binary);
            text.assign((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        }
        CHECK(text.find("[keyboard]\n; mine\nstart = F\na = G, H\n") != std::string::npos, "the game's save keeps [keyboard]:\n%s", text.c_str());

        // The launcher's Save after its Keyboard tab: start back to its default, B on W (moved from D-pad Up).
        settings::file::Options before;
        before.keyboard = keyboard::Lines(settings::Keys());
        keyboard::Mapping keys = settings::Keys();
        keys[keyboard::kStart] = keyboard::Defaults()[keyboard::kStart];
        keyboard::Assign(keys, keyboard::kB, 'W', false);
        settings::file::Options after = before;
        after.keyboard = keyboard::Lines(keys);
        settings::file::Text lines = settings::file::Split(text);
        settings::file::SetChanged(lines.lines, before, after);
        const std::string written = settings::file::Join(lines);
        CHECK(written.find("[keyboard]\n; mine\n" + std::string(keyboard::kComment) + "\na = G, H\nb = W\ndpad_up = Up\n[swimsuits]") != std::string::npos,
            "the launcher's [keyboard]:\n%s", written.c_str());
        // Reset: no line differs, the lines and the comment go, the section stays for its own line.
        after.keyboard = {};
        lines = settings::file::Split(written);
        settings::file::SetChanged(lines.lines, before, after);
        CHECK(settings::file::Join(lines).find("[keyboard]\n; mine\n[swimsuits]") != std::string::npos, "reset:\n%s", settings::file::Join(lines).c_str());
        std::filesystem::remove_all(directory);
        config::SetDataDirectory(previous);
        settings::Load();
        settings::SetGraphics(settings::Graphics{});
    }
}

// ---------------------------------------------------------------------------------------------
// The game's executable from its disc image

static void test_disc_image()
{
    // Something that isn't a disc image.
    const std::filesystem::path fake = std::filesystem::temp_directory_path() / "doa4_not_a_disc.iso";
    {
        std::ofstream out(fake, std::ios::binary);
        const std::vector<char> zeros(256 * 1024, 0);
        out.write(zeros.data(), std::streamsize(zeros.size()));
    }
    std::vector<uint8_t> xex;
    CHECK(disc::ReadExecutable(fake.string(), xex) == disc::Check::kUnreadable, "a file of zeros");
    std::filesystem::remove(fake);

    // The real executable (development checkouts have it in private/): checked, and unpacked into default.pe.
    std::ifstream file("private/default.xex", std::ios::binary | std::ios::ate);
    if (!file)
    {
        printf("  skipped the rest: no private/default.xex\n");
        return;
    }
    xex.resize(size_t(file.tellg()));
    file.seekg(0);
    file.read(reinterpret_cast<char*>(xex.data()), std::streamsize(xex.size()));
    CHECK(disc::IsSupported(xex), "private/default.xex isn't the supported version's");
    std::vector<uint8_t> image;
    CHECK(disc::Unpack(xex, image), "unpacking");
    CHECK(image.size() == PPC_IMAGE_SIZE, "image size 0x%zX", image.size());
    const std::string imageHash = disc::Sha256(image.data(), image.size());
    CHECK(imageHash == "e618f3b02857f4da630407a3c11103bb044432216372a36a3fad6d6f893184ec", "image SHA-256 %s", imageHash.c_str());
    // The image as every player's game runs it: its code and .pdata cleared.
    CHECK(!disc::IsSupportedImage(image), "the image before its code is cleared");
    CHECK(disc::ClearCode(image) && disc::IsSupportedImage(image), "the image, its code cleared: SHA-256 %s", disc::Sha256(image.data(), image.size()).c_str());
    std::vector<uint8_t> changed = xex;
    changed[changed.size() / 2] ^= 1;
    CHECK(!disc::IsSupported(changed), "a changed byte");

    // The disc image itself, if it's in the working directory.
    std::error_code error;
    for (const auto& entry : std::filesystem::directory_iterator(".", error))
    {
        if (entry.path().extension() != ".iso")
            continue;
        std::vector<uint8_t> fromDisc;
        CHECK(disc::ReadExecutable(entry.path().string(), fromDisc) == disc::Check::kOk, "%s", entry.path().string().c_str());
        CHECK(fromDisc == xex, "default.xex from the disc image differs from private/default.xex");
        break;
    }
}

// ---------------------------------------------------------------------------------------------
// Version patches (version_patch.h), made up here: no game data

namespace patchtest
{
    // LZMA as tools\versionpatch.py stores a patch's streams (5 property bytes, then the data, which ends with an end
    // marker), from a coder of literals alone: LZMA's model with the tool's properties (lc 3, lp 0, pb 2), every byte a
    // literal, then the end marker. Enough for made-up patches; the text's stream below, liblzma's, has matches.
    class LiteralLzma
    {
    public:
        static std::vector<uint8_t> Encode(const std::vector<uint8_t>& data)
        {
            if (data.empty())
                return {};
            LiteralLzma coder;
            coder.m_out = { 0x5D, 0x00, 0x00, 0x01, 0x00 }; // lc 3, lp 0, pb 2; a 64 KB dictionary
            std::vector<uint16_t> literals(8 * 0x300, 1024);   // by the previous byte's top 3 bits
            uint16_t isMatch[4] = { 1024, 1024, 1024, 1024 };  // state 0's (literals keep it there), by position & 3
            uint8_t previous = 0;
            for (size_t i = 0; i < data.size(); i++)
            {
                coder.Bit(isMatch[i & 3], 0);
                uint16_t* probabilities = &literals[size_t(previous >> 5) * 0x300];
                uint32_t symbol = 1;
                for (int k = 7; k >= 0; k--)
                {
                    const int bit = data[i] >> k & 1;
                    coder.Bit(probabilities[symbol], bit);
                    symbol = symbol << 1 | bit;
                }
                previous = data[i];
            }
            // The end marker: a match, not a repeat, of length 2 at distance 0xFFFFFFFF. Its decisions' probabilities
            // are fresh but its kind's: not a repeat, the length's choice and 3 low bits, the distance's slot (63, 6
            // bits), 26 direct bits and 4 aligned ones. Then the range coder's last 5 bytes.
            coder.Bit(isMatch[data.size() & 3], 1);
            for (const int bit : { 0, 0, 0, 0, 0, 1, 1, 1, 1, 1, 1 })
                coder.Fresh(bit);
            coder.Direct((1u << 26) - 1, 26);
            for (int k = 0; k < 4; k++)
                coder.Fresh(1);
            for (int k = 0; k < 5; k++)
                coder.ShiftLow();
            return std::move(coder.m_out);
        }

    private:
        void ShiftLow()
        {
            if (uint32_t(m_low) < 0xFF000000u || m_low >> 32)
            {
                uint8_t carried = m_cache;
                do
                {
                    m_out.push_back(uint8_t(carried + uint8_t(m_low >> 32)));
                    carried = 0xFF;
                } while (--m_pending);
                m_cache = uint8_t(uint32_t(m_low) >> 24);
            }
            m_pending++;
            m_low = uint32_t(m_low) << 8;
        }

        void Normalize()
        {
            if (m_range < (1u << 24))
            {
                m_range <<= 8;
                ShiftLow();
            }
        }

        void Bit(uint16_t& probability, int bit)
        {
            const uint32_t bound = (m_range >> 11) * probability;
            if (bit)
            {
                m_low += bound;
                m_range -= bound;
                probability = uint16_t(probability - (probability >> 5));
            }
            else
            {
                m_range = bound;
                probability = uint16_t(probability + ((2048 - probability) >> 5));
            }
            Normalize();
        }

        void Fresh(int bit)
        {
            uint16_t probability = 1024;
            Bit(probability, bit);
        }

        void Direct(uint32_t value, int count)
        {
            while (count--)
            {
                m_range >>= 1;
                if (value >> count & 1)
                    m_low += m_range;
                Normalize();
            }
        }

        std::vector<uint8_t> m_out;
        uint64_t m_low = 0;
        uint32_t m_range = 0xFFFFFFFF;
        uint8_t m_cache = 0;
        uint64_t m_pending = 1; // the cache's byte and the 0xFF bytes after it, not yet written
    };

    // A text of our own (not the game's) and its stream as tools\versionpatch.py stores one: liblzma's, preset 9.
    constexpr char kTextSentence[] = "LZMA test: a version patch's streams decompress with the LZMA SDK's decoder. ";
    constexpr size_t kTextSize = 200;
    constexpr uint8_t kTextLzma[] = {
        0x5D, 0x00, 0x00, 0x00, 0x04, 0x00, 0x26, 0x16, 0x85, 0xBC, 0x45, 0xF1, 0x33, 0x31, 0xEB, 0xA2,
        0xA1, 0x80, 0xD4, 0x0E, 0xF0, 0x34, 0x7D, 0xE8, 0xC7, 0xE4, 0xE7, 0x1E, 0x19, 0xC6, 0x33, 0x84,
        0x90, 0xBB, 0xE6, 0x5B, 0xAA, 0xE0, 0x35, 0xDC, 0x7D, 0xBD, 0x12, 0x01, 0xAC, 0x55, 0x46, 0xF7,
        0xF8, 0x92, 0x1F, 0x50, 0x28, 0x81, 0xB2, 0xD7, 0xE6, 0x82, 0x06, 0xCA, 0x33, 0xA0, 0x09, 0xC7,
        0x0C, 0xF9, 0xB3, 0x3C, 0x20, 0xA9, 0x01, 0x0A, 0xAC, 0xAF, 0xE7, 0x7B, 0x0A, 0x39, 0x2C, 0x19,
        0x4B, 0x3F, 0xFD, 0xED, 0x97, 0x80,
    };

    std::vector<uint8_t> Text()
    {
        std::string text;
        while (text.size() < kTextSize)
            text += kTextSentence;
        return std::vector<uint8_t>(text.begin(), text.begin() + kTextSize);
    }

    struct Op
    {
        uint8_t operation; // 0 copy, 1 add, 2 insert, 3 skip
        int64_t seek;
        uint64_t length;
    };

    // A piece as the patch file has it, before its streams are compressed; and what can be wrong with it.
    struct Piece
    {
        std::string name;
        std::vector<uint8_t> source, result; // their sizes and SHA-256s
        std::vector<Op> ops;
        std::vector<uint8_t> difference, insert;
        uint32_t engine = 4;               // ops-lzma
        patch::Font font;
        std::vector<std::pair<uint64_t, uint64_t>> unclaimed; // offset, length
        bool wrongResult = false;          // a result SHA-256 that isn't the result's
        uint64_t resultSize = 0;           // a result size told instead of the result's (0: the result's)
        int64_t sizeOff[3] = {};           // the streams' sizes told wrong by this much
        size_t storedCut[3] = {};          // the streams' compressed bytes cut short by this much
    };

    template <typename T>
    void Put(std::vector<uint8_t>& out, T value)
    {
        const auto* bytes = reinterpret_cast<const uint8_t*>(&value);
        out.insert(out.end(), bytes, bytes + sizeof(T));
    }

    std::vector<uint8_t> File(const std::vector<Piece>& pieces)
    {
        std::vector<uint8_t> out = { 'V', 'P', 'A', 'T' };
        Put<uint32_t>(out, 1);
        Put<uint32_t>(out, uint32_t(pieces.size()));
        Put<uint64_t>(out, 0);
        for (const Piece& piece : pieces)
        {
            Put<uint16_t>(out, uint16_t(piece.name.size()));
            out.insert(out.end(), piece.name.begin(), piece.name.end());
            Put<uint64_t>(out, piece.source.size());
            patch::Sha256 hash = patch::Hash(piece.source.data(), piece.source.size());
            out.insert(out.end(), hash.begin(), hash.end());
            Put<uint64_t>(out, piece.resultSize ? piece.resultSize : piece.result.size());
            hash = patch::Hash(piece.result.data(), piece.result.size());
            hash[0] ^= piece.wrongResult ? 1 : 0;
            out.insert(out.end(), hash.begin(), hash.end()); // the result's
            out.insert(out.end(), hash.begin(), hash.end()); // the target's
            Put<uint32_t>(out, uint32_t(piece.unclaimed.size()));
            for (const auto& [offset, length] : piece.unclaimed)
            {
                Put<uint64_t>(out, offset);
                Put<uint64_t>(out, length);
            }
            Put<uint32_t>(out, 0); // kept
            Put<uint32_t>(out, piece.engine);
            for (const uint32_t value : { piece.font.mode, piece.font.entry, piece.font.sourceTable, piece.font.sourcePages, piece.font.targetTable,
                     piece.font.targetPages })
                Put<uint32_t>(out, value);
            std::vector<uint8_t> control;
            for (const Op& op : piece.ops)
            {
                control.push_back(op.operation);
                Put<int64_t>(control, op.seek);
                Put<uint64_t>(control, op.length);
            }
            Put<uint32_t>(out, 3);
            const std::vector<uint8_t>* streams[3] = { &control, &piece.difference, &piece.insert };
            for (int i = 0; i < 3; i++)
            {
                std::vector<uint8_t> stored = LiteralLzma::Encode(*streams[i]);
                stored.resize(stored.size() - std::min(stored.size(), piece.storedCut[i]));
                Put<uint64_t>(out, stored.size());
                Put<uint64_t>(out, uint64_t(int64_t(streams[i]->size()) + piece.sizeOff[i]));
                out.insert(out.end(), stored.begin(), stored.end());
            }
        }
        return out;
    }

    // Reads a patch and applies its first piece to `source`: empty, or what's wrong.
    std::string ReadAndApply(const std::vector<Piece>& pieces, const std::vector<uint8_t>& source, std::vector<uint8_t>* result = nullptr)
    {
        patch::Patch patch;
        if (std::string problem = patch::Read(File(pieces), patch); !problem.empty())
            return "read: " + problem;
        std::vector<uint8_t> out;
        std::string problem = patch::Apply(patch.pieces[0], source, out);
        if (result)
            *result = std::move(out);
        return problem;
    }

    // A disc image (a plain XISO) holding one file.
    bool WriteDiscImage(const std::filesystem::path& path, const std::string& name, const std::vector<uint8_t>& data)
    {
        constexpr size_t kSector = 2048;
        std::vector<uint8_t> image(34 * kSector + (data.size() + kSector - 1) / kSector * kSector);
        uint8_t* descriptor = image.data() + 32 * kSector;
        memcpy(descriptor, "MICROSOFT*XBOX*MEDIA", 20);
        const uint32_t rootSector = 33, rootSize = kSector, fileSector = 34, fileSize = uint32_t(data.size());
        memcpy(descriptor + 20, &rootSector, 4);
        memcpy(descriptor + 24, &rootSize, 4);
        uint8_t* root = image.data() + 33 * kSector;
        memset(root, 0xFF, kSector); // padding after the one entry
        memset(root, 0, 4);          // no left or right entries
        memcpy(root + 4, &fileSector, 4);
        memcpy(root + 8, &fileSize, 4);
        root[12] = 0x20;
        root[13] = uint8_t(name.size());
        memcpy(root + 14, name.data(), name.size());
        memcpy(image.data() + 34 * kSector, data.data(), data.size());
        std::ofstream out(path, std::ios::binary);
        out.write(reinterpret_cast<const char*>(image.data()), std::streamsize(image.size()));
        return bool(out);
    }

    void SetBe32(std::vector<uint8_t>& data, size_t offset, uint32_t value)
    {
        for (int i = 0; i < 4; i++)
            data[offset + i] = uint8_t(value >> (24 - 8 * i));
    }
}

// ---------------------------------------------------------------------------------------------
// DOAX2's swimsuits (swimsuit/swimsuits.h, swimsuit/tnmodel.h)

// The bytes a composed file serves, its extents from the disc read from `disc`, those from host files from the files;
// empty if its extents don't follow each other or lie outside their sources.
static std::vector<uint8_t> ServeComposed(const vfs::ComposedFile& file, const std::vector<uint8_t>& disc)
{
    using From = vfs::ComposedFile::Extent::From;
    std::vector<uint8_t> out;
    std::vector<std::vector<uint8_t>> hosts;
    for (const std::string& host : file.hosts)
    {
        std::ifstream in(host, std::ios::binary);
        hosts.emplace_back((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    }
    for (const auto& e : file.extents)
    {
        const std::vector<uint8_t>* source = e.from == From::kDisc ? &disc
            : e.from == From::kMemory                              ? &file.memory
            : e.from == From::kHost                                ? (e.host < hosts.size() ? &hosts[e.host] : &disc)
                                                                   : nullptr;
        if (e.from == From::kHost && e.host >= hosts.size())
            return {};
        if (e.from == From::kSource)
        {
            std::vector<uint8_t> bytes(size_t(e.length));
            if (e.offset != out.size() || e.host >= file.sources.size() || !file.sources[e.host]->Read(e.at, bytes.data(), uint32_t(e.length)))
                return {};
            out.insert(out.end(), bytes.begin(), bytes.end());
            continue;
        }
        if (e.offset != out.size() || (source && (e.at > source->size() || e.length > source->size() - e.at)))
            return {};
        if (source)
            out.insert(out.end(), source->begin() + ptrdiff_t(e.at), source->begin() + ptrdiff_t(e.at + e.length));
        else
            out.insert(out.end(), size_t(e.length), uint8_t(0));
    }
    return out.size() == file.size ? out : std::vector<uint8_t>();
}

// The swimsuits' thumbnails (tnmodel::Thumbnailer): the texture decoder on synthetic DXT1 and 8888 textures, linear and
// tiled, and what can't be drawn refused. (The renderer itself draws the DOAX2 disc's models: checked in the game.)
static void test_swimsuit_thumbnails()
{
    // A fetch constant: tiled, the pitch in 32s, the format and its byte order, the size.
    const auto fetch = [](bool tiled, uint32_t pitch, uint32_t format, uint32_t endian, uint32_t width, uint32_t height) {
        return std::vector<uint32_t>{ (tiled ? 0x80000000u : 0) | (pitch / 32) << 22, format | endian << 6, (width - 1) | (height - 1) << 13, 0, 0, 0 };
    };
    // DXT1, linear, 4x4, its 16-bit words swapped (as the GPU reads them): red and blue, and the two colors between.
    const std::vector<uint8_t> dxt1 = { 0xF8, 0x00, 0x00, 0x1F, 0x00, 0xE4, 0x00, 0x00 };
    tnmodel::Picture p = tnmodel::DecodeTextureLevel(fetch(false, 32, 18, 1, 4, 4), dxt1);
    const auto texel = [&](uint32_t x, uint32_t y) {
        const uint8_t* t = &p.rgba[(size_t(y) * p.width + x) * 4];
        return uint32_t(t[0]) << 24 | uint32_t(t[1]) << 16 | uint32_t(t[2]) << 8 | t[3];
    };
    CHECK(p.error.empty() && p.width == 4 && p.height == 4 && texel(0, 0) == 0xFF0000FF && texel(1, 0) == 0x0000FFFF && texel(2, 0) == 0xAA0055FF &&
            texel(3, 0) == 0x5500AAFF && texel(0, 1) == 0xFF0000FF,
        "DXT1's four colors: %08X %08X %08X %08X", p.rgba.empty() ? 0 : texel(0, 0), p.rgba.empty() ? 0 : texel(1, 0), p.rgba.empty() ? 0 : texel(2, 0),
        p.rgba.empty() ? 0 : texel(3, 0));
    // Its first color not the larger: three colors and transparent black.
    p = tnmodel::DecodeTextureLevel(fetch(false, 32, 18, 1, 4, 4), { 0x00, 0x1F, 0xF8, 0x00, 0x00, 0x03, 0x00, 0x00 });
    CHECK(p.error.empty() && texel(0, 0) == 0x00000000 && texel(1, 0) == 0x0000FFFF, "DXT1's transparent texel: %08X",
        p.rgba.empty() ? 0 : texel(0, 0));
    // 8888, linear: in memory as the GPU reads it, its 32-bit words swapped (endian 2) or not (a, b, g, r).
    p = tnmodel::DecodeTextureLevel(fetch(false, 32, 6, 2, 2, 1), { 10, 20, 30, 40, 50, 60, 70, 80 });
    CHECK(p.error.empty() && texel(0, 0) == 0x0A141E28 && texel(1, 0) == 0x323C4650);
    p = tnmodel::DecodeTextureLevel(fetch(false, 32, 6, 0, 2, 1), { 10, 20, 30, 40, 50, 60, 70, 80 });
    CHECK(p.error.empty() && texel(0, 0) == 0x281E140A);
    // 8888, tiled, 32x32: Xenos' tiling puts the second row's first texel fifth in memory (a linear one, 33rd).
    std::vector<uint8_t> tiled(32 * 32 * 4);
    for (size_t k = 0; k < 32 * 32; ++k)
        tiled[k * 4] = uint8_t(k); // its alpha, in the word's first byte unswapped
    p = tnmodel::DecodeTextureLevel(fetch(true, 32, 6, 0, 32, 32), tiled);
    CHECK(p.error.empty() && p.rgba[3] == 0 && p.rgba[4 + 3] == 1 && p.rgba[32 * 4 + 3] == 4, "tiled texels (1, 0) %u, (0, 1) %u",
        p.rgba.empty() ? 0 : p.rgba[4 + 3], p.rgba.empty() ? 0 : p.rgba[32 * 4 + 3]);
    p = tnmodel::DecodeTextureLevel(fetch(false, 32, 6, 0, 32, 32), tiled);
    CHECK(p.error.empty() && p.rgba[32 * 4 + 3] == 32, "linear, the second row's first texel is the 33rd");
    // Data that ends early leaves texels transparent; another format, or a fetch constant not six words, refused.
    p = tnmodel::DecodeTextureLevel(fetch(false, 32, 18, 1, 8, 4), dxt1);
    CHECK(p.error.empty() && texel(0, 0) == 0xFF0000FF && texel(4, 0) == 0);
    CHECK(!tnmodel::DecodeTextureLevel(fetch(false, 32, 7, 0, 4, 4), dxt1).error.empty());
    CHECK(!tnmodel::DecodeTextureLevel({ 1, 2, 3 }, dxt1).error.empty());

    // A body that isn't one, and a swimsuit that isn't one, refused.
    const std::vector<uint8_t> junk(4096, 0xAB), xpr = { 'X', 'P', 'R', '2', 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xFF, 0xFF, 0xFF };
    tnmodel::Thumbnailer bad(junk);
    CHECK(!bad.Error().empty() && !bad.Render(xpr, {}, 64, 64).error.empty() && bad.Render(xpr, {}, 64, 64).rgba.empty());
    tnmodel::Thumbnailer header(xpr);
    CHECK(!header.Error().empty());
    // No thumbnails without the swimsuits composed changeable.
    swimsuits::WantThumbnails({ { "kas", "wertwo.afs:26" } });
    CHECK(swimsuits::ThumbnailsReady() == 0 && !swimsuits::GetThumbnail("kas", "wertwo.afs:26") && !swimsuits::ThumbnailFailed("kas", "wertwo.afs:26"));
}

// Material 59's maps (swimsuit/highlights.h), when private/default.pe is there: pixel shader E3AAA66C333F05A9's variant
// made from the executable's, three instructions changed (six dwords), as its disassembly shows them, a temp more,
// translated whole; other microcode refused; and the substitute swaps that shader's loads (guest byte order) for the
// variant's and leaves another pixel shader, and a vertex shader of its size, as they are.
static void test_highlight_variant()
{
    std::ifstream file("private/default.pe", std::ios::binary);
    if (!file)
    {
        printf("  skipped: no private/default.pe\n");
        return;
    }
    const std::vector<uint8_t> image((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    std::vector<uint32_t> original, other;
    for (const gpu::shader::ShaderBinary& binary : gpu::shader::FindShaderBinaries(image.data(), image.size()))
    {
        if (binary.stage != gpu::ShaderStage::kPixel)
            continue;
        const uint64_t hash = gpu::shader::HashUcode(binary.ucode.data(), uint32_t(binary.ucode.size()));
        if (hash == swimsuits::kHighlightShader && original.empty())
            original = binary.ucode;
        if (hash == 0xC6D34C8112FFD494ull && other.empty())
            other = binary.ucode;
    }
    CHECK(original.size() == 285 && !other.empty(), "E3AAA66C (%zu dwords) and C6D34C81 (%zu) in the executable", original.size(), other.size());
    if (original.size() != 285 || other.empty())
        return;
    std::vector<uint32_t> variant = original;
    CHECK(swimsuits::HighlightVariant(variant) && gpu::shader::HashUcode(variant.data(), uint32_t(variant.size())) == swimsuits::kHighlightVariant,
        "the variant made, its hash %016llX", (unsigned long long)gpu::shader::HashUcode(variant.data(), uint32_t(variant.size())));
    std::vector<size_t> changed;
    for (size_t i = 0; i < variant.size(); ++i)
        if (variant[i] != original[i])
            changed.push_back(i);
    CHECK((changed == std::vector<size_t>{ 123, 125, 159, 160, 229, 230 }), "%zu dwords changed", changed.size());
    const gpu::shader::ParsedShader a = gpu::shader::Parse(gpu::ShaderStage::kPixel, original.data(), uint32_t(original.size()));
    const gpu::shader::ParsedShader b = gpu::shader::Parse(gpu::ShaderStage::kPixel, variant.data(), uint32_t(variant.size()));
    CHECK(a.valid && b.valid && b.tempCount == a.tempCount + 1 && b.textures.size() == a.textures.size() && b.cf.size() == a.cf.size(),
        "parsed: %u and %u temps", a.tempCount, b.tempCount);
    // The disassemblies differ in the header's line and those of the three instructions alone.
    const auto lines = [](const std::string& text) {
        std::vector<std::string> out;
        for (size_t at = 0; at < text.size();)
        {
            const size_t end = std::min(text.find('\n', at), text.size());
            out.push_back(text.substr(at, end - at));
            at = end + 1;
        }
        return out;
    };
    const std::vector<std::string> la = lines(gpu::shader::Disassemble(a)), lb = lines(gpu::shader::Disassemble(b));
    std::vector<std::string> differ;
    for (size_t i = 0; i < la.size() && i < lb.size(); ++i)
        if (la[i] != lb[i])
            differ.push_back(lb[i]);
    CHECK(la.size() == lb.size() && differ.size() == 4 && differ[1].find("alu  max r1.__zw, r0.xyzw, r0.xyzw") != std::string::npos &&
            differ[2].find("tfetch2D r10.xyz_, r1.zwz, tf3") != std::string::npos &&
            differ[3].find("alu  mad r7.xyz_, r10.xyzw, r7.wwww, r7.xyzz") != std::string::npos,
        "%zu lines differ", differ.size());
    const gpu::shader::HlslResult hlsl = gpu::shader::TranslateToHlsl(b);
    CHECK(!hlsl.source.empty() && hlsl.unsupported.empty(), "the variant translated");
    std::vector<uint32_t> refused = other;
    CHECK(!swimsuits::HighlightVariant(refused) && refused == other, "another shader refused");
    // The substitute, on the shaders as the game loads them (guest byte order).
    const auto guest = [](std::vector<uint32_t> v) {
        for (uint32_t& d : v)
            d = __builtin_bswap32(d);
        return v;
    };
    const std::vector<uint32_t> loaded = guest(original), loadedOther = guest(other), loadedAgain = guest(original);
    const uint32_t* ucode = loaded.data();
    uint32_t dwords = 285;
    swimsuits::SubstituteHighlightShader(gpu::ShaderStage::kVertex, ucode, dwords);
    CHECK(ucode == loaded.data() && dwords == 285, "a vertex shader of its size left as it is");
    ucode = loadedOther.data();
    dwords = uint32_t(loadedOther.size());
    swimsuits::SubstituteHighlightShader(gpu::ShaderStage::kPixel, ucode, dwords);
    CHECK(ucode == loadedOther.data() && dwords == loadedOther.size(), "another pixel shader left as it is");
    for (const std::vector<uint32_t>* load : { &loaded, &loadedAgain })
    {
        ucode = load->data();
        dwords = 285;
        swimsuits::SubstituteHighlightShader(gpu::ShaderStage::kPixel, ucode, dwords);
        CHECK(ucode != load->data() && dwords == 285 && guest(std::vector<uint32_t>(ucode, ucode + 285)) == variant, "E3AAA66C's load is the variant's");
    }
}

// DOAX2's springs on a converted chest (swimsuit/breasts.h; analysis/doax2_swimsuits.md, Milestones 25 and 26): their
// frames at dt 0.5 on a synthetic motion of three joints of their own (two swinging upper arms on a bobbing, turning
// chest that drops 4 cm in a frame and rises 3 cm in another) against milestone 11's model of DOAX2's springs
// (x2model.py, gated on DOAX2's own logs), as the notes' m26_scripts\springref32.py prints it, the state kept in floats
// between frames as the hook keeps it: each breast's Y, the shared X and Z, the first block's counter (which fires at
// the jolts and the bob's sharpest turns) and its coupling factor; the reset and the steps' rhythm; a frame on a broken
// joint; the weights' patterns and signs (n = 5); and the converter's midline ramp.
static void test_swimsuit_breasts()
{
    namespace breasts = swimsuits::breasts;
    constexpr double kPi = 3.141592653589793;
    using Rows = std::array<std::array<double, 3>, 3>;
    const auto mul = [](const Rows& a, const Rows& b) {
        Rows r{};
        for (int i = 0; i < 3; i++)
            for (int j = 0; j < 3; j++)
                r[i][j] = a[i][0] * b[0][j] + a[i][1] * b[1][j] + a[i][2] * b[2][j];
        return r;
    };
    const auto chest = [&](int n, double t[3]) {
        const double th = 0.14 * std::sin(2 * kPi * n / 60.0), ph = n >= 120 ? 0.2 : 0.0;
        const Rows ry = { { { std::cos(th), 0.0, -std::sin(th) }, { 0.0, 1.0, 0.0 }, { std::sin(th), 0.0, std::cos(th) } } };
        const Rows rx = { { { 1.0, 0.0, 0.0 }, { 0.0, std::cos(ph), std::sin(ph) }, { 0.0, -std::sin(ph), std::cos(ph) } } };
        const double jolt = (n >= 80 ? -0.04 : 0.0) + (n >= 200 ? 0.03 : 0.0);
        t[0] = 0.02 * std::sin(2 * kPi * n / 30.0);
        t[1] = 1.2 + 0.03 * std::sin(2 * kPi * n / 20.0) + jolt;
        t[2] = 0.01 * n / 60.0;
        return mul(ry, rx);
    };
    // As the guest holds it: floats, the world matrix the identity.
    const auto guest = [](const Rows& r, const double t[3]) {
        float m[16] = {}, w[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 };
        for (int i = 0; i < 3; i++)
            for (int j = 0; j < 3; j++)
                m[i * 4 + j] = float(r[i][j]);
        for (int c = 0; c < 3; c++)
            m[12 + c] = float(t[c]);
        m[15] = 1.0f;
        return breasts::Compose(m, w);
    };
    // Joints 8 and 14 (an upper arm each, turned about its z in the chest's frame, swinging) and 0 (the chest).
    const auto joints = [&](int n, breasts::Joint out[3]) {
        double t0[3];
        const Rows r0 = chest(n, t0);
        for (int side = 0; side < 2; side++)
        {
            const double o[3] = { side ? -0.13 : 0.13, 0.22, -0.03 };
            const double a = side ? 1.2 - 0.25 * std::sin(2 * kPi * n / 50.0) : -1.2 + 0.3 * std::sin(2 * kPi * n / 45.0);
            const Rows rz = { { { std::cos(a), std::sin(a), 0.0 }, { -std::sin(a), std::cos(a), 0.0 }, { 0.0, 0.0, 1.0 } } };
            double t[3];
            for (int c = 0; c < 3; c++)
                t[c] = o[0] * r0[0][c] + o[1] * r0[1][c] + o[2] * r0[2][c] + t0[c];
            out[side] = guest(mul(rz, r0), t);
        }
        out[2] = guest(r0, t0);
    };
    struct Reference
    {
        int frame;
        double ya, yb, x, z;
        int32_t counter;
        double c;
    };
    static constexpr Reference kReference[] = {
        { 0, 0.0031882111728190545, 0.0031882111728190545, 0.0, 0.0, 0, 0.015 },
        { 1, 0.006376422345638109, 0.006376422345638109, 0.0, 0.0, 0, 0.0225 },
        { 2, 0.02094363702945916, -0.0024961906763324984, 0.06576084365643657, 0.0005018221861580741, 0, 0.0225 },
        { 3, 0.03551085171328021, -0.011368803698303105, 0.13152168731287314, 0.0010036443723161481, 0, 0.02625 },
        { 4, 0.05562215205539022, -0.029428318388445847, 0.249016674352195, 0.0023446978693117387, 0, 0.02625 },
        { 10, -0.07246279909314902, -0.16979030320037322, 0.5998874290570058, 0.003975410556060703, 0, 0.02953125 },
        { 59, -0.2365871400397561, -0.05471430943796902, 1.0, 5.9015563620993454e-05, 9, 0.0 },
        { 79, -0.27970394668899, 0.3740594539596581, -0.7134127281040656, -0.007047915273318376, 0, 0.015 },
        { 80, -0.3551493623381093, 0.3658537665495296, -0.8152322138964004, -0.00667565718156856, 0, 0.015 },
        { 81, -0.43059477798722856, 0.35764807913940105, -0.9170516996887352, -0.006303399089818745, 0, 0.0225 },
        { 82, -0.49237039899423, 0.29050969785327146, -0.9585258498443676, -0.005340311880231659, 0, 0.0225 },
        { 83, -0.5541460200012315, 0.22337131656714188, -1.0, -0.004377224670644574, 0, 0.02625 },
        { 90, -0.48416445506184885, -0.4127736508627805, -0.7647551211455067, 0.0023358347738861853, 0, 0.02953125 },
        { 100, 0.10056054370249169, -0.6759795874455085, -0.07934737431325341, 0.00036497571470834017, 0, 0.0299853515625 },
        { 119, 0.2474377503090316, 0.375578651037832, 1.0, -0.0005923645758546881, 0, 0.029999985694885253 },
        { 120, 0.2402202993942828, 0.3875792125168845, 0.9937115040254179, -0.0004750784882638861, 0, 0.029999985694885253 },
        { 121, 0.233002848479534, 0.39957977399593697, 0.9874230080508356, -0.0003577924006730841, 9, 0.0 },
        { 150, 0.26025720113662526, -0.5825002383512927, -0.7641909657775774, 0.051288459969368067, 0, 0.015 },
        { 199, 0.08467796794593588, -0.1810754828180947, -0.6764360286211643, 0.08248025444899626, 0, 0.029999999552965163 },
        { 200, 0.17617400772461494, -0.09588419745017501, -0.7756747760749066, 0.07796118921836044, 0, 0.029999999552965163 },
        { 201, 0.26767004750329404, -0.010692912082255309, -0.874913523528649, 0.07344212398772462, 9, 0.0 },
        { 202, 0.4170122078831667, 0.1131671254947416, -0.9374567617643246, 0.06230740661823499, 9, 0.0 },
        { 230, -0.9060853620424807, 0.5499214522356626, 0.614317100219738, 0.10466024514245341, 0, 0.028124999999999997 },
        { 299, 0.13354202606838145, -0.3112409831171427, 0.9996988752190945, 0.09940370914057073, 0, 0.015 },
    };
    uint8_t state[breasts::kStateSize] = {}; // as the converted morph's catalog holds it: zero, so reset at the first frame
    double worst = 0.0, worstC = 0.0;
    size_t next = 0, counters = 0;
    for (int n = 0; n < 300; n++)
    {
        breasts::Springs s;
        breasts::Load(s, state);
        breasts::Joint j[3];
        joints(n, j);
        breasts::Frame(s, j);
        breasts::Store(s, state);
        if (next < std::size(kReference) && kReference[next].frame == n)
        {
            const Reference& r = kReference[next];
            worst = std::max({ worst, std::fabs(s.out[0] - r.ya), std::fabs(s.out[1] - r.yb), std::fabs(s.out[2] - r.x), std::fabs(s.out[3] - r.z) });
            worstC = std::max(worstC, std::fabs(s.block[0].c - r.c));
            counters += s.block[0].counter == r.counter;
            ++next;
        }
    }
    CHECK(next == std::size(kReference) && worst < 1e-5, "against DOAX2's model: %.2e at most", worst);
    CHECK(counters == std::size(kReference) && worstC < 1e-6, "the counter and the coupling: %zu of %zu, %.2e", counters, std::size(kReference), worstC);

    // A reset: each anchor's place now, the accumulator at 1, then a step on each of two frames and one every second
    // frame after.
    breasts::Joint j[3];
    joints(0, j);
    breasts::Springs s;
    breasts::Frame(s, j);
    CHECK(s.running && s.acc == 0.5 && s.out[2] == 0.0 && s.out[3] == 0.0 && s.block[0].c == 0.015, "the reset's frame: %g, %g", s.acc, s.out[2]);
    const double pos = s.block[0].pos[1];
    joints(1, j);
    breasts::Frame(s, j);
    CHECK(s.acc == 0.0 && s.block[0].prev[1] == pos && s.out[0] == pos, "the next frame steps, its output the step before");
    const double stepped = s.block[0].pos[1];
    joints(2, j);
    breasts::Frame(s, j);
    CHECK(s.acc == 0.5 && s.block[0].pos[1] == stepped && s.out[0] == s.block[0].prev[1] + 0.5 * (s.block[0].pos[1] - s.block[0].prev[1]),
        "the one after holds, halfway");
    // The state's bytes round-trip (floats, the counter a word), the rest zero.
    uint8_t bytes[breasts::kStateSize];
    memset(bytes, 0xCD, sizeof bytes);
    s.block[1].counter = 7;
    breasts::Store(s, bytes);
    breasts::Springs t;
    breasts::Load(t, bytes);
    CHECK(t.running && t.acc == s.acc && t.block[0].pos[1] == double(float(s.block[0].pos[1])) && t.out[1] == double(float(s.out[1])) &&
            t.block[2].anchor[2] == double(float(s.block[2].anchor[2])) && t.block[1].counter == 7 && t.block[0].c == double(float(s.block[0].c)),
        "the state's bytes");
    CHECK(bytes[breasts::kStateSize - 1] == 0 && bytes[228] == 0, "the unused bytes zero");
    s.running = false;
    breasts::Store(s, bytes);
    CHECK(bytes[0] == 0 && bytes[1] == 0 && bytes[2] == 0 && bytes[3] == 0, "a reset asked: word 0 zero");
    // A counter that isn't one of ours: a reset.
    breasts::Springs v = t;
    v.block[0].counter = 11;
    joints(3, j);
    breasts::Frame(v, j);
    CHECK(v.running && v.acc == 0.5 && v.block[0].counter == 0, "a counter out of its range: a reset");
    // A joint that isn't finite: nothing, and a reset at the next frame.
    breasts::Springs u;
    joints(4, j);
    breasts::Frame(u, j);
    joints(5, j);
    j[1].t[0] = std::nan("");
    breasts::Frame(u, j);
    CHECK(u.out[0] == 0.0 && u.out[1] == 0.0 && u.out[2] == 0.0 && !u.running, "a broken joint: %g", u.out[1]);
    joints(6, j);
    breasts::Frame(u, j);
    CHECK(u.running && u.acc == 0.5, "then a reset");

    // The weights: the rest, side A's up (8) for Ya < 0 else its down (7), side B's up (10) or down (9) likewise, DOAX2's
    // +x (3) for X >= 0 else -x (4), +z (5) for Z > 0 else -z (6), the rest's what's left of 1.
    const breasts::Blend a = breasts::Weights(-0.25, 0.125, 0.5, -0.0625);
    CHECK(a.pattern[0] == 0 && a.pattern[1] == 8 && a.pattern[2] == 9 && a.pattern[3] == 3 && a.pattern[4] == 6 && a.weight[0] == 0.0625f &&
            a.weight[1] == 0.25f && a.weight[2] == 0.125f && a.weight[3] == 0.5f && a.weight[4] == 0.0625f,
        "weights %g %g %g %g %g", a.weight[0], a.weight[1], a.weight[2], a.weight[3], a.weight[4]);
    const breasts::Blend b = breasts::Weights(0.75, -0.5, -0.5, 0.5);
    CHECK(b.pattern[1] == 7 && b.pattern[2] == 10 && b.pattern[3] == 4 && b.pattern[4] == 5 && b.weight[0] == -1.25f, "beyond 1: %g", b.weight[0]);
    const breasts::Blend c = breasts::Weights(-0.0, 0.0, -0.0, 0.0);
    CHECK(c.pattern[1] == 7 && c.pattern[2] == 9 && c.pattern[3] == 3 && c.pattern[4] == 6 && c.weight[0] == 1.0f,
        "at rest: Y -0 takes down, X -0 takes +x as DOAX2's, Z 0 takes -z");
    for (const uint32_t p : b.pattern)
        CHECK(p < tnmodel::kMotionPatterns, "pattern %u within the morph's", p);

    // The converter's midline ramp (tnmodel::SideShare, which patterns 7 to 10 are made with): side A's whole beyond 3 cm on
    // +x, side B's beyond 3 cm on -x, linear between, the two sides' shares summing to 1; so with both breasts' weights the
    // same, side A's pattern and side B's give the whole target's displacement, as DOA4's one weight did.
    CHECK(tnmodel::SideShare(0.03) == 1.0 && tnmodel::SideShare(0.5) == 1.0 && tnmodel::SideShare(-0.03) == 0.0 && tnmodel::SideShare(-0.5) == 0.0 &&
            tnmodel::SideShare(0.0) == 0.5 && tnmodel::SideShare(0.015) == 0.75,
        "the ramp's ends and middle: %g %g %g", tnmodel::SideShare(0.03), tnmodel::SideShare(0.0), tnmodel::SideShare(0.015));
    double sum = 0.0, step = 0.0, whole = 0.0;
    double last = tnmodel::SideShare(-0.04);
    for (int i = -400; i <= 400; i++)
    {
        const double x = i * 0.0001, r = tnmodel::SideShare(x);
        sum = std::max(sum, std::fabs(r + (1.0 - r) - 1.0));
        step = std::max(step, std::fabs(r - last));
        last = r;
        // A vertex's displacement of 41.8 mm (DOAX2's up, on average) at weight 0.6 on both sides.
        const double d = 0.0418, w = 0.6;
        whole = std::max(whole, std::fabs(w * (d * r) + w * (d * (1.0 - r)) - w * d));
    }
    CHECK(sum < 1e-15 && step <= 0.0001 / 0.06 + 1e-12 && whole < 1e-15, "the ramp: sums %.1e, steps %.2e, the whole %.1e", sum, step, whole);
}

// The skin under a swimsuit's cloth held back (tnmodel::CoverFactor and CoverFade, by which the converter holds each place
// of the skin under the cloth; analysis/doax2_swimsuits.md, Milestone 34): a place keeps its whole motion relative to the
// cloth over it where the farthest the blends take it stays 1 mm inside the ball no cloth reaches (its distance to the
// nearest cloth), else just that much of it; so under every blend the runtime makes (each of the four weights within
// [0, 1] on one of its two patterns: swimsuit/breasts.h's Weights), a held place stays that far inside the ball. The hold
// fades to none at the cloth's open edge, whole from 20 mm on.
static void test_swimsuit_cover()
{
    CHECK(tnmodel::CoverFactor(0.010, 0.005) == 1.0 && tnmodel::CoverFactor(0.010, 0.009) == 1.0, "room enough: the whole motion");
    CHECK(std::fabs(tnmodel::CoverFactor(0.010, 0.018) - 0.5) < 1e-12, "9 mm of room for 18 mm: half (%g)", tnmodel::CoverFactor(0.010, 0.018));
    CHECK(tnmodel::CoverFactor(0.0005, 0.004) == 0.0 && tnmodel::CoverFactor(0.001, 0.004) == 0.0, "within the margin: none");
    // Places with random relative displacements (each weight's two patterns, up to 3 cm a coordinate) and distances (up
    // to 3 cm): at each of the blends' 81 corners and at random weights, the held place within its ball less the margin.
    uint64_t seed = 34;
    const auto random = [&seed] {
        seed = seed * 6364136223846793005ull + 1442695040888963407ull;
        return double(seed >> 11) / double(1ull << 53);
    };
    double worst = -1.0, least = 1.0;
    int held = 0;
    for (int place = 0; place < 4000; ++place)
    {
        double v[4][2][3];
        double most = 0.0;
        for (int c = 0; c < 4; ++c)
        {
            double longest = 0.0;
            for (int j = 0; j < 2; ++j)
            {
                for (int k = 0; k < 3; ++k)
                    v[c][j][k] = (random() - 0.5) * 0.06;
                longest = std::max(longest, std::sqrt(v[c][j][0] * v[c][j][0] + v[c][j][1] * v[c][j][1] + v[c][j][2] * v[c][j][2]));
            }
            most += longest;
        }
        const double distance = random() * 0.03, factor = tnmodel::CoverFactor(distance, most);
        least = std::min(least, factor);
        held += factor < 1.0;
        for (int blend = 0; blend < 81 + 200; ++blend)
        {
            double p[3] = { 0.0, 0.0, 0.0 };
            for (int c = 0, digit = blend; c < 4; ++c, digit /= 3)
            {
                const bool corner = blend < 81;
                const double w = corner ? (digit % 3 == 0 ? 0.0 : 1.0) : random();
                const int j = corner ? (digit % 3 == 2 ? 1 : 0) : (random() < 0.5 ? 0 : 1);
                for (int k = 0; k < 3; ++k)
                    p[k] += w * v[c][j][k];
            }
            const double reach = factor * std::sqrt(p[0] * p[0] + p[1] * p[1] + p[2] * p[2]);
            worst = std::max(worst, reach - std::max(0.0, distance - 0.001));
        }
    }
    CHECK(worst <= 1e-15 && held > 1000 && least == 0.0, "a held place past its ball less the margin by %g m (%d held, the least %g)", worst, held,
        least);
    // The fade.
    CHECK(tnmodel::CoverFade(0.0, 0.25) == 1.0 && tnmodel::CoverFade(0.02, 0.25) == 0.25 && tnmodel::CoverFade(0.5, 0.25) == 0.25 &&
            std::fabs(tnmodel::CoverFade(0.01, 0.0) - 0.5) < 1e-12 && tnmodel::CoverFade(0.007, 1.0) == 1.0,
        "the fade's ends and middle: %g %g %g", tnmodel::CoverFade(0.0, 0.25), tnmodel::CoverFade(0.02, 0.25), tnmodel::CoverFade(0.01, 0.0));
    double last = 1.0, step = 0.0;
    bool monotone = true;
    for (int i = 0; i <= 300; ++i)
    {
        const double f = tnmodel::CoverFade(i * 0.0001, 0.25);
        monotone = monotone && f <= last && f >= 0.25;
        step = std::max(step, last - f);
        last = f;
    }
    CHECK(monotone && step < 0.012, "the fade smooth from the edge in: steps up to %g a 0.1 mm", step);
}

namespace swimsuits_test
{
    // What swimsuits::CheckDisc remembered of the DOAX2 disc ("doax2" in disc_checks.txt) before it checked its archives
    // whole: the SHA-256 of default.xex's and the three tables' SHA-256s.
    constexpr const char kTablesIdentity[] = "71bd4b1561014f33f3fb862eacb1602782a24070908afd8f2f5be95c91b4bb4c";
}

namespace ringtest
{
    // An AFS archive of a disc image, its entries by index and by name (the test's own reader; swimsuits.cpp's DiscArchive
    // is the runtime's).
    struct Afs
    {
        std::unique_ptr<vfs::File> file;
        swimsuits::Archive archive;
        std::vector<std::string> names;

        bool Read(uint64_t offset, uint64_t length, std::vector<uint8_t>& out) const
        {
            if (!file || offset > file->Info().size || length > file->Info().size - offset)
                return false;
            out.resize(size_t(length));
            for (uint64_t done = 0; done < length;)
            {
                const uint32_t chunk = uint32_t(std::min<uint64_t>(length - done, 1u << 24));
                uint32_t transferred = 0;
                if (file->Read(out.data() + done, chunk, offset + done, transferred) != 0 || transferred != chunk)
                    return false;
                done += chunk;
            }
            return true;
        }
        bool Open(vfs::Device& device, const std::string& path)
        {
            vfs::OpenRequest request;
            request.path = path;
            request.nonDirectory = true;
            vfs::OpenResult result;
            std::vector<uint8_t> head, raw;
            std::string problem;
            if (device.Open(request, file, result) != 0 || !Read(0, 16, head))
                return false;
            const uint32_t first = uint32_t(head[8]) | uint32_t(head[9]) << 8 | uint32_t(head[10]) << 16 | uint32_t(head[11]) << 24;
            if (!Read(0, first, head) || !swimsuits::ParseArchive(head, file->Info().size, archive, problem))
                return false;
            if (archive.nameOffset && Read(archive.nameOffset, archive.entries.size() * 48, raw))
                for (size_t i = 0; i < archive.entries.size(); ++i)
                    names.push_back(std::string(reinterpret_cast<const char*>(&raw[i * 48]), strnlen(reinterpret_cast<const char*>(&raw[i * 48]), 32)));
            return true;
        }
        bool Entry(size_t index, std::vector<uint8_t>& out) const
        {
            return index < archive.entries.size() && Read(archive.entries[index].first, archive.entries[index].second, out);
        }
        int Find(const std::string& name) const
        {
            for (size_t i = 0; i < names.size(); ++i)
                if (_stricmp(names[i].c_str(), name.c_str()) == 0)
                    return int(i);
            return -1;
        }
    };

    // A line of private/settings.ini's (`key = value`), or empty.
    std::string Setting(const std::string& key)
    {
        std::ifstream in("private/settings.ini");
        for (std::string line; std::getline(in, line);)
            if (line.rfind(key + " = ", 0) == 0)
            {
                std::string value = line.substr(key.size() + 3);
                while (!value.empty() && (value.back() == '\r' || value.back() == ' '))
                    value.pop_back();
                return value;
            }
        return {};
    }
}

// La Mariposa's ring skirts (swimsuit/tnmodel.h; analysis/doax2_swimsuits.md, Milestones 17 and 27), when
// private/settings.ini names both disc images: her heads (lisXX.cat in DOA4's costume archives) hang at most 6 rings
// (lisCA's feathers) and hold no swinging piece (type 0), and Lei Fang's ornament heads hold two; werone.afs:224's four
// panels on her carrier lis02 beside her heads' 6 rings keep their own 4 (10 in the slot, 2 past its array of 8), as the
// runtime makes them (swimsuits::Compose, the cache's catalog the same bytes); beside a head with a swinging piece, side by
// side in 2 as before Milestone 27; wertwo.afs:234's six strips beside 8 head rings fill the room's 14, kept; beside 9,
// 15, side by side in 5; beside 14, no room: the skirt rigid.
static void test_swimsuit_rings()
{
    const std::string doa4 = ringtest::Setting("disc_image"), doax2 = ringtest::Setting("doax2_disc_image");
    std::error_code error;
    if (doa4.empty() || doax2.empty() || !std::filesystem::exists(doa4, error) || !std::filesystem::exists(doax2, error))
    {
        printf("  skipped: private/settings.ini names no DOA4 and DOAX2 disc images that are there\n");
        return;
    }
    // A data directory of the test's (the DOAX2 disc's check, the runtime's cache below), removed however the test ends.
    const std::filesystem::path data = std::filesystem::temp_directory_path() / "doa4_swimsuit_rings_test";
    std::filesystem::remove_all(data, error);
    std::filesystem::create_directories(data, error);
    struct Remove
    {
        std::filesystem::path path;
        ~Remove()
        {
            std::error_code ignored;
            std::filesystem::remove_all(path, ignored);
        }
    } remove{ data };
    // The DOAX2 disc checked whole though the data directory has what an older check remembered of it, as it wrote it,
    // which this check's identity then replaces; then from what's remembered.
    disc::Remember(data.string(), doax2, "doax2", swimsuits_test::kTablesIdentity);
    std::string identity;
    auto started = std::chrono::steady_clock::now();
    const auto since = [&] { return std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count(); };
    if (swimsuits::CheckDisc(doax2, data.string(), &identity) != swimsuits::DiscCheck::kOk)
    {
        printf("  skipped: %s isn't %s\n", doax2.c_str(), swimsuits::kDiscName);
        return;
    }
    const double whole = since();
    CHECK(identity.size() == 64 && identity != swimsuits_test::kTablesIdentity && disc::Remembered(data.string(), doax2, "doax2") == identity,
        "the DOAX2 disc checked whole in %.2f s, the older check's line replaced", whole);
    started = std::chrono::steady_clock::now();
    CHECK(swimsuits::CheckDisc(doax2, data.string()) == swimsuits::DiscCheck::kOk, "again from what's remembered, in %.3f s", since());
    const std::unique_ptr<vfs::Device> disc4 = vfs::OpenIsoDevice(doa4), disc2 = vfs::OpenIsoDevice(doax2);
    CHECK(disc4 && disc2, "the disc images open");
    if (!disc4 || !disc2)
        return;
    std::vector<ringtest::Afs> costumes(3);
    ringtest::Afs bodies, one, two;
    bool opened = bodies.Open(*disc2, "chr.afs") && one.Open(*disc2, "werone.afs") && two.Open(*disc2, "wertwo.afs");
    const char* archives[] = { "chrone.afs", "chrtwo.afs", "chrthree.afs" };
    for (size_t k = 0; k < 3; k++)
        opened = opened && costumes[k].Open(*disc4, archives[k]);
    CHECK(opened, "the archives open");
    if (!opened)
        return;

    // Her heads and Lei Fang's, counted as the runtime counts them (Dresser::CountHeads): the catalogs named the girl's
    // prefix and two letters.
    const auto heads = [&](const std::string& girl, int& rings, int& chains, int& pieces) {
        int count = 0;
        rings = chains = pieces = 0;
        for (const ringtest::Afs& a : costumes)
            for (size_t i = 0; i < a.names.size(); ++i)
            {
                std::string name = a.names[i];
                std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) { return char(std::tolower(c)); });
                std::vector<uint8_t> bytes;
                if (name.size() == 9 && name.compare(0, 3, girl) == 0 && std::isalpha(uint8_t(name[3])) && std::isalpha(uint8_t(name[4])) &&
                    name.compare(5, 4, ".cat") == 0 && a.Entry(i, bytes))
                {
                    rings = std::max(rings, tnmodel::Rings(bytes));
                    chains = std::max(chains, tnmodel::Chains(bytes));
                    pieces = std::max(pieces, tnmodel::Pieces(bytes));
                    count++;
                }
            }
        return count;
    };
    int rings = 0, chains = 0, pieces = 0;
    const int lisHeads = heads("lis", rings, chains, pieces);
    CHECK(lisHeads > 0 && rings == 6 && chains == 26 && pieces == 0, "La Mariposa's %d heads: %d rings, %d chains, %d swinging pieces", lisHeads, rings,
        chains, pieces);
    int leiRings = 0, leiChains = 0, leiPieces = 0;
    const int leiHeads = heads("lei", leiRings, leiChains, leiPieces);
    CHECK(leiHeads > 0 && leiRings == 0 && leiPieces == 2, "Lei Fang's %d heads: %d rings, %d swinging pieces", leiHeads, leiRings, leiPieces);

    // Her carrier's inputs, and the conversions.
    std::vector<uint8_t> frame, frameCat, body, panels, panelsCat, fringe, fringeCat;
    const ringtest::Afs& three = costumes[2];
    bool read = three.Find("lis02.tpr") >= 0 && three.Entry(size_t(three.Find("lis02.tpr")), frame) && three.Find("lis02.cat") >= 0 &&
        three.Entry(size_t(three.Find("lis02.cat")), frameCat) && bodies.Find("vls1.tpr") >= 0 && bodies.Entry(size_t(bodies.Find("vls1.tpr")), body) &&
        one.Entry(224, panels) && one.Entry(225, panelsCat) && two.Entry(234, fringe) && two.Entry(235, fringeCat);
    CHECK(read, "lis02, vls1 and the swimsuits read");
    if (!read)
        return;
    const auto convert = [&](bool fringeSuit, int headRings, int headPieces) {
        tnmodel::Options options;
        options.budget = 0xC00000;
        options.catalogShare = 0x200000;
        options.headRings = headRings;
        options.headChains = 26;
        options.headPieces = headPieces;
        options.suitCatalog = fringeSuit ? &fringeCat : &panelsCat;
        options.swimsuit = fringeSuit ? "wertwo.afs:234" : "werone.afs:224";
        return tnmodel::Convert(frame, frameCat, body, fringeSuit ? fringe : panels, options);
    };
    const auto physics = [](const tnmodel::Result& r) {
        for (const std::string& line : r.report)
            if (line.rfind("physics", 0) == 0)
                return line;
        return std::string();
    };
    const tnmodel::Result own = convert(false, 6, 0);
    CHECK(own.error.empty() && tnmodel::Rings(own.catalog) == 4 && physics(own).find("10 rings in the slot with the head's 6, 2 past its array of 8") !=
            std::string::npos && physics(own).find("side by side") == std::string::npos,
        "werone.afs:224 beside her heads: %d rings (%s)", tnmodel::Rings(own.catalog), physics(own).c_str());
    const tnmodel::Result joined = convert(false, 6, 2);
    CHECK(joined.error.empty() && tnmodel::Rings(joined.catalog) == 2 && physics(joined).find("DOAX2's 4 side by side in 2") != std::string::npos &&
            physics(joined).find("past its array") == std::string::npos,
        "werone.afs:224 beside a head with a swinging piece: %d rings (%s)", tnmodel::Rings(joined.catalog), physics(joined).c_str());
    CHECK(own.model == joined.model, "the panels' own rings and the joined sheets write the same model");
    const tnmodel::Result full = convert(true, 8, 0);
    CHECK(full.error.empty() && tnmodel::Rings(full.catalog) == 6 && physics(full).find("14 rings in the slot with the head's 8, 6 past its array") !=
            std::string::npos && physics(full).find("side by side") == std::string::npos,
        "wertwo.afs:234 beside 8 head rings: %d rings (%s)", tnmodel::Rings(full.catalog), physics(full).c_str());
    const tnmodel::Result over = convert(true, 9, 0);
    CHECK(over.error.empty() && tnmodel::Rings(over.catalog) == 5 && physics(over).find("DOAX2's 6 side by side in 5") != std::string::npos &&
            physics(over).find("14 rings in the slot with the head's 9") != std::string::npos,
        "wertwo.afs:234 beside 9 head rings: %d rings (%s)", tnmodel::Rings(over.catalog), physics(over).c_str());
    const tnmodel::Result none = convert(true, 14, 0);
    CHECK(none.error.empty() && physics(none) == "physics left out, the skirt rigid: no room for a ring in the slot",
        "wertwo.afs:234 beside 14 head rings: %s", physics(none).c_str());

    // The runtime's own: lis02 dressed as DEBUG_SWIMSUIT dresses it (her heads counted, the converter's options), into the
    // test's data directory: the cache's catalog is the one made above.
    swimsuits::Request request;
    request.disc = doax2;
    request.wearing["lis02"] = "werone.afs:224";
    vfs::ComposedFiles files;
    std::string problem;
    const bool composed = swimsuits::Compose(request, doa4, data.string(), files, problem);
    std::vector<uint8_t> cached;
    for (const auto& entry : std::filesystem::directory_iterator(data / "cache" / "swimsuits", error))
    {
        const std::string name = entry.path().filename().string();
        if (name.rfind("lis02-", 0) == 0 && name.size() > 8 && name.compare(name.size() - 8, 8, ".own.cat") == 0)
        {
            std::ifstream in(entry.path(), std::ios::binary);
            cached.assign(std::istreambuf_iterator<char>(in), {});
        }
    }
    CHECK(composed && files.count("chrthree.afs") && cached == own.catalog, "the runtime's lis02 in werone.afs:224: %s, its catalog %zu bytes, %d rings%s",
        composed ? "composed" : problem.c_str(), cached.size(), tnmodel::Rings(cached), cached == own.catalog ? "" : ", not the test's");
    // DOA4's costume archives checked whole as it composed, once, and remembered; a line that isn't what that check
    // remembers doesn't pass: checked again, and the line put right.
    const std::string checked = disc::Remembered(data.string(), doa4, "costumes");
    CHECK(checked.size() == 64, "DOA4's costume archives checked and remembered: %s", checked.c_str());
    disc::Remember(data.string(), doa4, "costumes", std::string(64, '0'));
    vfs::ComposedFiles again;
    started = std::chrono::steady_clock::now();
    const bool recomposed = swimsuits::Compose(request, doa4, data.string(), again, problem);
    CHECK(recomposed && disc::Remembered(data.string(), doa4, "costumes") == checked, "another line checked again (%.2f s), then put right: %s",
        since(), recomposed ? "composed" : problem.c_str());
}

// Material 59's maps left out for the budget, back after the fitting where they fit, the smallest first (swimsuit/
// tnmodel.h; analysis/doax2_swimsuits.md, Milestones 23 and 28), when private/settings.ini names both disc images:
// Ayane's werone.afs:30 on her carrier aya03 (its fitting leaves the six maps and the 16 chains out) gets all six back at
// her budget; at its own size, exactly at the budget, the same model with no room left; a byte under each size in turn,
// one map fewer each time, the largest still out, the meshes drawn with their maps falling by each map's meshes, one map
// drawn by two of them; and the catalog and every report line but material 59's the same on every rung. Kasumi's
// wertwo.afs:186 on kas02 (a texture halved) gets three of its four back, the largest still out; Ayane's werone.afs:212
// (three twins left out) none, its one map over the room left.
static void test_swimsuit_maps_back()
{
    const std::string doa4 = ringtest::Setting("disc_image"), doax2 = ringtest::Setting("doax2_disc_image");
    std::error_code error;
    if (doa4.empty() || doax2.empty() || !std::filesystem::exists(doa4, error) || !std::filesystem::exists(doax2, error))
    {
        printf("  skipped: private/settings.ini names no DOA4 and DOAX2 disc images that are there\n");
        return;
    }
    const std::filesystem::path data = std::filesystem::temp_directory_path() / "doa4_swimsuit_maps_test";
    std::filesystem::remove_all(data, error);
    std::filesystem::create_directories(data, error);
    struct Remove
    {
        std::filesystem::path path;
        ~Remove()
        {
            std::error_code ignored;
            std::filesystem::remove_all(path, ignored);
        }
    } remove{ data };
    if (swimsuits::CheckDisc(doax2, data.string()) != swimsuits::DiscCheck::kOk)
    {
        printf("  skipped: %s isn't %s\n", doax2.c_str(), swimsuits::kDiscName);
        return;
    }
    const std::unique_ptr<vfs::Device> disc4 = vfs::OpenIsoDevice(doa4), disc2 = vfs::OpenIsoDevice(doax2);
    CHECK(disc4 && disc2, "the disc images open");
    if (!disc4 || !disc2)
        return;
    std::vector<ringtest::Afs> costumes(3);
    ringtest::Afs bodies, one, two;
    bool opened = bodies.Open(*disc2, "chr.afs") && one.Open(*disc2, "werone.afs") && two.Open(*disc2, "wertwo.afs");
    const char* archives[] = { "chrone.afs", "chrtwo.afs", "chrthree.afs" };
    for (size_t k = 0; k < 3; k++)
        opened = opened && costumes[k].Open(*disc4, archives[k]);
    CHECK(opened, "the archives open");
    if (!opened)
        return;
    const auto costume = [&](const std::string& name, std::vector<uint8_t>& out) {
        for (const ringtest::Afs& a : costumes)
            if (a.Find(name) >= 0)
                return a.Entry(size_t(a.Find(name)), out);
        return false;
    };
    std::vector<uint8_t> aya, ayaCat, kas, kasCat, vay, vks, w30, w30Cat, w212, w212Cat, w186, w186Cat;
    const bool read = costume("aya03.tpr", aya) && costume("aya03.cat", ayaCat) && costume("kas02.tpr", kas) && costume("kas02.cat", kasCat) &&
        bodies.Find("vay1.tpr") >= 0 && bodies.Entry(size_t(bodies.Find("vay1.tpr")), vay) && bodies.Find("vks1.tpr") >= 0 &&
        bodies.Entry(size_t(bodies.Find("vks1.tpr")), vks) && one.Entry(30, w30) && one.Entry(31, w30Cat) && one.Entry(212, w212) &&
        one.Entry(213, w212Cat) && two.Entry(186, w186) && two.Entry(187, w186Cat);
    CHECK(read, "aya03, kas02, vay1, vks1 and the swimsuits read");
    if (!read)
        return;
    // As the runtime converts them (the survey's options: her heads' rings, chains and swinging pieces).
    const auto convert = [](const std::vector<uint8_t>& frame, const std::vector<uint8_t>& frameCat, const std::vector<uint8_t>& body,
                             const std::vector<uint8_t>& suit, const std::vector<uint8_t>& suitCat, const char* entry, uint64_t budget, int headChains) {
        tnmodel::Options options;
        options.budget = budget;
        options.catalogShare = 0x200000;
        options.headChains = headChains;
        options.suitCatalog = &suitCat;
        options.swimsuit = entry;
        return tnmodel::Convert(frame, frameCat, body, suit, options);
    };
    const auto line = [](const tnmodel::Result& r, const char* start) {
        for (const std::string& l : r.report)
            if (l.rfind(start, 0) == 0)
                return l;
        return std::string();
    };
    // The second pass's clause of the maps' line, and the line's start (the fitting's, version 33's line).
    const auto clause = [&](const tnmodel::Result& r) {
        const std::string l = line(r, "material 59's maps: ");
        const size_t at = l.find("; back after the fitting where they fit, the smallest first: ");
        return at == std::string::npos ? std::string() : l.substr(at + 61);
    };
    const auto drawn = [&](const tnmodel::Result& r) {
        const std::string l = line(r, "material 59: ");
        return l.empty() ? -1 : atoi(l.c_str() + 13);
    };
    // The other lines but the chains', which names the budget.
    const auto others = [](const tnmodel::Result& r) {
        std::vector<std::string> out;
        for (const std::string& l : r.report)
            if (l.rfind("material 59", 0) != 0 && l.rfind("chains left out: all 16: 9,568,256 bytes with them, over the budget of ", 0) != 0)
                out.push_back(l);
        return out;
    };

    // All back: werone.afs:30 at her budget.
    const tnmodel::Result all = convert(aya, ayaCat, vay, w30, w30Cat, "werone.afs:30", 0x900000, 12);
    CHECK(all.error.empty() && all.model.size() == 9195520 &&
            clause(all) == "6 of 6 (suit texture 6, suit texture 7, suit texture 9, suit texture 12, suit texture 21, suit texture 17); 241,664 bytes of the budget left" &&
            drawn(all) == 17 && line(all, "chains left out: all 16: ").size(),
        "werone.afs:30 at her budget: %zu bytes, %s, %d drawn with their map (%s)", all.model.size(), clause(all).c_str(), drawn(all), all.error.c_str());
    // Exactly at the budget: the same model, no room left.
    const tnmodel::Result exact = convert(aya, ayaCat, vay, w30, w30Cat, "werone.afs:30", all.model.size(), 12);
    CHECK(exact.error.empty() && exact.model == all.model && exact.catalog == all.catalog && others(exact) == others(all) &&
            clause(exact) == "6 of 6 (suit texture 6, suit texture 7, suit texture 9, suit texture 12, suit texture 21, suit texture 17); 0 bytes of the budget left",
        "werone.afs:30 at its own size: %zu bytes, %s", exact.model.size(), clause(exact).c_str());
    // A byte under each size in turn: one map fewer each time, the largest still out, the drawn meshes falling by its
    // meshes; the catalog and the other lines the same.
    struct Rung
    {
        const char* clause;
        int drawn;
    };
    const Rung rungs[] = {
        { "5 of 6 (suit texture 6, suit texture 7, suit texture 9, suit texture 12, suit texture 21); still out: suit texture 17 (1 bytes over the "
          "budget with it); 32,767 bytes of the budget left",
            15 },
        { "4 of 6 (suit texture 6, suit texture 7, suit texture 9, suit texture 12); still out: suit texture 21 (1 bytes over the budget with it), "
          "suit texture 17 (16,385 bytes over the budget with it); 16,383 bytes of the budget left",
            13 },
        { "3 of 6 (suit texture 6, suit texture 7, suit texture 9); still out: suit texture 12 (1 bytes over the budget with it), suit texture 21 (1 "
          "bytes over the budget with it), suit texture 17 (16,385 bytes over the budget with it); 16,383 bytes of the budget left",
            8 },
        { "2 of 6 (suit texture 6, suit texture 7); still out: suit texture 9 (1 bytes over the budget with it), suit texture 12 (8,193 bytes over "
          "the budget with it), suit texture 21 (8,193 bytes over the budget with it), suit texture 17 (24,577 bytes over the budget with it); "
          "8,191 bytes of the budget left",
            6 },
        { "1 of 6 (suit texture 6); still out: suit texture 7 (1 bytes over the budget with it), suit texture 9 (1 bytes over the budget with it), "
          "suit texture 12 (8,193 bytes over the budget with it), suit texture 21 (8,193 bytes over the budget with it), suit texture 17 (24,577 "
          "bytes over the budget with it); 8,191 bytes of the budget left",
            3 },
        { "0 of 6; still out: suit texture 6 (1 bytes over the budget with it), suit texture 7 (1 bytes over the budget with it), suit texture 9 "
          "(1 bytes over the budget with it), suit texture 12 (8,193 bytes over the budget with it), suit texture 21 (8,193 bytes over the "
          "budget with it), suit texture 17 (24,577 bytes over the budget with it); 8,191 bytes of the budget left",
            0 },
    };
    uint64_t size = all.model.size();
    int before = drawn(all);
    bool shared = false;
    for (const Rung& rung : rungs)
    {
        const tnmodel::Result r = convert(aya, ayaCat, vay, w30, w30Cat, "werone.afs:30", size - 1, 12);
        CHECK(r.error.empty() && r.catalog == all.catalog && others(r) == others(all) && clause(r) == rung.clause && drawn(r) == rung.drawn &&
                r.model.size() <= size - 1,
            "werone.afs:30 a byte under %llu bytes: %zu bytes, %s, %d drawn with their map", (unsigned long long)size, r.model.size(), clause(r).c_str(),
            drawn(r));
        shared = shared || before - drawn(r) >= 2;
        before = drawn(r);
        size = r.model.size();
    }
    CHECK(shared, "a map drawn by two meshes comes back for both");
    CHECK(size == 9105408, "with none back, %llu bytes: the fitting's own model (version 33's at her budget)", (unsigned long long)size);

    // Some back: wertwo.afs:186 on Kasumi, the smallest three.
    const tnmodel::Result some = convert(kas, kasCat, vks, w186, w186Cat, "wertwo.afs:186", 0xA00000, 14);
    CHECK(some.error.empty() && some.model.size() <= 0xA00000 &&
            clause(some) == "3 of 4 (suit texture 6, suit texture 11, suit texture 14); still out: suit texture 3 (233,472 bytes over the budget with it); 290,816 bytes of the budget left" &&
            line(some, "suit texture 1 halved 1 time(s), to fit the budget").size(),
        "wertwo.afs:186 on Kasumi: %zu bytes, %s (%s)", some.model.size(), clause(some).c_str(), some.error.c_str());
    // None back: werone.afs:212.
    const tnmodel::Result none = convert(aya, ayaCat, vay, w212, w212Cat, "werone.afs:212", 0x900000, 12);
    CHECK(none.error.empty() && none.model.size() == 9426944 &&
            clause(none) == "0 of 1; still out: suit texture 2 (22,528 bytes over the budget with it); 10,240 bytes of the budget left" && drawn(none) == 0,
        "werone.afs:212 on Ayane: %zu bytes, %s, %d drawn with their map (%s)", none.model.size(), clause(none).c_str(), drawn(none), none.error.c_str());
}

static void test_swimsuit_repack()
{
    const auto put = [](std::vector<uint8_t>& b, size_t at, uint32_t v) {
        for (size_t k = 0; k < 4; k++)
            b[at + k] = uint8_t(v >> (8 * k));
    };
    const auto fill = [](std::vector<uint8_t>& b, size_t at, size_t length, uint8_t seed) {
        for (size_t k = 0; k < length; k++)
            b[at + k] = uint8_t(seed + k * 7);
    };
    // An archive of three entries, each at a 2048-byte boundary, then its name table.
    std::vector<uint8_t> disc(0x3000, 0);
    memcpy(disc.data(), "AFS\0", 4);
    put(disc, 4, 3);
    const uint32_t entries[3][2] = { { 0x800, 100 }, { 0x1000, 3000 }, { 0x2000, 10 } };
    for (size_t i = 0; i < 3; i++)
    {
        put(disc, 8 + i * 8, entries[i][0]);
        put(disc, 12 + i * 8, entries[i][1]);
        fill(disc, entries[i][0], entries[i][1], uint8_t(0x10 * (i + 1)));
    }
    put(disc, 32, 0x2800);
    put(disc, 36, 3 * 48);
    fill(disc, 0x2800, 3 * 48, 0x77);

    swimsuits::Archive archive;
    std::string problem;
    CHECK(swimsuits::ParseArchive(std::vector<uint8_t>(disc.begin(), disc.begin() + 0x800), disc.size(), archive, problem), "%s", problem.c_str());
    CHECK(archive.entries.size() == 3 && archive.nameOffset == 0x2800 && archive.nameSize == 144);
    // Nothing replaced: the archive as it is.
    CHECK(ServeComposed(swimsuits::Repack(archive, {}), disc) == disc);

    // The second entry grown: those after it move to the next boundaries, the table follows.
    std::vector<uint8_t> grown(5000);
    fill(grown, 0, grown.size(), 0x5A);
    std::vector<uint8_t> expected(0x3800, 0);
    std::copy(disc.begin(), disc.begin() + 0x1000, expected.begin());
    std::copy(grown.begin(), grown.end(), expected.begin() + 0x1000);
    std::copy(disc.begin() + 0x2000, disc.begin() + 0x2000 + 10, expected.begin() + 0x2800);
    std::copy(disc.begin() + 0x2800, disc.begin() + 0x2800 + 144, expected.begin() + 0x3000);
    put(expected, 16, 0x1000);
    put(expected, 20, 5000);
    put(expected, 24, 0x2800);
    put(expected, 28, 10);
    put(expected, 32, 0x3000);
    const vfs::ComposedFile file = swimsuits::Repack(archive, { { 1, { grown } } });
    CHECK(ServeComposed(file, disc) == expected, "size %llu", (unsigned long long)file.size);
    CHECK(file.sha != swimsuits::Repack(archive, {}).sha);

    // The same from a host file (the cache's), read when the entry is: the same bytes, and from the disc image too,
    // through the device, as the game reads it.
    const std::filesystem::path folder = std::filesystem::temp_directory_path() / "doa4_swimsuit_test";
    std::filesystem::create_directories(folder);
    const std::string grownFile = (folder / "grown.tpr").string();
    std::ofstream(grownFile, std::ios::binary).write(reinterpret_cast<const char*>(grown.data()), std::streamsize(grown.size()));
    swimsuits::Replacement fromFile;
    fromFile.file = grownFile;
    fromFile.size = grown.size();
    const vfs::ComposedFile hosted = swimsuits::Repack(archive, { { 1, fromFile } });
    CHECK(hosted.hosts.size() == 1 && hosted.memory.size() == 0x800, "%zu host files, %zu bytes of memory", hosted.hosts.size(), hosted.memory.size());
    CHECK(ServeComposed(hosted, disc) == expected, "from a host file");
    CHECK(hosted.sha != file.sha, "a host file's composition differs from memory's");
    {
        // A disc image holding the archive as its one file, served composed.
        const std::string iso = (folder / "archive.iso").string();
        std::vector<uint8_t> image(0x14000 + disc.size(), 0);
        memcpy(&image[0x10000], "MICROSOFT*XBOX*MEDIA", 20);
        const uint32_t rootSector = 0x22, rootSize = 0x800, fileSector = 0x28, fileSize = uint32_t(disc.size());
        memcpy(&image[0x10000 + 20], &rootSector, 4);
        memcpy(&image[0x10000 + 24], &rootSize, 4);
        uint8_t* entry = &image[rootSector * 0x800];
        memcpy(entry + 4, &fileSector, 4);
        memcpy(entry + 8, &fileSize, 4);
        entry[12] = 0x20; // a file
        entry[13] = 5;
        memcpy(entry + 14, "a.afs", 5);
        memcpy(&image[fileSector * 0x800], disc.data(), disc.size());
        std::ofstream(iso, std::ios::binary).write(reinterpret_cast<const char*>(image.data()), std::streamsize(image.size()));
        vfs::ComposedFiles composed{ { "a.afs", std::make_shared<vfs::ComposedFile>(hosted) } };
        const auto device = vfs::OpenIsoDevice(iso, composed);
        std::vector<uint8_t> served;
        if (device)
        {
            vfs::OpenRequest request;
            request.path = "a.afs";
            std::unique_ptr<vfs::File> opened;
            vfs::OpenResult result;
            if (device->Open(request, opened, result) == 0)
            {
                served.resize(size_t(opened->Info().size));
                uint32_t transferred = 0;
                opened->Read(served.data(), uint32_t(served.size()), 0, transferred);
                served.resize(transferred);
            }
        }
        CHECK(served == expected, "the device serves %zu bytes", served.size());

        // A carrier's model whose swimsuit changes in the game (swimsuits::Worn): its size fixed, each load getting the
        // model its destination chooses, then zeros; a load's pieces the model its start chose, whatever another load
        // chooses meanwhile.
        std::string choice;
        std::vector<std::string> told; // what each load got (Served)
        auto worn = std::make_shared<swimsuits::Worn>(
            0x1800, [&](const uint8_t*) { return choice; }, [&](const uint8_t*, const std::string& key) { told.push_back(key); });
        CHECK(worn->Put("", { grown }) && worn->Has("") && !worn->Has("a"), "the first model is on under its key");
        swimsuits::Replacement changeable;
        changeable.source = worn;
        changeable.size = worn->Size();
        std::vector<uint8_t> padded = expected;
        put(padded, 20, 0x1800); // the entry's size is the source's; the rest of the archive is where it was
        vfs::ComposedFiles sourced{ { "a.afs", std::make_shared<vfs::ComposedFile>(swimsuits::Repack(archive, { { 1, changeable } })) } };
        CHECK(sourced.at("a.afs")->sources.size() == 1 && sourced.at("a.afs")->size == padded.size());
        const auto sourcedDevice = vfs::OpenIsoDevice(iso, sourced);
        std::unique_ptr<vfs::File> archiveFile;
        if (sourcedDevice)
        {
            vfs::OpenRequest request;
            request.path = "a.afs";
            vfs::OpenResult result;
            if (sourcedDevice->Open(request, archiveFile, result) != 0)
                archiveFile.reset();
        }
        CHECK(archiveFile != nullptr, "the device serves a source");
        const auto readAt = [&](uint64_t offset, uint32_t length) {
            std::vector<uint8_t> bytes(length);
            uint32_t transferred = 0;
            if (!archiveFile || archiveFile->Read(bytes.data(), length, offset, transferred) != 0 || transferred != length)
                bytes.clear();
            return bytes;
        };
        // A piece of a load of the model (at 0x1000 in the archive) into `buffer`, where the game's loader puts it: the
        // model's byte `at` at buffer + at.
        const auto piece = [&](std::vector<uint8_t>& buffer, uint32_t at, uint32_t length) {
            uint32_t transferred = 0;
            return archiveFile && archiveFile->Read(buffer.data() + at, length, 0x1000 + at, transferred) == 0 && transferred == length;
        };
        const auto model = [&](const std::vector<uint8_t>& bytes) {
            std::vector<uint8_t> m(0x1800, 0);
            std::copy(bytes.begin(), bytes.end(), m.begin());
            return m;
        };
        if (archiveFile)
        {
            CHECK(readAt(0, uint32_t(padded.size())) == padded && told == std::vector<std::string>{ "" }, "the model, then zeros to the source's size");
            std::vector<uint8_t> other(3000);
            fill(other, 0, other.size(), 0x33);
            CHECK(worn->Put("a", { other }) && worn->Has("a"));
            // Two loads into two buffers, interleaved, each chose its model at its start.
            std::vector<uint8_t> first(0x1800), second(0x1800);
            told.clear();
            choice = "a";
            const bool a0 = piece(first, 0, 0x800);
            choice = "";
            const bool b0 = piece(second, 0, 0x800);
            choice = "a";
            const bool b1 = piece(second, 0x800, 0x1000);
            choice = "";
            const bool a1 = piece(first, 0x800, 0x1000);
            const std::vector<std::string> both{ "a", "" };
            CHECK(a0 && a1 && b0 && b1 && first == model(other) && second == model(grown) && told == both,
                "each load its own model, chosen at its start");
            // A key not on gets the model of key "".
            told.clear();
            choice = "missing";
            CHECK(piece(first, 0, 0x1800) && first == model(grown) && told == std::vector<std::string>{ "" }, "a key not on");
            // The models of key "" and the four put on or chosen last stay.
            for (const char* key : { "b", "c", "d" })
                CHECK(worn->Put(key, { other }));
            CHECK(worn->Has("a") && worn->Has("d"));
            choice = "a";
            CHECK(piece(first, 0, 0x800)); // "a" chosen: the latest
            CHECK(worn->Put("e", { other }) && worn->Has("a") && !worn->Has("b") && worn->Has("") && worn->Has("e"), "the oldest goes");
            // A model larger than the source, or a file that isn't there, isn't put on.
            CHECK(!worn->Put("f", { std::vector<uint8_t>(0x1801, 1) }) && !worn->Put("f", { {}, (folder / "gone.tpr").string(), 0 }) && !worn->Has("f"));
            // From a host file (the cache's).
            choice = "g";
            CHECK(worn->Put("g", { {}, grownFile, 0 }) && piece(first, 0, 0x1800) && first == model(grown), "a host file's model");
            // The disc's own model (a carrier's, swimsuits::ComposeMenu), read through a function where the game reads it,
            // then zeros; a reader that fails fails the read.
            std::vector<uint8_t> own(2500);
            fill(own, 0, own.size(), 0x5A);
            uint32_t calls = 0;
            const auto reader = [&](uint64_t at, void* buffer, uint32_t length) {
                calls++;
                if (at > own.size() || length > own.size() - at)
                    return false;
                memcpy(buffer, own.data() + at, length);
                return true;
            };
            choice = "";
            CHECK(worn->Put("", { {}, {}, own.size(), reader }) && piece(first, 0, 0x1800) && first == model(own) && calls > 0,
                "the disc's own model through its reader, then zeros");
            CHECK(worn->Put("", { {}, {}, own.size(), [](uint64_t, void*, uint32_t) { return false; } }) && readAt(0x1000, 0x800).empty(),
                "a reader that fails");
            // A model expected (converted on another thread, swimsuits::Prepare): a load that chooses it waits for it as it
            // starts, then gets it; one abandoned, or whose Put fails, ends the wait with the model of key "".
            CHECK(worn->Put("", { grown }));
            CHECK(worn->Expect("h") && !worn->Expect("h") && !worn->Has("h"), "a model expected once, not on yet");
            choice = "h";
            told.clear();
            std::thread putter([&] {
                Sleep(100);
                worn->Put("h", { other });
            });
            const auto begin = std::chrono::steady_clock::now();
            const bool waitedFor = piece(first, 0, 0x1800);
            const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin).count();
            putter.join();
            CHECK(waitedFor && first == model(other) && told == std::vector<std::string>{ "h" } && ms >= 80,
                "a load waits for the model expected (%.0f ms), then gets it", ms);
            CHECK(!worn->Expect("h"), "one on isn't made again");
            CHECK(worn->Expect("i"));
            choice = "i";
            told.clear();
            std::thread abandoner([&] {
                Sleep(50);
                worn->Abandon("i");
            });
            CHECK(piece(first, 0, 0x1800) && first == model(grown) && told == std::vector<std::string>{ "" }, "one abandoned: the model of key \"\"");
            abandoner.join();
            CHECK(worn->Expect("j"));
            choice = "j";
            std::thread failing([&] {
                Sleep(50);
                worn->Put("j", { std::vector<uint8_t>(0x1801, 1) });
            });
            CHECK(piece(first, 0, 0x1800) && first == model(grown) && !worn->Has("j"), "a Put that fails ends the wait");
            failing.join();
            CHECK(worn->Expect("j"), "and it can be expected again");
            worn->Abandon("j");
        }
        archiveFile.reset();

        // A carrier's catalog served with its model (Worn::Catalogs): each load of the catalog gets the catalog put on with
        // the model the latest load into its slot's body buffer got (modelOf: catalog buffer -> body buffer), whatever is
        // chosen or put on since; the catalog of key "" where that model has none, or no load landed there; zeros after.
        {
            std::string pick;
            auto pairs = std::make_shared<swimsuits::Worn>(0x1800, [&](const uint8_t*) { return pick; });
            std::vector<uint8_t> bodyA(0x1800), bodyB(0x1800), catA(0x1000), catB(0x1000), stray(0x1000);
            std::vector<std::string> catalogsTold;
            const auto catalogs = swimsuits::Worn::Catalogs(
                pairs, 0x1000,
                [&](const uint8_t* destination) -> const uint8_t* {
                    return destination == catA.data() ? bodyA.data() : destination == catB.data() ? bodyB.data() : nullptr;
                },
                [&](const uint8_t*, const std::string& key, bool own) { catalogsTold.push_back(key + (own ? "+" : "-")); });
            const auto bytes = [&](size_t size, uint8_t seed) {
                std::vector<uint8_t> b(size);
                fill(b, 0, size, seed);
                return b;
            };
            const std::vector<uint8_t> ownCat = bytes(900, 0x11), catX = bytes(1000, 0x22), catY = bytes(700, 0x33);
            CHECK(pairs->Put("", { bytes(2000, 1), {}, 0, {}, { ownCat } }), "the disc's own model and catalog");
            CHECK(pairs->Put("x", { bytes(3000, 2), {}, 0, {}, { catX } }) && pairs->Put("y", { bytes(2500, 3), {}, 0, {}, { catY } }) &&
                    pairs->Put("plain", { bytes(2200, 4) }),
                "models with catalogs, and one without");
            CHECK(!pairs->Put("big", { bytes(100, 5), {}, 0, {}, { std::vector<uint8_t>(0x1001, 1) } }) && !pairs->Has("big"),
                "a catalog larger than the catalogs' size isn't put on");
            swimsuits::Replacement modelEntry, catalogEntry;
            modelEntry.source = pairs;
            modelEntry.size = pairs->Size();
            catalogEntry.source = catalogs;
            catalogEntry.size = catalogs->Size();
            vfs::ComposedFiles both{ { "a.afs", std::make_shared<vfs::ComposedFile>(swimsuits::Repack(archive, { { 1, modelEntry }, { 2, catalogEntry } })) } };
            const auto bothDevice = vfs::OpenIsoDevice(iso, both);
            std::unique_ptr<vfs::File> bothFile;
            if (bothDevice)
            {
                vfs::OpenRequest request;
                request.path = "a.afs";
                vfs::OpenResult result;
                if (bothDevice->Open(request, bothFile, result) != 0)
                    bothFile.reset();
            }
            CHECK(bothFile != nullptr, "a model and its catalog served from one archive");
            // The model at 0x1000, the catalog after it at 0x2800 (the next 2048-byte boundary).
            const auto load = [&](std::vector<uint8_t>& buffer, uint64_t entry, uint32_t at, uint32_t length) {
                uint32_t transferred = 0;
                return bothFile && bothFile->Read(buffer.data() + at, length, entry + at, transferred) == 0 && transferred == length;
            };
            const auto catalogOf = [&](const std::vector<uint8_t>& b) {
                std::vector<uint8_t> c(0x1000, 0);
                std::copy(b.begin(), b.end(), c.begin());
                return c;
            };
            if (bothFile)
            {
                // A catalog loaded before any model: the disc's own.
                CHECK(load(stray, 0x2800, 0, 0x1000) && stray == catalogOf(ownCat) && catalogsTold == std::vector<std::string>{ "-" },
                    "no model loaded there: the disc's own catalog");
                // Two slots' models, then their catalogs, with the choices changed between: each its own model's.
                catalogsTold.clear();
                pick = "x";
                CHECK(load(bodyA, 0x1000, 0, 0x1800));
                pick = "y";
                CHECK(load(bodyB, 0x1000, 0, 0x1800));
                pick = "plain";
                CHECK(load(catB, 0x2800, 0, 0x800) && load(catA, 0x2800, 0, 0x800));
                // Put on again under the same keys meanwhile: a catalog's later pieces, and the next load's, keep the
                // model's that was loaded.
                CHECK(pairs->Put("x", { bytes(3000, 6), {}, 0, {}, { catY } }));
                CHECK(load(catB, 0x2800, 0x800, 0x800) && load(catA, 0x2800, 0x800, 0x800));
                CHECK(catA == catalogOf(catX) && catB == catalogOf(catY) && catalogsTold == (std::vector<std::string>{ "y+", "x+" }),
                    "each slot's catalog its model's");
                // A model without a catalog of its own: the disc's own catalog.
                catalogsTold.clear();
                CHECK(load(bodyA, 0x1000, 0, 0x1800) && load(catA, 0x2800, 0, 0x1000) && catA == catalogOf(ownCat) &&
                        catalogsTold == std::vector<std::string>{ "plain-" },
                    "a swimsuit without a catalog: the disc's own");
                // A catalog loaded where no slot's is: the disc's own.
                CHECK(load(stray, 0x2800, 0, 0x1000) && stray == catalogOf(ownCat));
            }
        }
        // A source that isn't there: the device isn't made.
        auto unsourced = std::make_shared<vfs::ComposedFile>(*sourced.at("a.afs"));
        for (auto& e : unsourced->extents)
            if (e.from == vfs::ComposedFile::Extent::From::kSource)
                e.host = 5;
        CHECK(!vfs::OpenIsoDevice(iso, { { "a.afs", unsourced } }), "a source out of range refused");

        // A host file that isn't there: the device isn't made.
        swimsuits::Replacement gone = fromFile;
        gone.file = (folder / "gone.tpr").string();
        vfs::ComposedFiles missing{ { "a.afs", std::make_shared<vfs::ComposedFile>(swimsuits::Repack(archive, { { 1, gone } })) } };
        CHECK(!vfs::OpenIsoDevice(iso, missing), "a missing host file refused");
    }
    std::error_code ignored;
    std::filesystem::remove_all(folder, ignored);

    // A table that doesn't fit, and models that aren't models, refused.
    CHECK(!swimsuits::ParseArchive(std::vector<uint8_t>(disc.begin(), disc.begin() + 20), disc.size(), archive, problem));
    // A table that doesn't end where its first entry starts, without its name table's place: refused before the place's
    // other home, just before the first entry, far past the bytes read, is looked at.
    {
        std::vector<uint8_t> head(24, 0);
        memcpy(head.data(), "AFS\0", 4);
        put(head, 4, 1);
        put(head, 8, 0x2000);
        put(head, 12, 16);
        CHECK(!swimsuits::ParseArchive(head, disc.size(), archive, problem), "a table that doesn't end at its first entry");
    }
    const std::vector<uint8_t> junk(4096, 0xAB), xpr = { 'X', 'P', 'R', '2', 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xFF, 0xFF, 0xFF };
    CHECK(!tnmodel::Rebuild(junk).error.empty() && tnmodel::Rebuild(junk).model.empty());
    CHECK(!tnmodel::Rebuild(xpr).error.empty());
    CHECK(!tnmodel::Convert(xpr, junk, junk, junk).error.empty());

    // A catalog whose draw program (section 2) draws on the head joint rigid carries its head; skinned there, or a
    // catalog that isn't one, doesn't.
    const auto catalog = [](uint8_t op) {
        std::vector<uint8_t> cat = { 'C', 'A', 'T', 0, 0, 0, 0, 8, 1, 0, 2, 0, 0, 0, 0, 24, 0, 0, 0, 0, 0, 0, 0, 0, 0x90, 0, 3, op, 1, 0, 0 };
        return cat;
    };
    CHECK(tnmodel::CarriesHead(catalog(0x90)) && !tnmodel::CarriesHead(catalog(0x91)) && !tnmodel::CarriesHead(junk));

    // The switch's value and settings.ini's choices as requests.
    swimsuits::Request request;
    CHECK(swimsuits::ParseSwitch("D:\\x2.iso", request, problem) && request.disc == "D:\\x2.iso" &&
            request.wearing.size() == swimsuits::Costumes().size() && request.wearing["kas00"] == "wertwo.afs:26",
        "the disc image alone: every costume in its default (%zu)", request.wearing.size());
    CHECK(swimsuits::ParseSwitch("x.iso|kas|kas01=WERONE.afs:8", request, problem) && request.wearing.size() == 7 &&
            request.wearing["kas01"] == "werone.afs:8" && request.wearing["kas00"] == "wertwo.afs:26",
        "a girl, then one of her costumes");
    CHECK(swimsuits::ParseSwitch("x.iso|kasaa=chr.afs:22", request, problem) && request.wearing.empty() && request.heads["kasaa"] == "chr.afs:22");
    CHECK(!swimsuits::ParseSwitch("x.iso|kas00=26", request, problem) && !swimsuits::ParseSwitch("x.iso|bay00", request, problem));
    // The fit test: a package's header from its first bytes; nothing fits junk.
    CHECK(tnmodel::HeaderSize(xpr) == 12 && tnmodel::HeaderSize(junk) == 0, "header sizes %llu, %llu", (unsigned long long)tnmodel::HeaderSize(xpr),
        (unsigned long long)tnmodel::HeaderSize(junk));
    CHECK(tnmodel::Fits({ junk, xpr }, junk) == std::vector<bool>({ false, false }) && tnmodel::Fits({ junk }, xpr) == std::vector<bool>({ false }));
    // Each girl's costumes are numbered from 1 without a gap, each number once (but a costume's other colors), and every
    // costume is a girl's.
    for (const swimsuits::Girl& girl : swimsuits::Girls())
    {
        std::vector<int> numbers;
        for (const swimsuits::Costume& costume : swimsuits::Costumes())
            if (std::string(costume.name).compare(0, 3, girl.prefix) == 0 && !costume.otherColors)
                numbers.push_back(costume.number);
        std::sort(numbers.begin(), numbers.end());
        bool sequence = !numbers.empty();
        for (size_t i = 0; i < numbers.size(); i++)
            sequence = sequence && numbers[i] == int(i) + 1;
        CHECK(sequence, "%s's costumes' numbers", girl.name);
    }
    CHECK(std::all_of(swimsuits::Costumes().begin(), swimsuits::Costumes().end(), [](const swimsuits::Costume& c) {
        return std::any_of(swimsuits::Girls().begin(), swimsuits::Girls().end(), [&](const swimsuits::Girl& g) { return std::string(c.name).compare(0, 3, g.prefix) == 0; });
    }));
    // A disc image that isn't there, and a file that isn't one.
    CHECK(swimsuits::CheckDisc("Z:\\nowhere\\x2.iso", "") == swimsuits::DiscCheck::kMissing);
    {
        const std::filesystem::path junkFile = std::filesystem::temp_directory_path() / "doa4_swimsuit_junk.iso";
        std::ofstream(junkFile, std::ios::binary).write(reinterpret_cast<const char*>(junk.data()), std::streamsize(junk.size()));
        CHECK(swimsuits::CheckDisc(junkFile.string(), "") == swimsuits::DiscCheck::kUnreadable);
        // What a runtime before the archives were checked whole remembered, as it wrote it (the identity of the executable
        // and the tables alone), doesn't pass: the file is read again, and found to be no disc image.
        const std::filesystem::path folder = std::filesystem::temp_directory_path() / "doa4_swimsuit_old_check";
        std::error_code ignored;
        std::filesystem::remove_all(folder, ignored);
        disc::Remember(folder.string(), junkFile.string(), "doax2", swimsuits_test::kTablesIdentity);
        CHECK(disc::Remembered(folder.string(), junkFile.string(), "doax2") == swimsuits_test::kTablesIdentity, "the older check's line written");
        CHECK(swimsuits::CheckDisc(junkFile.string(), folder.string()) == swimsuits::DiscCheck::kUnreadable,
            "the older check's line isn't taken: the file read again");
        std::filesystem::remove_all(folder, ignored);
        std::filesystem::remove(junkFile, ignored);
    }
    // What the player is told (the user's words, 2026-11-29): that DOAX2 Costumes can't be enabled, which disc image, and
    // a succinct reason, "missing" for one that isn't there, whatever the check found; and the game's start, through
    // ComposeMenu (a DOAX2 disc image that isn't there), then where to turn the costumes off.
    {
        const std::filesystem::path file = std::filesystem::temp_directory_path() / "doa4_swimsuit_there.iso";
        std::ofstream(file, std::ios::binary).write("x", 1);
        const std::string there = file.string(), gone = "Z:\\nowhere\\x2.iso";
        const std::string x2 = "DOAX2 Costumes can't be enabled: the Dead or Alive Xtreme 2 disc image ";
        const std::string other = "DOAX2 Costumes can't be enabled: the selected file isn't a Dead or Alive Xtreme 2 (USA) disc image.";
        using swimsuits::DiscCheck;
        CHECK(swimsuits::Problem(DiscCheck::kOk, there).empty());
        CHECK(swimsuits::Problem(DiscCheck::kMissing, gone) == x2 + "is missing." && swimsuits::Problem(DiscCheck::kMissing, "") == x2 + "is missing.");
        CHECK(swimsuits::Problem(DiscCheck::kUnreadable, there) == x2 + "couldn't be read.", "%s",
            swimsuits::Problem(DiscCheck::kUnreadable, there).c_str());
        CHECK(swimsuits::Problem(DiscCheck::kOtherGame, there) == other && swimsuits::Problem(DiscCheck::kOtherDisc, there) == other);
        CHECK(swimsuits::Problem(DiscCheck::kDamaged, there) == x2 + "is corrupted.");
        CHECK(swimsuits::Problem(DiscCheck::kUnreadable, gone) == x2 + "is missing." && swimsuits::Problem(DiscCheck::kOtherGame, gone) == x2 + "is missing." &&
                swimsuits::Problem(DiscCheck::kOtherDisc, gone) == x2 + "is missing." && swimsuits::Problem(DiscCheck::kDamaged, gone) == x2 + "is missing.",
            "an image no longer there: missing, whatever was found");
        CHECK(swimsuits::Problem(DiscCheck::kStopped, there) == "DOAX2 Costumes can't be enabled: the check of the Dead or Alive Xtreme 2 disc image was stopped.");
        vfs::ComposedFiles files;
        std::string problem;
        CHECK(!swimsuits::ComposeMenu(gone, "", "", files, problem) && problem == x2 + "is missing." &&
                swimsuits::CantBeWorn(problem) == x2 + "is missing.\n\nTurn DOAX2 Costumes off in the launcher's Options to play without them.",
            "the game's start, the DOAX2 disc image not there: %s", swimsuits::CantBeWorn(problem).c_str());
        std::error_code ignored;
        std::filesystem::remove(file, ignored);
    }
}

// The disc images' whole check as the launcher's Options window makes it, with a Progress (swimsuit/swimsuits.h:
// HashWhole, CheckDisc's second stage, CheckCostumes): the loop's four outcomes on bytes of the test's own, the
// progress told before each piece and once more at the check's end, reaching its total (a stop asked for there a stop
// too); DOA4's costume archives' check on a disc image of the test's (the three archives at their sizes, zeros, in a
// sparse file) stopped part way, keeping nothing, then refused as damaged, and a read failing part way refused as
// unreadable, not damaged, each with the player's text (an image not there, one that isn't a disc image and one without
// chrone.afs too); and with private/settings.ini naming both disc images, both checks stopped part way (nothing kept),
// then made whole, the progress reaching the total, kept as the game keeps them (the DOAX2 one's only once RememberDisc
// keeps it, when CheckDisc doesn't), then taken from what's kept without a read, and the game's start (ComposeMenu)
// refused by DOA4's disc image as the launcher refuses it.
static void test_disc_check_progress()
{
    std::vector<uint8_t> bytes((20u << 20) + 123);
    for (size_t i = 0; i < bytes.size(); i++)
        bytes[i] = uint8_t((i * 2654435761u) >> 13);
    const patch::Sha256 sha = patch::Hash(bytes.data(), bytes.size());
    const uint64_t size = bytes.size(), piece = 8u << 20, never = ~0ull;
    const auto reader = [&](uint64_t failAt) {
        return [&bytes, failAt](uint64_t at, void* buffer, uint32_t length) {
            if (at + length > failAt)
                return false;
            memcpy(buffer, bytes.data() + at, length);
            return true;
        };
    };
    std::vector<std::pair<uint64_t, uint64_t>> told;
    const swimsuits::Progress record = [&](uint64_t done, uint64_t total) {
        told.emplace_back(done, total);
        return true;
    };
    uint64_t last = 0;
    const auto stopAt = [&](uint64_t at) {
        return swimsuits::Progress([&last, at](uint64_t done, uint64_t) {
            last = done;
            return done < at;
        });
    };
    using Pair = std::pair<uint64_t, uint64_t>;
    uint64_t done = 0;
    CHECK(swimsuits::HashWhole(reader(never), size, sha, done, size, record) == swimsuits::Whole::kSame && done == size, "the bytes whole");
    CHECK(told.size() == 4 && told[0] == Pair(0, size) && told[1] == Pair(piece, size) && told[2] == Pair(2 * piece, size) && told[3] == Pair(size, size),
        "told before each of the 3 pieces and at the end: %zu times, last %llu of %llu", told.size(), (unsigned long long)told.back().first,
        (unsigned long long)told.back().second);
    done = 0;
    CHECK(swimsuits::HashWhole(reader(never), size, sha, done, size, stopAt(piece)) == swimsuits::Whole::kStopped && done == piece && last == piece,
        "stopped before the second piece, %llu bytes hashed", (unsigned long long)done);
    // A stop asked for in the last piece, as the check's end is told: a stop too (review r8b, N1).
    done = 0;
    CHECK(swimsuits::HashWhole(reader(never), size, sha, done, size, stopAt(size)) == swimsuits::Whole::kStopped && done == size && last == size,
        "stopped as the end is told, %llu bytes hashed", (unsigned long long)done);
    done = 0;
    CHECK(swimsuits::HashWhole(reader(2 * piece + 5), size, sha, done, size, {}) == swimsuits::Whole::kUnreadable && done == 2 * piece,
        "a read failing in the third piece: unreadable, %llu bytes hashed", (unsigned long long)done);
    patch::Sha256 other = sha;
    other[0] ^= 1;
    done = 0;
    CHECK(swimsuits::HashWhole(reader(never), size, other, done, size, {}) == swimsuits::Whole::kOther && done == size, "other bytes");
    // A first archive of two: not the check's end, so no call there.
    told.clear();
    done = 0;
    CHECK(swimsuits::HashWhole(reader(never), size, sha, done, 2 * size, record) == swimsuits::Whole::kSame && told.size() == 3 &&
            told.back() == Pair(2 * piece, 2 * size),
        "the first of two archives: %zu calls", told.size());

    // A disc image of the test's: chrone.afs, chrtwo.afs and chrthree.afs at their sizes, zeros, in a sparse file (its
    // zeros not on the disk), chrthree.afs at the directory tree's root, chrone.afs left of it and chrtwo.afs right.
    const std::filesystem::path folder = std::filesystem::temp_directory_path() / "doa4_disc_check_test";
    std::error_code error;
    std::filesystem::remove_all(folder, error);
    std::filesystem::create_directories(folder / "data", error);
    struct Remove
    {
        std::filesystem::path path;
        ~Remove()
        {
            std::error_code ignored;
            std::filesystem::remove_all(path, ignored);
        }
    } remove{ folder };
    const struct
    {
        const char* name;
        uint32_t size;
        uint32_t entry; // its place in the directory's table
    } archives[] = { { "chrone.afs", 366094336, 28 }, { "chrtwo.afs", 548042752, 52 }, { "chrthree.afs", 762955776, 0 } };
    std::vector<uint8_t> head(0x14000, 0);
    memcpy(&head[0x10000], "MICROSOFT*XBOX*MEDIA", 20);
    const uint32_t rootSector = 0x22, rootSize = 0x800;
    memcpy(&head[0x10000 + 20], &rootSector, 4);
    memcpy(&head[0x10000 + 24], &rootSize, 4);
    uint32_t sector = 0x28;
    for (const auto& a : archives)
    {
        uint8_t* entry = &head[rootSector * 0x800 + a.entry];
        const uint16_t left = a.entry == 0 ? 28 / 4 : 0, right = a.entry == 0 ? 52 / 4 : 0;
        memcpy(entry, &left, 2);
        memcpy(entry + 2, &right, 2);
        memcpy(entry + 4, &sector, 4);
        memcpy(entry + 8, &a.size, 4);
        entry[12] = 0x20; // a file
        entry[13] = uint8_t(strlen(a.name));
        memcpy(entry + 14, a.name, strlen(a.name));
        sector += (a.size + 0x7FF) / 0x800;
    }
    const auto writeImage = [&](const std::string& path, const std::vector<uint8_t>& bytes) {
        bool made = false;
        if (const HANDLE file = CreateFileA(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr); file != INVALID_HANDLE_VALUE)
        {
            DWORD returned = 0, written = 0;
            DeviceIoControl(file, FSCTL_SET_SPARSE, nullptr, 0, nullptr, 0, &returned, nullptr);
            LARGE_INTEGER end{};
            end.QuadPart = LONGLONG(sector) * 0x800;
            made = WriteFile(file, bytes.data(), DWORD(bytes.size()), &written, nullptr) && written == bytes.size() &&
                SetFilePointerEx(file, end, nullptr, FILE_BEGIN) && SetEndOfFile(file);
            CloseHandle(file);
        }
        return made;
    };
    const std::string iso = (folder / "costumes.iso").string(), data = (folder / "data").string();
    CHECK(writeImage(iso, head), "the test's disc image made: %s", iso.c_str());
    std::string problem = "x";
    CHECK(swimsuits::CheckCostumes(iso, data, {}, problem, stopAt(100u << 20)) == swimsuits::CostumeCheck::kStopped && problem.empty() &&
            last >= (100u << 20) && last < (100u << 20) + piece && disc::Remembered(data, iso, "costumes").empty(),
        "DOA4's check stopped in chrone.afs (%llu bytes hashed): nothing to say, nothing kept (%s)", (unsigned long long)last, problem.c_str());
    told.clear();
    // What the player is told: the disc image, not its costume file (the user's words, 2026-11-29).
    const std::string doa4Image = "DOAX2 Costumes can't be enabled: the " GAME_TITLE " disc image ", damaged = doa4Image + "is corrupted.";
    CHECK(swimsuits::CheckCostumes(iso, data, {}, problem, record) == swimsuits::CostumeCheck::kDamaged && problem == damaged &&
            disc::Remembered(data, iso, "costumes").empty() && !told.empty() && told.back().first == 366094336 - 366094336 % piece,
        "zeros at the archives' sizes: damaged, nothing kept: %s", problem.c_str());
    // chrone.afs served from a source whose reads fail past 200 MB: a disc image that can't be read, not a damaged one.
    class Failing : public vfs::ExtentSource
    {
    public:
        uint64_t Size() const override { return 366094336; }
        bool Read(uint64_t at, void* buffer, uint32_t length) override
        {
            if (at + length > (200u << 20))
                return false;
            memset(buffer, 0, length);
            return true;
        }
    };
    auto failing = std::make_shared<vfs::ComposedFile>();
    failing->size = 366094336;
    vfs::ComposedFile::Extent extent;
    extent.length = failing->size;
    extent.from = vfs::ComposedFile::Extent::From::kSource;
    failing->extents.push_back(extent);
    failing->sources.push_back(std::make_shared<Failing>());
    const std::string unreadable = doa4Image + "can't be read.";
    CHECK(swimsuits::CheckCostumes(iso, data, { { "chrone.afs", failing } }, problem, stopAt(never)) == swimsuits::CostumeCheck::kUnreadable &&
            problem == unreadable && last == (200u << 20) - (200u << 20) % piece,
        "a read failing part way: %s", problem.c_str());
    // DOA4's disc image not there (its drive removed during the check, say), a file that isn't a disc image, and the
    // test's image with chrone.afs under another name: one of the costume archives not on it.
    CHECK(swimsuits::CheckCostumes("Z:\\nowhere\\doa4.iso", data, {}, problem) == swimsuits::CostumeCheck::kUnreadable && problem == doa4Image + "is missing.",
        "not there: %s", problem.c_str());
    const std::string junk = (folder / "junk.iso").string();
    std::ofstream(junk, std::ios::binary).write("x", 1);
    CHECK(swimsuits::CheckCostumes(junk, data, {}, problem) == swimsuits::CostumeCheck::kUnreadable && problem == unreadable,
        "not a disc image: %s", problem.c_str());
    std::vector<uint8_t> renamed = head;
    renamed[rootSector * 0x800 + 28 + 14 + 3] = 'b'; // chrone.afs's entry (at 28): its name, chrbne.afs
    const std::string noChrone = (folder / "nochrone.iso").string();
    CHECK(writeImage(noChrone, renamed) && swimsuits::CheckCostumes(noChrone, data, {}, problem) == swimsuits::CostumeCheck::kUnreadable &&
            problem == damaged,
        "without chrone.afs: %s", problem.c_str());
    // The game's start: the problem as the launcher's Options window shows it, then where to turn the costumes off.
    const std::string turnOff = "\n\nTurn DOAX2 Costumes off in the launcher's Options to play without them.";
    CHECK(swimsuits::CantBeWorn(damaged) == damaged + turnOff && swimsuits::CantBeWorn(unreadable) == unreadable + turnOff, "the game's start's");
    CHECK(swimsuits::CheckDisc("Z:\\nowhere\\x2.iso", data, nullptr, stopAt(0)) == swimsuits::DiscCheck::kMissing &&
        !swimsuits::Problem(swimsuits::DiscCheck::kStopped, "C:\\x\\x2.iso").empty());

    // The real disc images.
    const std::string doa4 = ringtest::Setting("disc_image"), doax2 = ringtest::Setting("doax2_disc_image");
    if (doa4.empty() || doax2.empty() || !std::filesystem::exists(doa4, error) || !std::filesystem::exists(doax2, error))
    {
        printf("  the real disc images skipped: private/settings.ini names no DOA4 and DOAX2 disc images that are there\n");
        return;
    }
    const std::string real = (folder / "real").string();
    const uint64_t costumes = 366094336ull + 548042752 + 762955776, doax2Archives = 236328960ull + 1169786880 + 1124382720;
    CHECK(swimsuits::CheckCostumes(doa4, real, {}, problem, stopAt(costumes / 2)) == swimsuits::CostumeCheck::kStopped &&
            disc::Remembered(real, doa4, "costumes").empty(),
        "DOA4's costume archives' check stopped at %llu bytes: nothing kept", (unsigned long long)last);
    told.clear();
    auto started = std::chrono::steady_clock::now();
    const auto since = [&] { return std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count(); };
    CHECK(swimsuits::CheckCostumes(doa4, real, {}, problem, record) == swimsuits::CostumeCheck::kOk && !told.empty() &&
            told.back() == Pair(costumes, costumes) && disc::Remembered(real, doa4, "costumes").size() == 64,
        "then whole in %.2f s, told %zu times, reaching %llu of %llu, kept: %s", since(), told.size(), (unsigned long long)told.back().first,
        (unsigned long long)told.back().second, problem.c_str());
    told.clear();
    CHECK(swimsuits::CheckCostumes(doa4, real, {}, problem, record) == swimsuits::CostumeCheck::kOk && told.empty(), "then from what's kept");
    CHECK(swimsuits::CheckDisc(doax2, real, nullptr, stopAt(doax2Archives / 3)) == swimsuits::DiscCheck::kStopped &&
            disc::Remembered(real, doax2, "doax2").empty(),
        "the DOAX2 disc image's check stopped at %llu bytes: nothing kept", (unsigned long long)last);
    told.clear();
    std::string identity;
    started = std::chrono::steady_clock::now();
    CHECK(swimsuits::CheckDisc(doax2, real, &identity, record, false) == swimsuits::DiscCheck::kOk && !told.empty() &&
            told.back() == Pair(doax2Archives, doax2Archives) && disc::Remembered(real, doax2, "doax2").empty(),
        "then whole in %.2f s without keeping it, reaching %llu of %llu", since(), (unsigned long long)told.back().first,
        (unsigned long long)told.back().second);
    swimsuits::RememberDisc(doax2, real);
    CHECK(identity.size() == 64 && disc::Remembered(real, doax2, "doax2") == identity, "kept by RememberDisc as CheckDisc keeps it");
    told.clear();
    CHECK(swimsuits::CheckDisc(doax2, real, nullptr, record) == swimsuits::DiscCheck::kOk && told.empty(), "then from what's kept");
    // The game's start with both disc images (the DOAX2 one's check kept): DOA4's not there, then the test's, whose
    // costume archives are zeros, refused as the launcher's Options window refuses them.
    vfs::ComposedFiles none;
    CHECK(!swimsuits::ComposeMenu(doax2, "Z:\\nowhere\\doa4.iso", real, none, problem) && problem == doa4Image + "is missing.",
        "the game's start, DOA4's disc image not there: %s", problem.c_str());
    CHECK(!swimsuits::ComposeMenu(doax2, iso, real, none, problem) && problem == damaged,
        "the game's start, DOA4's costume archives zeros: %s", problem.c_str());
}

// --swimsuit <DOA4 disc image> <data directory> <DEBUG_SWIMSUIT's value> <folder>: the archives DEBUG_SWIMSUIT composes,
// written whole to the folder as the game is served them, with their SHA-256s, to compare with tools\tnmodel.py's
// (convert, then repack). The converted models are in the data directory's cache/swimsuits.
static int SwimsuitTool(const char* disc, const char* data, const char* setting, const char* folder)
{
    vfs::ComposedFiles files;
    std::string problem;
    swimsuits::Request request;
    if (!swimsuits::ParseSwitch(setting, request, problem) || !swimsuits::Compose(request, disc, data, files, problem))
    {
        printf("%s\n", problem.c_str());
        return 1;
    }
    const auto device = vfs::OpenIsoDevice(disc, files);
    for (const auto& [path, composed] : files)
    {
        vfs::OpenRequest request;
        request.path = path;
        std::unique_ptr<vfs::File> file;
        vfs::OpenResult result;
        if (!device || device->Open(request, file, result) != 0)
            return printf("can't open %s\n", path.c_str()), 1;
        std::vector<uint8_t> bytes(size_t(file->Info().size));
        for (size_t done = 0; done < bytes.size();)
        {
            uint32_t transferred = 0;
            const uint32_t chunk = uint32_t(std::min<size_t>(bytes.size() - done, 1u << 24));
            if (file->Read(bytes.data() + done, chunk, done, transferred) != 0 || transferred != chunk)
                return printf("can't read %s\n", path.c_str()), 1;
            done += chunk;
        }
        const std::filesystem::path out = std::filesystem::path(folder) / path;
        std::filesystem::create_directories(out.parent_path());
        std::ofstream(out, std::ios::binary).write(reinterpret_cast<const char*>(bytes.data()), std::streamsize(bytes.size()));
        printf("%s %s (%zu bytes)\n", patch::Hex(patch::Hash(bytes.data(), bytes.size())).c_str(), out.string().c_str(), bytes.size());
    }
    return 0;
}

// --convert <frame .tpr> <frame .cat> <DOAX2 body .tpr> <DOAX2 swimsuit .tpr> <its .cat, or -> <out> [budget [head rings
// [,chains[,swinging pieces]] [catalog share [hands: 0 or 1 [breast motion: 0 or 1 [hands from: <costume .tpr> <its .cat>]]]]]]: tnmodel::Convert on
// extracted files (as tools\tnmodel.py convert takes them, to compare its bytes), writing <out> and, with a catalog of its
// own (the swimsuit's physics, the breast motion, another costume's hands), <out>.cat; the report on stdout. Budgets in
// hex.
// `--convert`'s optional `--entry=<archive:entry>` (the swimsuit's on the DOAX2 disc: its fur, tnmodel::Options::swimsuit),
// anywhere after `--convert`: taken out of the arguments, whose places stay as without it. Its value, or empty.
static std::string TakeEntry(int& argc, char** argv)
{
    std::string entry;
    int out = 2;
    for (int k = 2; k < argc; ++k)
    {
        if (strncmp(argv[k], "--entry=", 8) == 0)
            entry = argv[k] + 8;
        else
            argv[out++] = argv[k];
    }
    argc = out;
    return entry;
}

static int ConvertTool(int argc, char** argv, const std::string& entry)
{
    const auto read = [](const char* path) {
        std::ifstream in(path, std::ios::binary);
        return std::vector<uint8_t>(std::istreambuf_iterator<char>(in), {});
    };
    const std::vector<uint8_t> frame = read(argv[2]), catalog = read(argv[3]), body = read(argv[4]), suit = read(argv[5]);
    const std::vector<uint8_t> suitCat = strcmp(argv[6], "-") ? read(argv[6]) : std::vector<uint8_t>();
    const std::vector<uint8_t> handsModel = argc > 14 ? read(argv[13]) : std::vector<uint8_t>(),
                               handsCatalog = argc > 14 ? read(argv[14]) : std::vector<uint8_t>();
    tnmodel::Options options;
    options.budget = argc > 8 ? strtoull(argv[8], nullptr, 16) : 0;
    // "<rings>[,<chains>[,<pieces>]]": the head's rings and chains, and the most swinging pieces (type 0) of the girl's heads
    options.headRings = argc > 9 ? atoi(argv[9]) : 0;
    if (const char* comma = argc > 9 ? strchr(argv[9], ',') : nullptr)
    {
        options.headChains = atoi(comma + 1);
        if (const char* second = strchr(comma + 1, ','))
            options.headPieces = atoi(second + 1);
    }
    options.catalogShare = argc > 10 ? strtoull(argv[10], nullptr, 16) : 0;
    options.hands = argc > 11 ? atoi(argv[11]) != 0 : true;
    options.motion = argc > 12 ? atoi(argv[12]) != 0 : true;
    if (strcmp(argv[6], "-"))
        options.suitCatalog = &suitCat;
    if (argc > 14)
    {
        options.handsModel = &handsModel;
        options.handsCatalog = &handsCatalog;
    }
    options.swimsuit = entry;
    const tnmodel::Result result = tnmodel::Convert(frame, catalog, body, suit, options);
    for (const std::string& line : result.report)
        printf("%s\n", line.c_str());
    if (!result.error.empty())
        return printf("error: %s\n", result.error.c_str()), 1;
    std::ofstream(argv[7], std::ios::binary).write(reinterpret_cast<const char*>(result.model.data()), std::streamsize(result.model.size()));
    printf("wrote %s: %zu bytes\n", argv[7], result.model.size());
    if (!result.catalog.empty())
    {
        const std::string out = std::string(argv[7]) + ".cat";
        std::ofstream(out, std::ios::binary).write(reinterpret_cast<const char*>(result.catalog.data()), std::streamsize(result.catalog.size()));
        printf("wrote %s: %zu bytes\n", out.c_str(), result.catalog.size());
    }
    return 0;
}

static void test_version_patch()
{
    using namespace patchtest;
    using Extent = vfs::ComposedFile::Extent;

    // A source, and a result made of it: copied, added to, inserted, skipped, then copied from further back.
    std::vector<uint8_t> source(70000);
    uint32_t seed = 12345;
    for (uint8_t& byte : source)
    {
        seed = seed * 1103515245 + 12345;
        byte = uint8_t(seed >> 16);
    }
    std::vector<uint8_t> difference(200), insert(100);
    for (size_t i = 0; i < difference.size(); i++)
        difference[i] = uint8_t(i % 3 ? i : 0);
    for (size_t i = 0; i < insert.size(); i++)
        insert[i] = uint8_t(0xA0 + i);
    std::vector<uint8_t> result(source.begin() + 5000, source.begin() + 6000);
    for (size_t i = 0; i < difference.size(); i++)
        result.push_back(uint8_t(source[6000 + i] + difference[i]));
    result.insert(result.end(), insert.begin(), insert.end());
    result.insert(result.end(), 100, uint8_t(0));
    result.insert(result.end(), source.begin() + 100, source.begin() + 1100);
    Piece good;
    good.name = "data/file.bin";
    good.source = source;
    good.result = result;
    good.ops = { { 0, 5000, 1000 }, { 1, 0, 200 }, { 2, 0, 100 }, { 3, 0, 100 }, { 0, 100 - 6200, 1000 } };
    good.difference = difference;
    good.insert = insert;

    const std::vector<uint8_t> file = File({ good });
    patch::Patch patch;
    CHECK(patch::Read(file, patch).empty() && patch.pieces.size() == 1 && patch.Find("data/file.bin"), "a patch");
    std::vector<uint8_t> out;
    CHECK(ReadAndApply({ good }, source, &out).empty() && out == result, "applied");

    // The file cut short anywhere, or longer.
    int read = 0;
    for (size_t size = 0; size < file.size(); size++)
        read += patch::Read(std::vector<uint8_t>(file.begin(), file.begin() + ptrdiff_t(size)), patch).empty();
    CHECK(read == 0, "%d of the patch's %zu shorter files read", read, file.size());
    std::vector<uint8_t> longer = file;
    longer.push_back(0);
    CHECK(!patch::Read(longer, patch).empty(), "a byte after the last piece");
    std::vector<uint8_t> otherFormat = file;
    otherFormat[4] = 2;
    CHECK(!patch::Read(otherFormat, patch).empty(), "another format");

    // Streams that don't decompress to their sizes: cut short, or told a size they don't have.
    for (int stream = 0; stream < 3; stream++)
    {
        Piece cut = good;
        cut.storedCut[stream] = 1;
        CHECK(!ReadAndApply({ cut }, source).empty(), "stream %d cut short", stream);
        Piece larger = good, smaller = good;
        larger.sizeOff[stream] = 1;
        smaller.sizeOff[stream] = -1;
        CHECK(!ReadAndApply({ larger }, source).empty() && !ReadAndApply({ smaller }, source).empty(), "stream %d's size told wrong", stream);
    }
    // A stream told a size its piece allows but its bytes can't hold, 100 MB: refused before a buffer that size is made.
    Piece told = good;
    told.resultSize = 400u << 20;
    told.sizeOff[1] = (100 << 20) - int64_t(difference.size());
    CHECK(ReadAndApply({ told }, source).find("decompress") != std::string::npos, "a stream told a size its data doesn't have");

    // The streams' LZMA: liblzma's stream of a text decompresses into it (matches and all), the literal coder's of the
    // source into it.
    const std::vector<uint8_t> text = Text(), textStream(std::begin(kTextLzma), std::end(kTextLzma));
    const auto decompress = [](const std::vector<uint8_t>& stream, uint64_t size, std::vector<uint8_t>& out) {
        return patch::DecompressStream(stream.data(), stream.size(), size, out);
    };
    CHECK(decompress(textStream, text.size(), out) && out == text, "liblzma's stream of a text");
    CHECK(decompress(LiteralLzma::Encode(source), source.size(), out) && out == source, "the literal coder's stream of the source");
    CHECK(decompress({}, 0, out) && out.empty(), "no bytes for none");
    // Refused: the stream cut short anywhere, with a byte more, told other sizes, with properties LZMA doesn't have.
    int shorter = 0;
    for (size_t size = 0; size < textStream.size(); size++)
        shorter += decompress(std::vector<uint8_t>(textStream.begin(), textStream.begin() + ptrdiff_t(size)), text.size(), out);
    std::vector<uint8_t> longerStream = textStream;
    longerStream.push_back(0);
    CHECK(shorter == 0 && !decompress(longerStream, text.size(), out), "%d of the stream's shorter forms decompressed, or a byte after it", shorter);
    CHECK(!decompress(textStream, text.size() - 1, out) && !decompress(textStream, text.size() + 1, out) && !decompress(textStream, 0, out) &&
              !decompress({}, text.size(), out) && !decompress(textStream, (100u << 20), out),
        "a stream told another size");
    std::vector<uint8_t> unknownProperties = textStream;
    unknownProperties[0] = 9 * 5 * 5; // past lc 8, lp 4 and pb 4
    CHECK(!decompress(unknownProperties, text.size(), out), "properties LZMA doesn't have");
    // A bit flipped anywhere but in the dictionary's size, which the one-call decoder doesn't use: refused, or other
    // bytes (LZMA has no check of its own; a piece's result has its SHA-256).
    int refused = 0, same = 0;
    for (size_t i = 0; i < textStream.size(); i++)
    {
        for (int bit = 0; bit < 8 && (i == 0 || i >= 5); bit++)
        {
            std::vector<uint8_t> flipped = textStream;
            flipped[i] ^= uint8_t(1 << bit);
            if (!decompress(flipped, text.size(), out))
                refused++;
            else
                same += out == text;
        }
    }
    CHECK(same == 0 && refused > 0, "%d of the stream's flipped bits decompressed into the text, %d were refused", same, refused);

    // What the format bounds: the engine, the pieces' names, their ranges.
    Piece raw = good, lzms = good;
    raw.engine = 2;
    lzms.engine = 1;
    CHECK(ReadAndApply({ raw }, source).find("engine") != std::string::npos && ReadAndApply({ lzms }, source).find("engine") != std::string::npos,
        "an engine the game doesn't read (ops-raw, ops-lzms)");
    CHECK(!patch::Read(File({ good, good }), patch).empty(), "two pieces of one name");
    Piece ranged = good;
    ranged.unclaimed = { { 2000, 401 } };
    CHECK(!ReadAndApply({ ranged }, source).empty(), "a range past the piece's end");
    ranged.unclaimed = { { 1300, 100 } };
    CHECK(ReadAndApply({ ranged }, source).empty(), "a range within it");

    // Operations out of range, or the streams not adding up.
    const auto broken = [&](std::vector<Op> ops, size_t resultSize, size_t differences, size_t inserted) {
        Piece piece = good;
        piece.ops = std::move(ops);
        piece.result.assign(resultSize, 0);
        piece.difference.assign(differences, 1);
        piece.insert.assign(inserted, 2);
        return ReadAndApply({ piece }, source);
    };
    CHECK(!broken({ { 0, 69500, 1000 } }, 1000, 0, 0).empty(), "a copy past the source's end");
    CHECK(!broken({ { 1, 69990, 20 } }, 20, 20, 0).empty(), "an add past the source's end");
    CHECK(!broken({ { 0, -1, 10 } }, 10, 0, 0).empty(), "a copy before the source's start");
    CHECK(!broken({ { 0, 10, 10 }, { 0, INT64_MIN, 10 } }, 20, 0, 0).empty(), "the farthest seek back");
    CHECK(!broken({ { 0, INT64_MAX, 10 } }, 10, 0, 0).empty(), "the farthest seek ahead");
    CHECK(!broken({ { 2, 0, 101 } }, 100, 0, 101).empty(), "an insert past the result's end");
    CHECK(!broken({ { 3, 0, 5 }, { 3, 0, UINT64_MAX } }, 10, 0, 0).empty(), "a skip past the result's end");
    CHECK(!broken({ { 7, 0, 10 } }, 10, 0, 0).empty(), "an unknown operation");
    CHECK(!broken({ { 2, 0, 10 } }, 10, 0, 11).empty(), "an inserted byte left over");
    CHECK(!broken({ { 1, 0, 10 } }, 10, 5, 0).empty(), "differences that run out");
    CHECK(!broken({ { 2, 0, 9 } }, 10, 0, 9).empty(), "a result one byte short");
    // A wrong source or result.
    std::vector<uint8_t> otherSource = source;
    otherSource[69999] ^= 1;
    CHECK(ReadAndApply({ good }, otherSource).find("source") != std::string::npos, "another source");
    otherSource.pop_back();
    CHECK(ReadAndApply({ good }, otherSource).find("source") != std::string::npos, "a shorter source");
    Piece wrong = good;
    wrong.wrongResult = true;
    CHECK(ReadAndApply({ wrong }, source).find("result") != std::string::npos, "another result");

    // Composed with pages appended to the source: a copy across its end, an add from the pages, the extents as they come.
    std::vector<uint8_t> appended(300);
    for (size_t i = 0; i < appended.size(); i++)
        appended[i] = uint8_t(0x55 + i);
    Piece across = good;
    across.ops = { { 0, 69900, 200 }, { 1, 0, 100 } };
    across.difference.assign(100, 3);
    across.insert.clear();
    across.result.assign(source.begin() + 69900, source.end());
    across.result.insert(across.result.end(), appended.begin(), appended.begin() + 100);
    for (size_t i = 100; i < 200; i++)
        across.result.push_back(uint8_t(appended[i] + 3));
    CHECK(patch::Read(File({ across }), patch).empty(), "a patch reading past its source");
    vfs::ComposedFile composed;
    const auto reader = [&](uint64_t offset, uint8_t* buffer, size_t length) {
        if (offset > source.size() || length > source.size() - offset)
            return false;
        memcpy(buffer, source.data() + offset, length);
        return true;
    };
    CHECK(patch::Compose(patch.pieces[0], reader, appended, composed).empty(), "composed");
    CHECK(composed.size == 300 && composed.extents.size() == 3, "%zu extents", composed.extents.size());
    if (composed.extents.size() == 3)
    {
        const Extent& a = composed.extents[0];
        const Extent& b = composed.extents[1];
        const Extent& c = composed.extents[2];
        CHECK(a.offset == 0 && a.length == 100 && a.from == Extent::From::kDisc && a.at == 69900, "the source's part");
        CHECK(b.offset == 100 && b.length == 100 && b.from == Extent::From::kMemory && b.at == 0, "the pages' part");
        CHECK(c.offset == 200 && c.length == 100 && c.from == Extent::From::kMemory && c.at == 300, "the part made");
    }
    CHECK(!patch::Compose(patch.pieces[0], reader, std::vector<uint8_t>(150), composed).empty(), "pages too short for the add");

    // A composed file served by a disc image: reads across its extents, its size in queries and listings.
    const std::filesystem::path iso = std::filesystem::temp_directory_path() / ("doa4_patch_test_" + std::to_string(GetCurrentProcessId()) + ".iso");
    CHECK(WriteDiscImage(iso, "Data.bin", source), "a disc image");
    CHECK(patch::Read(File({ good }), patch).empty(), "the patch again");
    auto served = std::make_shared<vfs::ComposedFile>();
    CHECK(patch::Compose(patch.pieces[0], reader, {}, *served).empty(), "composed from the disc's file");
    {
        std::unique_ptr<vfs::Device> device = vfs::OpenIsoDevice(iso.string(), { { "data.bin", served } });
        CHECK(device != nullptr, "the disc image with its file composed");
        vfs::EntryInfo info;
        CHECK(device && device->Query("DATA.BIN", info) == 0 && info.size == result.size(), "the composed size: %llu", (unsigned long long)info.size);
        vfs::OpenRequest request;
        request.path = "data.bin";
        std::unique_ptr<vfs::File> opened;
        vfs::OpenResult opening;
        CHECK(device && device->Open(request, opened, opening) == 0 && opened, "opened");
        bool same = opened != nullptr;
        for (uint32_t i = 0; same && i < 400; i++)
        {
            seed = seed * 1103515245 + 12345;
            const uint64_t offset = (seed >> 8) % result.size();
            const uint32_t length = 1 + (seed >> 3) % 1500;
            std::vector<uint8_t> buffer(length, 0xEE);
            uint32_t transferred = 0;
            const uint32_t status = opened->Read(buffer.data(), length, offset, transferred);
            const uint32_t expected = uint32_t(std::min<uint64_t>(length, result.size() - offset));
            same = status == 0 && transferred == expected && memcmp(buffer.data(), result.data() + offset, expected) == 0;
        }
        CHECK(same, "reads across the composed file's extents");
        uint32_t transferred = 0;
        uint8_t byte = 0;
        CHECK(opened && opened->Read(&byte, 1, result.size(), transferred) != 0 && transferred == 0, "a read past the end");
        request.path = "";
        request.directory = true;
        std::unique_ptr<vfs::File> root;
        CHECK(device && device->Open(request, root, opening) == 0 && root && root->List().size() == 1 && root->List()[0].size == result.size(),
            "listed at its composed size");
    }
    // Compositions that don't fit the disc: an extent past the disc's file, extents short of the end, a file it lacks.
    for (const int kind : { 0, 1, 2 })
    {
        auto bad = std::make_shared<vfs::ComposedFile>(*served);
        std::string path = "data.bin";
        if (kind == 0)
            bad->extents = { Extent{ 0, bad->size, Extent::From::kDisc, source.size() - 10 } };
        else if (kind == 1)
            bad->extents.pop_back();
        else
            path = "other.bin";
        CHECK(vfs::OpenIsoDevice(iso.string(), { { path, bad } }) == nullptr, "a composition that doesn't fit (%d)", kind);
    }
    std::filesystem::remove(iso);

    // The texture layout the font composition follows, as tools\versionpatch.py's.
    const uint32_t tiled[][3] = { { 0, 0, 0 }, { 1, 0, 1 }, { 7, 0, 7 }, { 8, 0, 64 }, { 31, 0, 199 }, { 32, 0, 512 }, { 0, 1, 16 }, { 0, 2, 8 }, { 0, 8, 384 },
        { 0, 16, 2048 }, { 0, 31, 2488 }, { 0, 32, 32768 }, { 5, 9, 405 }, { 100, 200, 198532 }, { 511, 513, 538327 }, { 1023, 1023, 1048447 },
        { 640, 77, 86448 }, { 33, 991, 986041 } };
    for (const auto& [x, y, offset] : tiled)
        CHECK(patch::TiledOffset(x, y, 1024) == offset, "(%u, %u): %u", x, y, patch::TiledOffset(x, y, 1024));

    // A font composed: a package with one page of three glyphs (A, B, C), and a result table of two pages (C and a glyph
    // the source lacks; A and B).
    constexpr uint32_t kBase = 0x82000000, kPage = 1 << 20;
    std::vector<uint8_t> package(0x1000 + kPage);
    memcpy(package.data(), "XPR2", 4);
    SetBe32(package, 4, 0x1000 - 12); // the header's size: the textures' data at 0x1000
    SetBe32(package, 12, 1);
    SetBe32(package, 16 + 4, 0x100); // the resource's place and size: its fetch constant at 12 + 0x100 + 32 - 24
    SetBe32(package, 16 + 8, 32);
    SetBe32(package, 0x118, 2);                         // data at 0, 8-bit
    SetBe32(package, 0x11C, 1023 | 1023u << 13);        // 1024x1024
    const auto texel = [](uint32_t cell, uint32_t x, uint32_t y) { return patch::TiledOffset((cell % 32) * 32 + x, (cell / 32) * 32 + y, 1024); };
    for (uint32_t cell = 0; cell < 3; cell++)
    {
        for (uint32_t y = 0; y < 32; y++)
        {
            for (uint32_t x = 0; x < 32; x++)
                package[0x1000 + texel(cell, x, y)] = uint8_t(0x40 * (cell + 1) + (x + y) % 16);
        }
    }
    const auto table = [](std::vector<uint8_t>& image, const std::vector<std::pair<uint32_t, std::vector<uint16_t>>>& pages) {
        image.assign(0x1000, 0);
        uint32_t list = 0x400;
        for (size_t page = 0; page < pages.size(); page++)
        {
            SetBe32(image, 0x100 + page * 16, pages[page].first);
            SetBe32(image, 0x100 + page * 16 + 4, uint32_t(pages[page].second.size()));
            SetBe32(image, 0x100 + page * 16 + 8, 0x04000400);
            SetBe32(image, 0x100 + page * 16 + 12, kBase + list);
            for (const uint16_t code : pages[page].second)
            {
                image[list] = uint8_t(code >> 8);
                image[list + 1] = uint8_t(code);
                list += 2;
            }
        }
    };
    std::vector<uint8_t> sourceImage, resultImage, pages;
    table(sourceImage, { { 0, { 'A', 'B', 'C' } } });
    table(resultImage, { { 5, { 'C', 0x5000 } }, { 6, { 'A', 'B' } } });
    patch::Font font;
    font.mode = 2;
    font.sourceTable = kBase + 0x100;
    font.sourcePages = 1;
    font.targetTable = kBase + 0x100;
    font.targetPages = 2;
    CHECK(patch::ComposeFont(font, package, sourceImage, kBase, resultImage, kBase, pages).empty() && pages.size() == 2 * kPage, "a font composed");
    bool placed = pages.size() == 2 * kPage;
    // (page, cell) of the result, and the source's cell it must hold, or -1: blank.
    const int expected[][3] = { { 0, 0, 2 }, { 0, 1, -1 }, { 0, 2, -1 }, { 1, 0, 0 }, { 1, 1, 1 } };
    for (const auto& [page, cell, from] : expected)
    {
        for (uint32_t y = 0; placed && y < 32; y++)
        {
            for (uint32_t x = 0; placed && x < 32; x++)
                placed = pages[page * kPage + texel(cell, x, y)] == (from < 0 ? 0 : package[0x1000 + texel(uint32_t(from), x, y)]);
        }
    }
    CHECK(placed, "each glyph in its cell, the one the source lacks blank");
    font.targetTable = kBase + 0xFF8; // the table past the image's end
    CHECK(!patch::ComposeFont(font, package, sourceImage, kBase, resultImage, kBase, pages).empty(), "a table outside the image");
    font.targetTable = kBase + 0x100;
    SetBe32(package, 0x11C, 511 | 1023u << 13); // a page that isn't 1024x1024
    CHECK(!patch::ComposeFont(font, package, sourceImage, kBase, resultImage, kBase, pages).empty(), "a page of another size");
    package.resize(0x1000 + kPage / 2);
    SetBe32(package, 0x11C, 1023 | 1023u << 13);
    CHECK(!patch::ComposeFont(font, package, sourceImage, kBase, resultImage, kBase, pages).empty(), "a page past the package's end");

    // The image's code and .pdata cleared, the rest kept, sections past the image's end clipped.
    std::vector<uint8_t> image(0x1000, 0xCC);
    memset(image.data(), 0, 0x400);
    image[0] = 'M';
    image[1] = 'Z';
    const uint32_t pe = 0x80, optional = 0xE0;
    memcpy(&image[0x3C], &pe, 4);
    memcpy(&image[pe], "PE\0\0", 4);
    const uint16_t sections = 4;
    memcpy(&image[pe + 6], &sections, 2);
    memcpy(&image[pe + 20], &optional, 2);
    struct Section
    {
        const char* name;
        uint32_t address, size, flags;
    };
    const Section layout[] = { { ".text", 0x400, 0x100, 0x60000020 }, { ".pdata", 0x500, 0x80, 0x40000040 }, { ".data", 0x600, 0x100, 0xC0000040 },
        { "PSFD00", 0xF00, 0x10000, 0x60000020 } };
    for (size_t i = 0; i < std::size(layout); i++)
    {
        uint8_t* entry = &image[pe + 24 + optional + i * 40];
        memcpy(entry, layout[i].name, strlen(layout[i].name));
        memcpy(entry + 8, &layout[i].size, 4);
        memcpy(entry + 12, &layout[i].address, 4);
        memcpy(entry + 36, &layout[i].flags, 4);
    }
    CHECK(disc::ClearCode(image), "a PE image");
    const auto all = [&](size_t from, size_t to, uint8_t value) { return std::all_of(image.begin() + ptrdiff_t(from), image.begin() + ptrdiff_t(to), [&](uint8_t b) { return b == value; }); };
    CHECK(all(0x400, 0x580, 0) && all(0x580, 0xF00, 0xCC) && all(0xF00, 0x1000, 0) && image[0] == 'M', "code and .pdata cleared, the rest kept");
    image[0] = 'X';
    CHECK(!disc::ClearCode(image), "not a PE image");

    // What's remembered about a disc image, by its path, size and modification time.
    const std::filesystem::path data = std::filesystem::temp_directory_path() / ("doa4_checks_test_" + std::to_string(GetCurrentProcessId()));
    std::filesystem::remove_all(data);
    const std::filesystem::path disc = data / "Some Disc.iso";
    std::filesystem::create_directories(data);
    {
        std::ofstream image(disc, std::ios::binary);
        image << "a disc image";
    }
    const std::string folder = data.string(), path = disc.string();
    CHECK(disc::Remembered(folder, path, "patched").empty(), "nothing yet");
    disc::Remember(folder, path, "patched", "abc");
    disc::Remember(folder, path, "identity", "0123456789ABCDEF");
    disc::Remember(folder, path, "patched", "def");
    std::string upper = path;
    std::transform(upper.begin(), upper.end(), upper.begin(), [](unsigned char c) { return char(std::toupper(c)); });
    CHECK(disc::Remembered(folder, path, "patched") == "def" && disc::Remembered(folder, upper, "identity") == "0123456789ABCDEF", "remembered");
    CHECK(disc::Remembered("", path, "patched").empty(), "without a data directory");
    {
        std::ofstream image(disc, std::ios::binary | std::ios::app);
        image << ", changed";
    }
    CHECK(disc::Remembered(folder, path, "patched").empty(), "forgotten once the disc image changes");
    std::filesystem::remove_all(data);
}

// ---------------------------------------------------------------------------------------------
// The title's SPA data (its achievements, strings and images) from the executable's resources

static bool ReadFile(const char* path, std::vector<uint8_t>& data)
{
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file)
        return false;
    data.resize(size_t(file.tellg()));
    file.seekg(0);
    file.read(reinterpret_cast<char*>(data.data()), std::streamsize(data.size()));
    return bool(file);
}

// A string's FNV-1a hash: the tests check the game's own text by it rather than spell it out.
static uint32_t Fnv1a(const std::string& text)
{
    uint32_t hash = 2166136261u;
    for (unsigned char c : text)
        hash = (hash ^ c) * 16777619u;
    return hash;
}

static void test_spa()
{
    // An XEX header shorter than its own fields, refused (Data::Load), not its optional headers read from past its end.
    {
        std::vector<uint8_t> bad(0x20, 0);
        memcpy(bad.data(), "XEX2", 4);
        bad[11] = 0x10;   // the header's size, big-endian
        bad[0x14] = 0x10; // 0x10000000 optional headers
        std::string why;
        spa::Data data;
        CHECK(!data.Load(bad, {}, &why) && !why.empty(), "a header of 0x10 bytes: %s", why.c_str());
    }

    std::vector<uint8_t> xex, image;
    if (!ReadFile("private/default.xex", xex) || !ReadFile("private/default.pe", image))
    {
        printf("  skipped: no private/default.xex and default.pe\n");
        return;
    }
    CHECK(spa::Load(xex, image), "the SPA data");
    CHECK(spa::TitleName(1) == "DEAD OR ALIVE 4", "title \"%s\"", spa::TitleName(1).c_str());
    CHECK(spa::DefaultLanguage() == 1, "default language %u", spa::DefaultLanguage());
    uint32_t gamerscore = 0;
    for (const spa::Achievement& achievement : spa::Achievements())
        gamerscore += achievement.gamerscore;
    CHECK(spa::Achievements().size() == 45 && gamerscore == 1000, "%zu achievements, %u gamerscore", spa::Achievements().size(), gamerscore);
    const spa::Achievement* survival = spa::FindAchievement(15);
    // Its English name, a medal in Survival (by its hash).
    CHECK(survival && Fnv1a(spa::String(survival->nameId, 1)) == 0xB4F175BD && survival->gamerscore == 10 && survival->imageId == 15,
        "achievement 15");
    CHECK(survival && spa::String(survival->nameId, 2) != spa::String(survival->nameId, 1) && !spa::String(survival->nameId, 2).empty(),
        "achievement 15's name in Japanese");
    CHECK(!spa::FindAchievement(24), "no achievement 24");
    // The title's image, the window's icon: a 64x64 PNG.
    const std::vector<uint8_t> title = spa::TitleImage();
    uint32_t width = 0, height = 0;
    std::vector<uint8_t> bgra;
    CHECK(util::DecodeImage(title.data(), title.size(), width, height, false, bgra) && width == 64 && height == 64, "title image %ux%u",
        width, height);
    width = height = 20;
    CHECK(util::DecodeImage(title.data(), title.size(), width, height, true, bgra) && bgra.size() == 20 * 20 * 4, "scaled to 20x20");
    const std::vector<uint8_t> picture = survival ? spa::Image(survival->imageId) : std::vector<uint8_t>();
    width = height = 0;
    CHECK(util::DecodeImage(picture.data(), picture.size(), width, height, true, bgra) && width == 64 && height == 64,
        "achievement 15's picture %ux%u", width, height);

    // The launcher's own copy (spa::Data), from the same executable: the same achievements, 15 of them secret (shown
    // only once earned: the six hidden characters, 100 hours' play and eight of DOA Online's).
    spa::Data data;
    CHECK(data.Load(xex, image) && data.Achievements().size() == 45, "a Data of its own: %zu achievements", data.Achievements().size());
    uint32_t secret = 0;
    for (const spa::Achievement& achievement : data.Achievements())
        secret += !achievement.Shown();
    const spa::Achievement* helena = data.FindAchievement(31);
    CHECK(secret == 15 && helena && !helena->Shown() && data.FindAchievement(15) && data.FindAchievement(15)->Shown(), "%u secret", secret);
    const spa::Data copy = data;
    CHECK(copy.String(survival ? survival->nameId : 0, 1) == spa::String(survival ? survival->nameId : 0, 1) && copy.Image(15) == picture,
        "a copy reads the same");
    std::string problem;
    spa::Data none;
    CHECK(!none.Load(std::vector<uint8_t>(16), image, &problem) && !none.Loaded() && none.Achievements().empty() && !problem.empty(),
        "no executable: %s", problem.c_str());
}

// The achievements file's reader, which the runtime and the launcher share.
static void test_achievement_file()
{
    const std::filesystem::path data = std::filesystem::temp_directory_path() / "doa4_achievement_file_test";
    std::filesystem::remove_all(data);
    const std::filesystem::path file = achievements::FileIn(data);
    CHECK(file == data / "content" / "B13EBABEBABEBABE" / "544307D1" / "achievements.txt", "%s", file.string().c_str());
    CHECK(achievements::Read(file).empty(), "no file, none earned");
    std::filesystem::create_directories(file.parent_path());
    {
        std::ofstream out(file, std::ios::binary);
        out << "; a comment\r\n"
               "15 2026-11-09T18:26:42Z 10 Bronze in Survival (Single)\r\n"
               "\r\n"
               "not an achievement\r\n"
               "65536 2026-11-09T18:26:42Z 0 too big\r\n"
               "19\t2026-11-10T01:05:09Z\t10\r\n"
               "15 2027-01-01T00:00:00Z 10 again: the first stands\r\n"
               "7\n";
    }
    const std::map<uint32_t, std::string> earned = achievements::Read(file);
    CHECK(earned.size() == 3 && earned.count(15) && earned.at(15) == "2026-11-09T18:26:42Z" && earned.count(19) &&
            earned.at(19) == "2026-11-10T01:05:09Z" && earned.count(7) && earned.at(7).empty(),
        "%zu earned", earned.size());
    std::filesystem::remove_all(data);
}

// The game writing achievements (XUserWriteAchievements through XMsg), recorded in the profile's file.
static void test_achievements()
{
    if (!spa::Loaded())
    {
        printf("  skipped: no SPA data\n");
        return;
    }
    Call call;
    const std::string previous = config::DataDirectory();
    const std::filesystem::path directory = std::filesystem::temp_directory_path() / "doa4_achievements_test";
    std::filesystem::remove_all(directory);
    config::SetDataDirectory(directory.string());
    achievements::Reset();
    // As the game writes them: XMsgStartIORequest(0xFB, 0xB0008, overlapped, { count, list }, 8), 8 bytes an achievement
    // (the game user, its ID). User 1 has no profile.
    const uint32_t request = Scratch() + 0x200, list = Scratch() + 0x210, overlapped = Scratch() + 0x240;
    const uint32_t written[3][2] = { { 0, 15 }, { 1, 16 }, { 0, 19 } };
    guest::StoreU32(request, 3);
    guest::StoreU32(request + 4, list);
    for (uint32_t i = 0; i < 3; i++)
    {
        guest::StoreU32(list + i * 8, written[i][0]);
        guest::StoreU32(list + i * 8 + 4, written[i][1]);
    }
    memset(guest::ToHost(overlapped), 0, 0x1C);
    CHECK(call(__imp__XMsgStartIORequest, 0xFB, 0xB0008, overlapped, request, 8) == 997 && guest::LoadU32(overlapped) == 0, "result %08X",
        guest::LoadU32(overlapped));
    CHECK(achievements::Earned(15) && achievements::Earned(19) && !achievements::Earned(16), "earned 15 and 19, not 16");
    CHECK(!achievements::Earn(0, 15), "15 again isn't new");
    achievements::Reset();
    CHECK(achievements::Earned(15) && achievements::Earned(19) && !achievements::Earned(16), "read back from the file");
    std::ifstream file(achievements::FilePath());
    std::string line, lines;
    int count = 0;
    while (std::getline(file, line))
    {
        if (!line.empty() && line[0] != ';')
            count++, lines += line + "|";
    }
    // Each line has the achievement's gamerscore and English name, as the SPA data has them.
    const spa::Achievement* fifteen = spa::FindAchievement(15);
    CHECK(count == 2 && lines.find("15 ") == 0 && fifteen && lines.find("10 " + spa::String(fifteen->nameId, 1) + "|") != std::string::npos &&
            lines.find("|19 ") != std::string::npos,
        "the file's lines: %s", lines.c_str());
    // Bounded: a count the game never writes is refused.
    guest::StoreU32(request, 100000);
    CHECK(call(__imp__XMsgStartIORequest, 0xFB, 0xB0008, overlapped, request, 8) == 997 && guest::LoadU32(overlapped) == 0x80070057,
        "too many: %08X", guest::LoadU32(overlapped));
    file.close();
    achievements::Reset();
    std::filesystem::remove_all(directory);
    config::SetDataDirectory(previous);
}

// ---------------------------------------------------------------------------------------------
// netplay::journal: a replay with other calls than the first run's (a rollback's), answered where they're the same

static int g_journalPlays = 0, g_journalQueries = 0, g_journalReleases = 0;
static uint32_t g_journalNextId = 100;

static void JournalPlay(PPCContext& ctx, uint8_t*)
{
    g_journalPlays++;
    ctx.r3.u64 = g_journalNextId++;
}

static void JournalQuery(PPCContext& ctx, uint8_t*)
{
    g_journalQueries++;
    guest::StoreU32(ctx.r5.u32, 0x12345678); // an out argument on the caller's stack
    ctx.r3.u64 = 7;
}

static void JournalRelease(PPCContext&, uint8_t*)
{
    g_journalReleases++;
}

static void test_journal_divergence()
{
    namespace journal = netplay::journal;
    // A stack, and a processor control region giving its bounds, for the spans the journal watches.
    const uint32_t stack = guest::SystemAlloc(0x10000), pcr = guest::SystemAlloc(0x1000);
    guest::StoreU32(pcr + 0x70, stack + 0x10000);
    guest::StoreU32(pcr + 0x74, stack);
    PPCContext ctx{};
    ctx.r1.u64 = stack + 0x8000;
    ctx.r13.u64 = pcr;
    const uint32_t block = ctx.r1.u32 + 96, out = ctx.r1.u32 + 64;
    constexpr uint32_t kPlay = 0x1000, kQuery = 0x2000, kRelease = 0x3000, kObject = 0x5000;
    journal::FunctionInfo play, query, release;
    play.address = kPlay;
    play.arguments = journal::kArgumentR3;
    play.blockRegister = 4;
    play.blockFields = { { 0, 4 } }; // the sound's number
    play.nearFrames = 2;
    query.address = kQuery;
    query.arguments = journal::kArgumentR3 | 0x1; // r3, r4
    release.address = kRelease;
    journal::Describe({ play, query, release });
    const auto Play = [&](uint32_t sound) {
        guest::StoreU32(block, sound);
        ctx.r3.u64 = kObject;
        ctx.r4.u64 = block;
        ctx.r5.u64 = 0xDEAD; // a leftover the function doesn't read
        ctx.lr = 0x82000100;
        journal::Call(kPlay, JournalPlay, ctx, guest::g_base);
        return ctx.r3.u32;
    };
    const auto Query = [&](uint32_t which) {
        guest::StoreU32(out, 0);
        ctx.r3.u64 = kObject;
        ctx.r4.u64 = which;
        ctx.r5.u64 = out;
        ctx.lr = 0x82000200;
        journal::Call(kQuery, JournalQuery, ctx, guest::g_base);
        return ctx.r3.u32;
    };
    const auto Release = [&](uint32_t object) {
        ctx.r3.u64 = object;
        ctx.lr = 0x82000300;
        journal::Defer(kRelease, JournalRelease, ctx, guest::g_base);
    };

    // The first run: frame 10 plays sound 5 and queries, frame 11 plays sound 6 and releases an object.
    netplay::SetFrame(10);
    journal::Record();
    CHECK(Play(5) == 100 && g_journalPlays == 1, "first run's sound 5: %u plays", g_journalPlays);
    CHECK(Query(1) == 7 && g_journalQueries == 1 && guest::LoadU32(out) == 0x12345678, "first run's query");
    netplay::SetFrame(11);
    CHECK(Play(6) == 101, "first run's sound 6");
    Release(0x7000);
    CHECK(g_journalReleases == 0, "a release is deferred");

    // Rolled back to frame 10 and replayed with other input: the same query (answered, its out argument written),
    // another sound (made), no sound 5; at frame 11 sound 6 again (answered) and no release.
    netplay::SetFrame(10);
    journal::ReplayFrom(10);
    CHECK(Query(1) == 7 && g_journalQueries == 1 && guest::LoadU32(out) == 0x12345678, "the same query answered from the record");
    CHECK(!journal::MadeInReplay(kQuery), "an answered call isn't one the replay made");
    CHECK(Query(2) == 7 && g_journalQueries == 2, "a query with another argument made");
    CHECK(journal::MadeInReplay(kQuery), "the replay made the query");
    CHECK(Play(9) == 102 && g_journalPlays == 3, "a sound the record doesn't hold made");
    CHECK(journal::MadeInReplay(kPlay), "the replay made the sound");
    netplay::SetFrame(11);
    CHECK(Play(6) == 101 && g_journalPlays == 3, "the same sound at the same frame answered");
    CHECK(!journal::MadeInReplay(kPlay), "the latest sound answered");
    netplay::SetFrame(12);
    journal::FinishReplay();
    CHECK(!journal::MadeInReplay(kQuery), "no replay under way");
    journal::Statistics statistics = journal::GetStatistics();
    CHECK(statistics.replayed == 2 && statistics.mismatched == 2, "answered %llu, made %llu", (unsigned long long)statistics.replayed,
        (unsigned long long)statistics.mismatched);
    // Sound 5 (frame 10) may still match a sound up to 2 frames away, until frame 13; the release is dropped at once.
    CHECK(statistics.unreplayed == 1 && statistics.releasesDropped == 1, "abandoned %llu, releases dropped %llu",
        (unsigned long long)statistics.unreplayed, (unsigned long long)statistics.releasesDropped);
    journal::OnFrame(13, 0);
    statistics = journal::GetStatistics();
    CHECK(statistics.unreplayed == 2, "sound 5 abandoned once passed: %llu", (unsigned long long)statistics.unreplayed);

    // A sound replayed a frame later than recorded is the same sound.
    netplay::SetFrame(20);
    CHECK(Play(8) == 103, "first run's sound 8");
    netplay::SetFrame(20);
    journal::ReplayFrom(20);
    netplay::SetFrame(21);
    CHECK(Play(8) == 103 && g_journalPlays == 4, "sound 8 a frame later answered");
    netplay::SetFrame(22);
    journal::FinishReplay();
    statistics = journal::GetStatistics();
    CHECK(statistics.replayedNear == 1, "answered from another frame's record: %llu", (unsigned long long)statistics.replayedNear);

    // A replay of the same frames, as a sync test's: everything answered, nothing made or abandoned.
    netplay::SetFrame(30);
    Play(3);
    Query(1);
    netplay::SetFrame(30);
    journal::ReplayFrom(30);
    const journal::Statistics before = journal::GetStatistics();
    Play(3);
    Query(1);
    netplay::SetFrame(31);
    journal::FinishReplay();
    statistics = journal::GetStatistics();
    CHECK(statistics.replayed == before.replayed + 2 && statistics.mismatched == before.mismatched && statistics.unreplayed == before.unreplayed,
        "the same calls all answered");
    journal::Stop();
    CHECK(g_journalReleases == 0, "the dropped release never made");
    journal::Describe({});
}

// A session's input delays (netplay/session.h: DelaysFor and FitsFor), at the points session 2's and session 9's
// matrices measured on this PC (ANALYSIS.md, Phase 6, Route 2 under network conditions; Rollback in sessions' fights):
// lockstep's delay with a frame to spare, and a rollback fight's from what fits.
static void test_netplay_delays()
{
    namespace session = netplay::session;
    // What fits beside a frame, as measured (the matrix of The input delays a session chooses): two instances on 16 logical
    // processors, a replayed frame 2.18 ms, a present one 2.13, a load 0.92 after 3.67 ms of waiting for the GPU's draws:
    // 6 frames; on 2 logical processors, 5.49, 5.21, 0.82 and 3.57 ms: 2; one instance a PC (a replayed frame 1.75 ms): 7.
    CHECK(session::FitsFor(2180, 2130, 920, 3670, 8) == 6, "%u", session::FitsFor(2180, 2130, 920, 3670, 8));
    CHECK(session::FitsFor(5490, 5210, 820, 3570, 8) == 2, "%u", session::FitsFor(5490, 5210, 820, 3570, 8));
    CHECK(session::FitsFor(1750, 1800, 800, 3500, 8) == 7, "%u", session::FitsFor(1750, 1800, 800, 3500, 8));
    // The wait, the load and a first replayed frame longer than a frame: none fits; nor with a present frame that leaves
    // the GPU no time; at most the window.
    CHECK(session::FitsFor(13000, 13000, 1000, 3500, 8) == 0, "%u", session::FitsFor(13000, 13000, 1000, 3500, 8));
    CHECK(session::FitsFor(8000, 14000, 1000, 3500, 8) == 0, "%u", session::FitsFor(8000, 14000, 1000, 3500, 8));
    CHECK(session::FitsFor(500, 500, 500, 2000, 8) == 8, "%u", session::FitsFor(500, 500, 500, 2000, 8));
    // Round trips (mean, 95th percentile) with 2 ms of work: lockstep needs ceil((RTT / 2 + 2) / 16.7) - 1, and takes one
    // more (session 9's best: 3 at 70 ms, 4-5 at 130, 7 at 210, 10 at 310); rollback with 6 fitting, at least 2 (or the
    // frames the other's input takes, if fewer), and 4 at 310 ms (session 9's best).
    struct Point
    {
        double rtt, high;
        uint32_t late, needed, lockstep, rollback6, rollback1;
    };
    const Point points[] = {
        { 100, 300, 1, 0, 1, 1, 1 },               // no latency: no rollback at 1
        { 70000, 78000, 3, 2, 3, 2, 2 },           // 30 ms, 10 ms of jitter
        { 130000, 138000, 5, 4, 5, 2, 4 },         // 60 ms
        { 210000, 218000, 7, 6, 7, 2, 6 },         // 100 ms
        { 310000, 318000, 10, 9, 10, 4, 9 },       // 150 ms
        { 410000, 418000, 13, 12, 13, 7, 12 },     // 200 ms
        { 210000, 280000, 7, 6, 8, 2, 6 },         // a 95th percentile far above the mean: what it needs
    };
    for (const Point& p : points)
    {
        const session::DelayChoice choice = session::DelaysFor(p.rtt, p.high, 2000, 6);
        CHECK(choice.late == p.late && choice.needed == p.needed && choice.lockstep == p.lockstep && choice.rollback == p.rollback6,
            "%.0f us: late %u, needed %u, lockstep %u, rollback %u", p.rtt, choice.late, choice.needed, choice.lockstep, choice.rollback);
        CHECK(session::DelaysFor(p.rtt, p.high, 2000, 1).rollback == p.rollback1, "%.0f us: rollback %u with 1 fitting", p.rtt,
            session::DelaysFor(p.rtt, p.high, 2000, 1).rollback);
    }
    // Bounded: a round trip of 10 s takes the most delay there is (30 frames).
    CHECK(session::DelaysFor(10e6, 10e6, 2000, 0).lockstep == 30 && session::DelaysFor(10e6, 10e6, 2000, 0).rollback == 30);
}

// The store map's miss handler (ppc_overrides.h), which the generated code calls with every register live
// (preserve_all): it must give them all back whole, the YMM registers' upper halves too, where the generated code keeps
// VMX's floating point in double precision. Clang ended it with a vzeroupper, which cleared them after restoring them:
// whenever the page log watched pages (savestates, rollback), the cloth and hair simulations' vectors lost two of their
// lanes, and Kasumi's sash and hair stretched across the screen (ANALYSIS.md, Phase 6).
static void test_store_miss_preserves_registers()
{
    // The 16 YMM registers, 4 words each, then rax, rcx, rdx, rsi, rdi, r8, r9 and r10 (preserve_all keeps every
    // general purpose register but r11; rcx and rdx are set to the arguments after their own check).
    constexpr size_t kWords = 16 * 4 + 8;
    uint64_t in[kWords], out[kWords] = {};
    for (size_t i = 0; i < kWords; i++)
        in[i] = 0x0123456789ABCDEFull * uint64_t(i + 1) ^ (uint64_t(i) << 56);
    const uint32_t address = guest::SystemAlloc(0x1000);
    for (int armed = 0; armed < 2; armed++)
    {
        // A miss on a page the page log armed (it isn't logging here, so the miss just quiets the page), and one on a quiet page.
        guest::StoreMap()[address >> guest::kStorePageShift] = uint8_t(armed);
        in[64 + 1] = address; // rcx, rdx: the arguments, as the generated code passes them
        in[64 + 2] = 4;
        __asm__ volatile(
            "vmovdqu 0x000(%[in]), %%ymm0\n\t"
            "vmovdqu 0x020(%[in]), %%ymm1\n\t"
            "vmovdqu 0x040(%[in]), %%ymm2\n\t"
            "vmovdqu 0x060(%[in]), %%ymm3\n\t"
            "vmovdqu 0x080(%[in]), %%ymm4\n\t"
            "vmovdqu 0x0A0(%[in]), %%ymm5\n\t"
            "vmovdqu 0x0C0(%[in]), %%ymm6\n\t"
            "vmovdqu 0x0E0(%[in]), %%ymm7\n\t"
            "vmovdqu 0x100(%[in]), %%ymm8\n\t"
            "vmovdqu 0x120(%[in]), %%ymm9\n\t"
            "vmovdqu 0x140(%[in]), %%ymm10\n\t"
            "vmovdqu 0x160(%[in]), %%ymm11\n\t"
            "vmovdqu 0x180(%[in]), %%ymm12\n\t"
            "vmovdqu 0x1A0(%[in]), %%ymm13\n\t"
            "vmovdqu 0x1C0(%[in]), %%ymm14\n\t"
            "vmovdqu 0x1E0(%[in]), %%ymm15\n\t"
            "movq 0x200(%[in]), %%rax\n\t"
            "movq 0x208(%[in]), %%rcx\n\t"
            "movq 0x210(%[in]), %%rdx\n\t"
            "movq 0x218(%[in]), %%rsi\n\t"
            "movq 0x220(%[in]), %%rdi\n\t"
            "movq 0x228(%[in]), %%r8\n\t"
            "movq 0x230(%[in]), %%r9\n\t"
            "movq 0x238(%[in]), %%r10\n\t"
            // A call as the generated code makes it: the stack aligned, with the shadow space Windows' convention has.
            "movq %%rsp, %%rbx\n\t"
            "andq $-16, %%rsp\n\t"
            "subq $32, %%rsp\n\t"
            "callq PPCStoreMiss\n\t"
            "movq %%rbx, %%rsp\n\t"
            "vmovdqu %%ymm0, 0x000(%[out])\n\t"
            "vmovdqu %%ymm1, 0x020(%[out])\n\t"
            "vmovdqu %%ymm2, 0x040(%[out])\n\t"
            "vmovdqu %%ymm3, 0x060(%[out])\n\t"
            "vmovdqu %%ymm4, 0x080(%[out])\n\t"
            "vmovdqu %%ymm5, 0x0A0(%[out])\n\t"
            "vmovdqu %%ymm6, 0x0C0(%[out])\n\t"
            "vmovdqu %%ymm7, 0x0E0(%[out])\n\t"
            "vmovdqu %%ymm8, 0x100(%[out])\n\t"
            "vmovdqu %%ymm9, 0x120(%[out])\n\t"
            "vmovdqu %%ymm10, 0x140(%[out])\n\t"
            "vmovdqu %%ymm11, 0x160(%[out])\n\t"
            "vmovdqu %%ymm12, 0x180(%[out])\n\t"
            "vmovdqu %%ymm13, 0x1A0(%[out])\n\t"
            "vmovdqu %%ymm14, 0x1C0(%[out])\n\t"
            "vmovdqu %%ymm15, 0x1E0(%[out])\n\t"
            "movq %%rax, 0x200(%[out])\n\t"
            "movq %%rcx, 0x208(%[out])\n\t"
            "movq %%rdx, 0x210(%[out])\n\t"
            "movq %%rsi, 0x218(%[out])\n\t"
            "movq %%rdi, 0x220(%[out])\n\t"
            "movq %%r8, 0x228(%[out])\n\t"
            "movq %%r9, 0x230(%[out])\n\t"
            "movq %%r10, 0x238(%[out])\n\t"
            "vzeroupper\n\t"
            :
            : [in] "r"(in), [out] "r"(out)
            : "rax", "rbx", "rcx", "rdx", "rsi", "rdi", "r8", "r9", "r10", "r11", "memory", "xmm0", "xmm1", "xmm2", "xmm3", "xmm4", "xmm5",
            "xmm6", "xmm7", "xmm8", "xmm9", "xmm10", "xmm11", "xmm12", "xmm13", "xmm14", "xmm15");
        static const char* const kGprs[] = { "rax", "rcx", "rdx", "rsi", "rdi", "r8", "r9", "r10" };
        for (size_t i = 0; i < kWords; i++)
        {
            if (i < 64)
                CHECK(out[i] == in[i], "%s miss: ymm%zu's word %zu %016llX, was %016llX", armed ? "an armed page's" : "a quiet page's", i / 4, i % 4,
                    (unsigned long long)out[i], (unsigned long long)in[i]);
            else
                CHECK(out[i] == in[i], "%s miss: %s %016llX, was %016llX", armed ? "an armed page's" : "a quiet page's", kGprs[i - 64],
                    (unsigned long long)out[i], (unsigned long long)in[i]);
        }
        CHECK(guest::StoreMap()[address >> guest::kStorePageShift] == 0, "the page quiet after its miss");
    }
}

// The C runtime's functions the executable exports to the game's code module (module/crt_exports.h): each export is a
// jump to the C runtime's function. lld-link had bound the export sqrt to the C++ library's sqrt(long double), which
// looped without end for a negative input, and the CPU fights froze when their particles took the square root of
// -0.000184 (ANALYSIS.md, Phase 6, The CPU fights' hang). The executable beside the tests must export each from its
// jump, and the jumps must give what the C runtime's functions give, bit for bit, for every kind of input.
static void test_module_crt_exports()
{
    static const char* const kNames[] = { "_setjmp", "longjmp", "memcpy", "memset", "sqrt", "sqrtf", "fma", "exp2f", "log2f" };
    wchar_t self[MAX_PATH];
    const DWORD length = GetModuleFileNameW(nullptr, self, MAX_PATH);
    const std::filesystem::path executable = std::filesystem::path(std::wstring(self, length)).parent_path() / (GAME_EXECUTABLE ".exe");
    if (HMODULE image = LoadLibraryExW(executable.c_str(), nullptr, LOAD_LIBRARY_AS_IMAGE_RESOURCE))
    {
        // Mapped as an image (sections at their addresses), not loaded: the handle's low bits say so.
        const auto* base = reinterpret_cast<const uint8_t*>(uintptr_t(image) & ~uintptr_t(3));
        const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + reinterpret_cast<const IMAGE_DOS_HEADER*>(base)->e_lfanew);
        const IMAGE_DATA_DIRECTORY& directory = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
        CHECK(directory.VirtualAddress != 0, "%ls exports nothing", executable.c_str());
        if (directory.VirtualAddress)
        {
            const auto* exports = reinterpret_cast<const IMAGE_EXPORT_DIRECTORY*>(base + directory.VirtualAddress);
            const auto* names = reinterpret_cast<const DWORD*>(base + exports->AddressOfNames);
            const auto* ordinals = reinterpret_cast<const WORD*>(base + exports->AddressOfNameOrdinals);
            const auto* functions = reinterpret_cast<const DWORD*>(base + exports->AddressOfFunctions);
            for (const char* name : kNames)
            {
                DWORD rva = 0;
                for (DWORD i = 0; i < exports->NumberOfNames && !rva; i++)
                    if (strcmp(reinterpret_cast<const char*>(base + names[i]), name) == 0)
                        rva = functions[ordinals[i]];
                CHECK(rva != 0, "%s not exported", name);
                if (!rva)
                    continue;
                // jmp rel32 to another function (the export of sqrt was xorps, ucomisd, ja, then a jump to its own start).
                const uint8_t* code = base + rva;
                int32_t displacement;
                memcpy(&displacement, code + 1, sizeof(displacement));
                CHECK(code[0] == 0xE9 && displacement != -5, "the export %s isn't a jump to the C runtime's (%02X %02X %02X %02X)", name,
                    code[0], code[1], code[2], code[3]);
            }
        }
        FreeLibrary(image);
    }
    else
        printf("  (no %ls: its exports aren't checked)\n", executable.c_str());

    // The jumps against the C runtime's functions themselves, called through pointers (this executable exports nothing,
    // so they're the C runtime's), on finite, zero, negative, denormal, infinite and NaN inputs.
    double (*volatile crtSqrt)(double) = &::sqrt;
    float (*volatile crtSqrtf)(float) = &::sqrtf;
    double (*volatile crtFma)(double, double, double) = &::fma;
    float (*volatile crtExp2f)(float) = &::exp2f;
    float (*volatile crtLog2f)(float) = &::log2f;
    const uint64_t doubles[] = { 0x4010000000000000, 0x4000000000000000, 0, 0x8000000000000000, 0xBFF0000000000000,
        0xBF281F9A20000000 /* the fight's */, 0xFFF0000000000000, 0x7FF0000000000000, 0x7FF8000000000000, 0xFFF8000000000000,
        0x7FF0000000000001, 0x0000000000000001, 0x800FFFFFFFFFFFFF, 0x7FEFFFFFFFFFFFFF, 0x3FB999999999999A };
    int mismatches = 0;
    for (uint64_t a : doubles)
    {
        const double x = std::bit_cast<double>(a);
        CHECK(std::bit_cast<uint64_t>(ModuleCrt_sqrt(x)) == std::bit_cast<uint64_t>(crtSqrt(x)), "sqrt of %016llX: %016llX, the C runtime's %016llX",
            (unsigned long long)a, (unsigned long long)std::bit_cast<uint64_t>(ModuleCrt_sqrt(x)), (unsigned long long)std::bit_cast<uint64_t>(crtSqrt(x)));
        const float f = float(x);
        CHECK(std::bit_cast<uint32_t>(ModuleCrt_sqrtf(f)) == std::bit_cast<uint32_t>(crtSqrtf(f)), "sqrtf of %08X", std::bit_cast<uint32_t>(f));
        for (uint64_t b : doubles)
            for (uint64_t c : doubles)
            {
                const double y = std::bit_cast<double>(b), z = std::bit_cast<double>(c);
                mismatches += std::bit_cast<uint64_t>(ModuleCrt_fma(x, y, z)) != std::bit_cast<uint64_t>(crtFma(x, y, z));
            }
    }
    CHECK(mismatches == 0, "%d of fma's 3,375 results differ from the C runtime's", mismatches);
    CHECK(std::isnan(ModuleCrt_sqrt(std::bit_cast<double>(0xBF281F9A20000000ull))), "the fight's square root isn't NaN");
    mismatches = 0;
    for (uint32_t i = 0; i < 4096; i++)
    {
        const float f = std::bit_cast<float>(i * 0x00100801u); // every exponent, both signs, NaNs and infinities among them
        mismatches += std::bit_cast<uint32_t>(ModuleCrt_exp2f(f)) != std::bit_cast<uint32_t>(crtExp2f(f));
        mismatches += std::bit_cast<uint32_t>(ModuleCrt_log2f(f)) != std::bit_cast<uint32_t>(crtLog2f(f));
    }
    CHECK(mismatches == 0, "%d of exp2f's and log2f's 8,192 results differ from the C runtime's", mismatches);

    uint8_t source[67], destination[67];
    for (size_t i = 0; i < sizeof(source); i++)
        source[i] = uint8_t(i * 37 + 1);
    CHECK(ModuleCrt_memcpy(destination, source, sizeof(source)) == destination && memcmp(destination, source, sizeof(source)) == 0);
    CHECK(ModuleCrt_memset(destination + 3, 0xA5, 60) == destination + 3);
    CHECK(destination[2] == source[2] && destination[3] == 0xA5 && destination[62] == 0xA5 && destination[63] == source[63]);

    // setjmp and longjmp through the jumps, as clang calls _setjmp (with the frame longjmp unwinds to): the context saved
    // is the caller's, since a jump leaves its return address and stack as they were.
    jmp_buf buffer;
    volatile int jumps = 0;
    const int value = ModuleCrt__setjmp(buffer, __builtin_frame_address(0));
    if (value == 0)
    {
        jumps = jumps + 1;
        ModuleCrt_longjmp(buffer, 7);
    }
    CHECK(value == 7 && jumps == 1, "setjmp returned %d after %d jumps", value, int(jumps));
}

#define RUN(test) (printf("- %s\n", #test), test())

// ---------------------------------------------------------------------------------------------
// Netplay's packet handling (netplay/protocol.h, session_testing.h): the joining machine takes only the host's answer to
// its own hello, the host only a peer whose token came back from its address, every packet after that only from the
// peer and with the token, malformed packets change nothing, and what a peer can make this machine keep is bounded.

namespace
{
    namespace proto = netplay::session::protocol;
    namespace nt = netplay::session::testing;

    proto::Header PacketHeader(proto::Type type, uint64_t token)
    {
        proto::Header header{};
        strncpy(header.game, GAME_PREFIX, sizeof(header.game));
        header.version = proto::kVersion;
        header.type = uint16_t(type);
        header.session = token;
        header.time = 1000;
        return header;
    }

    proto::Identity LocalIdentity()
    {
        proto::Identity identity{};
        nt::LocalIdentityBytes(&identity, sizeof(identity));
        return identity;
    }

    proto::Hello MakeHello(uint64_t nonce, const proto::Identity& identity)
    {
        proto::Hello hello{};
        hello.header = PacketHeader(proto::Type::kHello, 0);
        hello.nonce = nonce;
        hello.identity = identity;
        return hello;
    }

    proto::Welcome MakeWelcome(uint64_t token, uint64_t nonce, const proto::Identity& identity)
    {
        proto::Welcome welcome{};
        welcome.header = PacketHeader(proto::Type::kWelcome, token);
        welcome.nonce = nonce;
        welcome.seed = 7;
        welcome.delay = 3;
        welcome.fightDelay = 2;
        welcome.window = 8;
        welcome.identity = identity;
        return welcome;
    }

    proto::Refuse MakeRefuse(uint64_t nonce, const proto::Identity& identity)
    {
        proto::Refuse refuse{};
        refuse.header = PacketHeader(proto::Type::kRefuse, 0);
        refuse.nonce = nonce;
        refuse.identity = identity;
        return refuse;
    }

    proto::Alive MakeAlive(uint64_t token, uint8_t where = 0)
    {
        proto::Alive alive{};
        alive.header = PacketHeader(proto::Type::kAlive, token);
        alive.key = proto::kNoKey;
        alive.where = where;
        return alive;
    }

    proto::Bye MakeBye(uint64_t token)
    {
        proto::Bye bye{};
        bye.header = PacketHeader(proto::Type::kBye, token);
        return bye;
    }

    // A segment packet for the segment `key`, with `pads` pads from frame `first` and `checksums` checksums from frame
    // `firstChecksum`, and the setup if `setup` isn't null; `claimedPads` lies about the pads' count when given.
    std::vector<uint8_t> MakeSegment(uint64_t token, uint32_t key, uint32_t first, uint32_t pads, uint32_t firstChecksum = 0,
        uint32_t checksums = 0, const proto::Digests* setup = nullptr, int claimedPads = -1)
    {
        proto::SegmentPacket packet{};
        packet.header = PacketHeader(proto::Type::kSegment, token);
        packet.key = key;
        packet.screen = (key & proto::kFightKey) ? 0 : 0x301;
        packet.first = first;
        packet.pads = uint16_t(claimedPads >= 0 ? claimedPads : pads);
        packet.checksums = uint16_t(checksums);
        packet.slack = proto::kNoSlack;
        packet.setup = setup ? proto::kSetupIncluded : 0;
        packet.delay = 3;
        const auto append = [](std::vector<uint8_t>& data, const void* bytes, size_t size) {
            data.insert(data.end(), static_cast<const uint8_t*>(bytes), static_cast<const uint8_t*>(bytes) + size);
        };
        std::vector<uint8_t> data;
        append(data, &packet, sizeof(packet));
        for (uint32_t i = 0; i < pads; i++)
        {
            netplay::session::Pad pad{};
            pad.buttons = uint16_t(0x1000 + i);
            append(data, &pad, sizeof(pad));
        }
        for (uint32_t i = 0; i < checksums; i++)
        {
            const proto::Checksum checksum{ firstChecksum + i, 0xC0FFEE00ull + i };
            append(data, &checksum, sizeof(checksum));
        }
        if (setup)
            append(data, setup, sizeof(*setup));
        return data;
    }

    template <typename T>
    void Feed(const T& packet, nt::Address from)
    {
        nt::Feed(&packet, sizeof(packet), from);
    }

    void Feed(const std::vector<uint8_t>& packet, nt::Address from)
    {
        nt::Feed(packet.data(), packet.size(), from);
    }
}

static void test_netplay_packets()
{
    const nt::Address host{ 0x0A000001, 7000 }, joiner{ 0x0A000002, 50000 }, stranger{ 0x0A000003, 50001 };
    // SipHash-2-4's reference vector (the tokens' hash).
    {
        uint8_t key[16], message[15];
        for (int i = 0; i < 16; i++)
            key[i] = uint8_t(i);
        for (int i = 0; i < 15; i++)
            message[i] = uint8_t(i);
        const uint64_t hash = proto::SipHash24(key, message, sizeof(message));
        CHECK(hash == 0xA129CA6149BE45E5ull, "%016llX", (unsigned long long)hash);
    }
    // The host: a hello from anyone with the same identity is welcomed, but the sender becomes the peer only as the
    // token for its address comes back from it; a spoofed hello costs one welcome and nothing else.
    {
        nt::Reset(nt::Role::kHost);
        const proto::Identity identity = LocalIdentity();
        Feed(MakeHello(1, identity), stranger);
        nt::Snapshot s = nt::Inspect();
        CHECK(s.state == nt::State::kConnecting && s.welcomes == 1 && s.refusals == 0, "state %d, %llu welcomes, %llu refusals", int(s.state),
            (unsigned long long)s.welcomes, (unsigned long long)s.refusals);
        Feed(MakeAlive(nt::HostToken(stranger)), joiner); // the stranger's token from another address: nothing
        Feed(MakeAlive(nt::HostToken(joiner) ^ 2), joiner); // a wrong token: nothing
        CHECK(nt::Inspect().state == nt::State::kConnecting, "connected on a wrong token");
        Feed(MakeHello(2, identity), joiner);
        Feed(MakeAlive(nt::HostToken(joiner), 2), joiner); // the joining machine's first packet with its token
        s = nt::Inspect();
        CHECK(s.state == nt::State::kConnected && s.peer == joiner && s.token == nt::HostToken(joiner) && s.welcomes == 2,
            "state %d, peer %08X:%u, %llu welcomes", int(s.state), s.peer.ip, s.peer.port, (unsigned long long)s.welcomes);
        CHECK(s.peerWhereKnown && s.peerWhere == 2, "the alive that connected wasn't taken");
        // Connected: a stranger's packets are dropped, with the right token too; the peer's need the token; the peer's
        // hello gets the welcome again; impossible values are dropped.
        Feed(MakeAlive(s.token, 3), stranger);
        Feed(MakeBye(s.token), stranger);
        Feed(MakeAlive(s.token ^ 1, 3), joiner);
        Feed(MakeAlive(s.token, 7), joiner);
        CHECK(nt::Inspect().state == nt::State::kConnected && nt::Inspect().peerWhere == 2, "state %d, where %u", int(nt::Inspect().state),
            nt::Inspect().peerWhere);
        Feed(MakeAlive(s.token, 3), joiner);
        CHECK(nt::Inspect().peerWhere == 3, "the peer's alive wasn't taken");
        Feed(MakeHello(2, identity), joiner);
        CHECK(nt::Inspect().welcomes == 3, "%llu welcomes", (unsigned long long)nt::Inspect().welcomes);
        Feed(MakeBye(s.token), joiner);
        CHECK(nt::Inspect().state == nt::State::kEnded, "the peer's bye didn't end the session");
    }
    // The host refuses another identity, and answers at most 32 hellos a second, whatever comes.
    {
        nt::Reset(nt::Role::kHost);
        proto::Identity other = LocalIdentity();
        other.build ^= 1;
        Feed(MakeHello(1, other), stranger);
        CHECK(nt::Inspect().refusals == 1 && nt::Inspect().state == nt::State::kConnecting, "%llu refusals", (unsigned long long)nt::Inspect().refusals);
        for (int i = 0; i < 100; i++)
            Feed(MakeHello(1, LocalIdentity()), stranger);
        CHECK(nt::Inspect().welcomes + nt::Inspect().refusals <= 32, "%llu answers", (unsigned long long)(nt::Inspect().welcomes + nt::Inspect().refusals));
    }
    // The joining machine takes only the host's answer to its own hello: not a stranger's, not another nonce's, not a
    // token of 0; and the host's refusal ends the session only with the nonce.
    {
        nt::Reset(nt::Role::kJoining, host);
        const uint64_t nonce = nt::Inspect().nonce;
        const proto::Identity identity = LocalIdentity();
        CHECK(nonce != 0, "no nonce");
        Feed(MakeWelcome(0xABCDEF, nonce, identity), stranger);
        Feed(MakeWelcome(0xABCDEF, nonce ^ 1, identity), host);
        Feed(MakeWelcome(0, nonce, identity), host);
        Feed(MakeRefuse(nonce, identity), stranger);
        Feed(MakeRefuse(nonce ^ 1, identity), host);
        Feed(MakeAlive(0xABCDEF), host);
        CHECK(nt::Inspect().state == nt::State::kConnecting && nt::Inspect().token == 0, "state %d, token %llx", int(nt::Inspect().state),
            (unsigned long long)nt::Inspect().token);
        Feed(MakeWelcome(0xABCDEF, nonce, identity), host);
        const nt::Snapshot after = nt::Inspect();
        CHECK(after.state == nt::State::kConnected && after.token == 0xABCDEF && after.seed == 7 && after.peer == host, "state %d, token %llx, seed %u",
            int(after.state), (unsigned long long)after.token, after.seed);
        nt::Reset(nt::Role::kJoining, host);
        proto::Identity other = LocalIdentity();
        other.disc ^= 1;
        Feed(MakeWelcome(0xABCDEF, nt::Inspect().nonce, other), host);
        CHECK(nt::Inspect().state == nt::State::kEnded, "another identity's welcome was taken");
        nt::Reset(nt::Role::kJoining, host);
        Feed(MakeRefuse(nt::Inspect().nonce, identity), host);
        CHECK(nt::Inspect().state == nt::State::kEnded, "the host's refusal didn't end the session");
    }
    // What the peer can make this machine keep: inputs and checksums within kFramesAhead of its frame of the segment,
    // segments within kEarlyKept ahead with the same bound from their start; packets past that are dropped.
    {
        nt::Reset(nt::Role::kHost);
        const uint64_t token = nt::HostToken(joiner);
        nt::Connect(joiner, token);
        nt::StartSegment(false, 3, 10); // a menu screen at its frame 10: frames up to 138 may come
        Feed(MakeSegment(token, 0, 3, 8, 3, 8), joiner);
        nt::Snapshot s = nt::Inspect();
        CHECK(s.remoteInputs == 8 && s.remoteChecksums == 8, "%zu inputs, %zu checksums", s.remoteInputs, s.remoteChecksums);
        Feed(MakeSegment(token, 0, 134, 8), joiner); // past the bound: dropped whole
        Feed(MakeSegment(token, 0, 130, 8), joiner); // at the bound: taken
        Feed(MakeSegment(token, 0, 3, 0, 500, 4), joiner); // checksums past the bound: skipped
        s = nt::Inspect();
        CHECK(s.remoteInputs == 16 && s.remoteChecksums == 8, "%zu inputs, %zu checksums", s.remoteInputs, s.remoteChecksums);
        for (uint32_t first = 0; first < 2000; first++)
            Feed(MakeSegment(token, 0, first, proto::kMaxPads, first, proto::kChecksumsSent), joiner);
        s = nt::Inspect();
        CHECK(s.remoteInputs <= 138 && s.remoteChecksums <= 138, "%zu inputs, %zu checksums after a flood", s.remoteInputs, s.remoteChecksums);
        CHECK(s.state == nt::State::kConnected, "the flood ended the session");
        // Segments ahead: within kEarlyKept of the one started here (its ordinal is 0), from their frame 0, bounded alike;
        // a key of no segment dropped.
        Feed(MakeSegment(token, 1, 3, 8), joiner);
        Feed(MakeSegment(token, 1, 200, 8), joiner);
        Feed(MakeSegment(token, proto::kEarlyKept + 1, 3, 8), joiner);
        Feed(MakeSegment(token, proto::kNoKey, 3, 8), joiner);
        Feed(MakeSegment(token, 0x7FFFFFFF, 3, 8), joiner);
        s = nt::Inspect();
        CHECK(s.earlySegments == 1 && s.earlyInputs == 8, "%zu early segments, %zu inputs", s.earlySegments, s.earlyInputs);
        for (uint32_t ordinal = 2; ordinal < 200; ordinal++)
            Feed(MakeSegment(token, ordinal | (ordinal & 1 ? proto::kFightKey : 0), 0, 4), joiner);
        s = nt::Inspect();
        CHECK(s.earlySegments == proto::kEarlyKept && s.earlyInputs == 4 * (proto::kEarlyKept - 1) + 8, "%zu early segments, %zu inputs",
            s.earlySegments, s.earlyInputs);
        // Frames run forget what's behind: the other's inputs before those it has in a row but the last 64, and the
        // checksums more than 256 frames back.
        for (int i = 0; i < 400; i++)
            nt::AdvanceFrame();
        s = nt::Inspect();
        CHECK(s.remoteInputs <= 64 && s.remoteChecksums == 0, "%zu inputs, %zu checksums after 400 frames", s.remoteInputs, s.remoteChecksums);
        // A fight's setup: taken when its digests are within bounds, dropped otherwise.
        nt::StartSegment(true, 3, 2);
        const uint32_t fight = proto::kFightKey | 1;
        proto::Digests digests{};
        digests.count = 3;
        digests.parts[0].length = 1;
        digests.parts[1].length = proto::kHashed;
        digests.parts[2].length = 200; // not a length a part can have
        Feed(MakeSegment(token, fight, 3, 2, 0, 0, &digests), joiner);
        CHECK(nt::Inspect().remoteSetups == 0, "digests with an impossible length were taken");
        digests.parts[2].length = 24;
        Feed(MakeSegment(token, fight, 3, 2, 0, 0, &digests), joiner);
        CHECK(nt::Inspect().remoteSetups == 1, "the setup wasn't taken");
        digests.count = 13;
        Feed(MakeSegment(token, fight | 2, 3, 2, 0, 0, &digests), joiner);
        CHECK(nt::Inspect().remoteSetups == 1, "digests with too many parts were taken");
    }
    // What the other machine says it has of this one's inputs counts only as far as this one has made them: a machine
    // that ended the segment first says it needs nothing more (kNothingNeeded), and this one must still keep the inputs
    // of the frames it hasn't run; a machine that never says what it has can't make this one keep a whole segment's.
    {
        nt::Reset(nt::Role::kHost);
        const uint64_t token = nt::HostToken(joiner);
        nt::Connect(joiner, token);
        nt::StartSegment(false, 3, 0);
        for (int i = 0; i < 100; i++)
            nt::AdvanceFrame();
        std::vector<uint8_t> packet = MakeSegment(token, 0, 3, 0);
        proto::SegmentPacket fixed;
        memcpy(&fixed, packet.data(), sizeof(fixed));
        fixed.received = proto::kNothingNeeded;
        memcpy(packet.data(), &fixed, sizeof(fixed));
        Feed(packet, joiner);
        nt::AdvanceFrame();
        nt::Snapshot s = nt::Inspect();
        CHECK(s.peerReceived == 104 && s.localFirst <= s.frame && s.localLast == s.frame + 3, "the other has %u, frame %u, inputs %u-%u",
            s.peerReceived, s.frame, s.localFirst, s.localLast);
        fixed.received = 0x00FFFFFF; // a frame far ahead, no machine's
        memcpy(packet.data(), &fixed, sizeof(fixed));
        Feed(packet, joiner);
        nt::AdvanceFrame();
        s = nt::Inspect();
        CHECK(s.peerReceived == 105 && s.localFirst <= s.frame && s.localLast == s.frame + 3, "the other has %u, frame %u, inputs %u-%u",
            s.peerReceived, s.frame, s.localFirst, s.localLast);
        // Never acknowledged: this machine's inputs more than 1024 frames back go anyway.
        nt::Reset(nt::Role::kHost);
        nt::Connect(joiner, token);
        nt::StartSegment(true, 2, 0);
        for (int i = 0; i < 3000; i++)
            nt::AdvanceFrame();
        s = nt::Inspect();
        CHECK(s.localInputs <= 1024 + 3 && s.localLast == s.frame + 2, "%zu inputs kept, %u-%u at frame %u", s.localInputs, s.localFirst,
            s.localLast, s.frame);
    }
    // Malformed packets change nothing: every packet type cut short at every length, counts that outrun the datagram,
    // the wrong game or version, and garbage.
    {
        nt::Reset(nt::Role::kHost);
        const uint64_t token = nt::HostToken(joiner);
        nt::Connect(joiner, token);
        nt::StartSegment(false, 3, 10);
        const proto::Identity identity = LocalIdentity();
        proto::Digests digests{};
        digests.count = 2;
        digests.parts[0].length = 4;
        digests.parts[1].length = proto::kHashed;
        std::vector<std::vector<uint8_t>> packets;
        const auto add = [&](const auto& packet) {
            packets.emplace_back(reinterpret_cast<const uint8_t*>(&packet), reinterpret_cast<const uint8_t*>(&packet) + sizeof(packet));
        };
        add(MakeHello(1, identity));
        add(MakeWelcome(token, 1, identity));
        add(MakeRefuse(1, identity));
        add(MakeAlive(token, 2));
        add(MakeBye(token));
        packets.push_back(MakeSegment(token, 0, 3, 8, 3, 8, &digests));
        const nt::Snapshot before = nt::Inspect();
        for (const std::vector<uint8_t>& packet : packets)
        {
            for (size_t length = 0; length < packet.size(); length++)
                nt::Feed(packet.data(), length, joiner);
        }
        nt::Snapshot s = nt::Inspect();
        CHECK(s.state == nt::State::kConnected && s.remoteInputs == before.remoteInputs && s.remoteChecksums == before.remoteChecksums &&
                s.remoteSetups == 0 && !s.peerWhereKnown && s.welcomes == before.welcomes,
            "state %d, %zu inputs, %zu checksums, %zu setups, where known %d", int(s.state), s.remoteInputs, s.remoteChecksums, s.remoteSetups,
            s.peerWhereKnown);
        Feed(MakeSegment(token, 0, 3, 1, 0, 0, nullptr, 64), joiner); // 64 pads claimed, 1 held
        Feed(MakeSegment(token, 0, 3, 1, 0, 0, nullptr, 65), joiner); // more than a packet may carry
        CHECK(nt::Inspect().remoteInputs == before.remoteInputs, "%zu inputs from packets whose counts outrun them", nt::Inspect().remoteInputs);
        std::vector<uint8_t> wrong = MakeSegment(token, 0, 3, 8);
        wrong[0] ^= 1; // another game
        Feed(wrong, joiner);
        wrong = MakeSegment(token, 0, 3, 8);
        wrong[8] ^= 1; // another version
        Feed(wrong, joiner);
        CHECK(nt::Inspect().remoteInputs == before.remoteInputs, "%zu inputs from another game's or version's packets", nt::Inspect().remoteInputs);
        std::vector<uint8_t> garbage(proto::kReceiveBuffer);
        uint32_t x = 12345;
        for (int i = 0; i < 2000; i++)
        {
            for (uint8_t& byte : garbage)
            {
                x = x * 1664525u + 1013904223u;
                byte = uint8_t(x >> 24);
            }
            memcpy(garbage.data(), &packets[i % packets.size()][0], 12); // the game and version right, the rest garbage
            nt::Feed(garbage.data(), 12 + (x % (garbage.size() - 12)), joiner);
        }
        CHECK(nt::Inspect().state == nt::State::kConnected, "garbage ended the session");
    }
}

int main(int argc, char** argv)
{
    setvbuf(stdout, nullptr, _IONBF, 0);

    if (argc == 6 && strcmp(argv[1], "--swimsuit") == 0)
        return SwimsuitTool(argv[2], argv[3], argv[4], argv[5]);
    if (argc >= 2 && strcmp(argv[1], "--convert") == 0)
    {
        const std::string entry = TakeEntry(argc, argv);
        if (argc >= 8 && (argc <= 13 || argc == 15))
            return ConvertTool(argc, argv, entry);
    }

    // An indirect call to the address given, which ends the process (test_bad_indirect_calls).
    if (argc == 3 && strcmp(argv[1], "--indirect-call") == 0)
    {
        if (!guest::Initialize())
            return 2;
        PPCContext ctx{};
        uint8_t* base = guest::g_base;
        const uint32_t target = uint32_t(strtoul(argv[2], nullptr, 16));
        PPC_CALL_INDIRECT_FUNC(target);
        return 0;
    }

    RUN(test_heap_alloc_alignment_and_order);
    RUN(test_heap_range_and_exhaustion);
    RUN(test_heap_fixed_commit_release);
    RUN(test_heap_decommit_and_protect);
    RUN(test_heap_top_of_address_space);
    RUN(test_settings_file);
    RUN(test_settings_text);
    RUN(test_keyboard);
    RUN(test_disc_image);
    RUN(test_version_patch);
    RUN(test_swimsuit_repack);
    RUN(test_swimsuit_thumbnails);
    RUN(test_highlight_variant);
    RUN(test_swimsuit_breasts);
    RUN(test_swimsuit_cover);
    RUN(test_swimsuit_rings);
    RUN(test_swimsuit_maps_back);
    RUN(test_disc_check_progress);
    RUN(test_spa);
    RUN(test_achievement_file);

    if (!guest::Initialize())
    {
        printf("can't reserve guest memory\n");
        return 1;
    }
    RUN(test_nt_allocate_and_free);
    RUN(test_nt_allocate_large_pages_and_fixed);
    RUN(test_physical_memory);
    RUN(test_xam_alloc);
    RUN(test_strings);
    RUN(test_wide_printf);
    RUN(test_time);
    RUN(test_memory_ulong);
    RUN(test_module);
    RUN(test_achievements);
    RUN(test_events);
    RUN(test_threads);
    RUN(test_critical_section_contention);
    RUN(test_pulse_and_spinlock);
    RUN(test_suspension);
    RUN(test_function_lookup);
    RUN(test_bad_indirect_calls);
    RUN(test_semaphores);
    RUN(test_hard_disk_partition);
    RUN(test_crypto);
    RUN(test_app_enumerator);
    RUN(test_system_ui);
    RUN(test_profile_settings);
    RUN(test_timers);
    RUN(test_live_offline);
    RUN(test_raise_exception);
    RUN(test_music_player);
    RUN(test_xma_registers);
    RUN(test_system_modules);
    RUN(test_shader_binaries);
    RUN(test_sharp2d_derive);
    RUN(test_xma_decoding);
    RUN(test_journal_divergence);
    RUN(test_store_miss_preserves_registers);
    RUN(test_module_crt_exports);
    RUN(test_netplay_delays);
    RUN(test_netplay_packets);

    printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures != 0;
}
