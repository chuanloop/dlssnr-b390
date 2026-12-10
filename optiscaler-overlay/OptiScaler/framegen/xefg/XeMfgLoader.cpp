#include "pch.h"

#include "XeMfgLoader.h"
#include "XeFGPacing.h"

#include <Config.h>
#include <Logger.h>
#include <State.h>
#include <Util.h>
#include <scanner/scanner.h>

#include <algorithm>
#include <mutex>
#include <vector>

#include <immintrin.h>

namespace
{
constexpr uint32_t kDefaultMaxFrames = 3;
constexpr uint32_t kMaxSupportedFrames = 5;

// Signature patterns for version-independent scanning (libxess_fg v1.3.1.78 + Intel driver igxess_fg v1.3.3.93)
constexpr std::string_view kPatternU1 = "0F 85 CC 00 00 00 83 FB 01 0F 86 C3 00 00 00";
constexpr std::string_view kPatternU2 = "74 09 80 79 64 00 74 03 B0 01 C3 32 C0 C3";
constexpr std::string_view kPatternU2_Ig = "74 0C 80 B9 84 00 00 00 00 74 03 B0 01 C3 32 C0 C3";
constexpr std::string_view kPatternU3 = "BB 03 00 00 00 E8 ? ? ? ? 84 C0 74 0D 48 8B";
constexpr std::string_view kPatternU4 = "C7 87 6C 01 00 00 01 00 00 00 C6 87 68 01 00 00";
constexpr std::string_view kPatternU4_Ig = "C7 87 8C 01 00 00 01 00 00 00 C6 87 88 01 00 00";
constexpr std::string_view kPatternU5 = "B8 01 00 00 00 89 47 20 33 C0 48 8B 9C 24";
constexpr std::string_view kPatternU6 = "83 FE 01 74 66 E8 ? ? ? ? 48 8B C8 E8";
constexpr std::string_view kPatternU7 = "74 67 E8 ? ? ? ? 48 8B C8 E8 ? ? ? ? 84 C0";
constexpr std::string_view kPatternU8 = "74 07 E8 ? ? ? ? EB 0C E8 ? ? ? ? EB 05";

// Known RVAs in libxess_fg.dll v1.3.1.78 (pattern scan handles igxess_fg.dll v1.3.3.93 automatically)
constexpr uintptr_t kRvaU1 = 0x20da4f;
constexpr uintptr_t kRvaU2 = 0x1a5de4;
constexpr uintptr_t kRvaU2_Ig = 0x153634;
constexpr uintptr_t kRvaU3 = 0x1a517d;
constexpr uintptr_t kRvaU4 = 0x1a45c2;
constexpr uintptr_t kRvaU4_Ig = 0x152272;
constexpr uintptr_t kRvaU5 = 0x20973b;
constexpr uintptr_t kRvaU6 = 0x1ffb44;
constexpr uintptr_t kRvaU7 = 0x1ffa54;
constexpr uintptr_t kRvaU8 = 0x20972b;

struct PatchRecord
{
    const char* name = nullptr;
    uint8_t* address = nullptr;
    std::vector<uint8_t> original;
    std::vector<uint8_t> replacement;
    DWORD originalProtection = 0;
    bool applied = false;
};

std::recursive_mutex g_mutex;
XeMfgLoader::Status g_status {};
bool g_applied = false;
std::vector<PatchRecord> g_appliedRecords {};

bool VerifyBytes(const uint8_t* address, const std::vector<uint8_t>& expected)
{
    if (!address)
        return false;
    return memcmp(address, expected.data(), expected.size()) == 0;
}

uint8_t* ResolvePatchSite(uint8_t* base, size_t imageSize, uintptr_t rva, std::string_view pattern,
                          const std::vector<uint8_t>& expectedBytes)
{
    if (!base || imageSize == 0)
        return nullptr;

    // Fast-path: Check known RVA first
    if (rva + expectedBytes.size() <= imageSize)
    {
        uint8_t* candidate = base + rva;
        if (VerifyBytes(candidate, expectedBytes))
            return candidate;
    }

    // Fallback: Pattern scanner across module
    HMODULE hModule = reinterpret_cast<HMODULE>(base);
    uintptr_t scanAddr = scanner::GetAddress(hModule, pattern);
    if (scanAddr != 0 && scanAddr >= reinterpret_cast<uintptr_t>(base) &&
        scanAddr + expectedBytes.size() <= reinterpret_cast<uintptr_t>(base) + imageSize)
    {
        uint8_t* candidate = reinterpret_cast<uint8_t*>(scanAddr);
        if (VerifyBytes(candidate, expectedBytes))
            return candidate;
    }

    return nullptr;
}

bool TransactionalWrite(std::vector<PatchRecord>& records, XeMfgLoader::Status& status)
{
    for (auto& rec : records)
    {
        DWORD oldProtect = 0;
        if (!VirtualProtect(rec.address, rec.replacement.size(), PAGE_EXECUTE_READWRITE, &oldProtect))
        {
            LOG_ERROR("XeMFG unlock: VirtualProtect PAGE_EXECUTE_READWRITE failed for {} at {:p}", rec.name,
                      (void*) rec.address);
            status.PatchFailed = true;
            return false;
        }

        rec.originalProtection = oldProtect;
        memcpy(rec.address, rec.replacement.data(), rec.replacement.size());
        rec.applied = true;

        DWORD restoredProtect = 0;
        if (!VirtualProtect(rec.address, rec.replacement.size(), oldProtect, &restoredProtect))
        {
            LOG_WARN("XeMFG unlock: failed to restore memory protection for {} at {:p}", rec.name, (void*) rec.address);
        }

        FlushInstructionCache(GetCurrentProcess(), rec.address, rec.replacement.size());
        status.PatchesApplied++;
        LOG_INFO("XeMFG unlock: patch {} applied successfully at {:p}", rec.name, (void*) rec.address);
    }

    return true;
}

void TransactionalRollback(std::vector<PatchRecord>& records, XeMfgLoader::Status& status)
{
    for (auto& rec : records)
    {
        if (!rec.applied)
            continue;

        DWORD oldProtect = 0;
        if (!VirtualProtect(rec.address, rec.original.size(), PAGE_EXECUTE_READWRITE, &oldProtect))
        {
            LOG_ERROR("XeMFG unlock: rollback VirtualProtect failed for {} at {:p}", rec.name, (void*) rec.address);
            status.RollbackFailed = true;
            continue;
        }

        memcpy(rec.address, rec.original.data(), rec.original.size());
        rec.applied = false;

        DWORD restoredProtect = 0;
        VirtualProtect(rec.address, rec.original.size(), rec.originalProtection ? rec.originalProtection : oldProtect,
                       &restoredProtect);
        FlushInstructionCache(GetCurrentProcess(), rec.address, rec.original.size());
        LOG_INFO("XeMFG unlock: patch {} rolled back at {:p}", rec.name, (void*) rec.address);
    }
    status.PacingDetours = 0;
    status.PacingInstalled = false;
    status.VerifiedPacing = false;
}
} // namespace

namespace XeMfgLoader
{
Status LastStatus()
{
    std::scoped_lock lock(g_mutex);
    return g_status;
}

bool EnabledForSession()
{
    auto config = Config::Instance();
    if (!config)
        return false;
    return config->XeMfgUnlock.value_or_default() && !config->ExternalFrameGeneration.value_or_default();
}

bool IsSourceOptiScaler()
{
    auto config = Config::Instance();
    if (!config)
        return false;
    return config->XeMfgSourceValue() == XeMfgSource::OptiScaler;
}

bool Pending()
{
    std::scoped_lock lock(g_mutex);
    return AnyEnabledForSession() && !g_status.Patched && !g_status.PatchFailed;
}

unsigned int UnlockedMax()
{
    std::scoped_lock lock(g_mutex);
    if (!g_status.Patched)
        return 1;
    return std::clamp(g_status.ConfiguredCeiling, 1u, kMaxSupportedFrames);
}

unsigned int EffectiveMax(unsigned int nativeMaximum)
{
    std::scoped_lock lock(g_mutex);
    if (g_status.PatchFailed || g_status.RollbackFailed)
        return 1;

    if (!g_status.Patched)
        return nativeMaximum;

    return std::max(nativeMaximum, UnlockedMax());
}

Failure LastFailure()
{
    std::scoped_lock lock(g_mutex);
    if (g_status.RollbackFailed)
        return Failure::RollbackFailed;
    if (g_status.PatchFailed)
        return Failure::PatchFailed;
    return Failure::None;
}

bool ApplyToMemory(uint8_t* baseAddress, size_t imageSize, unsigned int maxFrames, bool enablePacing, Status& outStatus)
{
    outStatus = {};
    outStatus.ModuleFound = (baseAddress != nullptr && imageSize > 0);
    outStatus.ConfiguredCeiling = std::clamp(maxFrames, 1u, kMaxSupportedFrames);

    if (!outStatus.ModuleFound)
        return false;

    // Define the 5 patch targets
    std::vector<PatchRecord> patches;

    // U1: Frame count fallback bypass (6 bytes)
    const std::vector<uint8_t> u1Expected = { 0x0f, 0x85, 0xcc, 0x00, 0x00, 0x00 };
    const std::vector<uint8_t> u1Replace = { 0xe9, 0xcd, 0x00, 0x00, 0x00, 0x90 };
    uint8_t* u1Addr = ResolvePatchSite(baseAddress, imageSize, kRvaU1, kPatternU1, u1Expected);
    if (!u1Addr)
    {
        LOG_WARN("XeMFG unlock: U1/frame-count-fallback site not matched");
        return false;
    }
    patches.push_back({ "U1/frame-count-fallback", u1Addr, u1Expected, u1Replace });

    // U2: Prevent neural model downgrade (2 bytes; supports v1.3.1.78 and Intel driver igxess_fg v1.3.3.93)
    const std::vector<uint8_t> u2Expected = { 0x74, 0x09 };
    const std::vector<uint8_t> u2Replace = { 0xeb, 0x06 };
    uint8_t* u2Addr = ResolvePatchSite(baseAddress, imageSize, kRvaU2, kPatternU2, u2Expected);
    if (u2Addr)
    {
        patches.push_back({ "U2/model-downgrade", u2Addr, u2Expected, u2Replace });
    }
    else
    {
        const std::vector<uint8_t> u2IgExpected = { 0x74, 0x0c };
        const std::vector<uint8_t> u2IgReplace = { 0xeb, 0x09 };
        u2Addr = ResolvePatchSite(baseAddress, imageSize, kRvaU2_Ig, kPatternU2_Ig, u2IgExpected);
        if (!u2Addr)
        {
            LOG_WARN("XeMFG unlock: U2/model-downgrade site not matched");
            return false;
        }
        patches.push_back({ "U2/model-downgrade", u2Addr, u2IgExpected, u2IgReplace });
    }

    // U3: Default ceiling rewrite (5 bytes)
    const uint8_t frameByte = static_cast<uint8_t>(outStatus.ConfiguredCeiling);
    const std::vector<uint8_t> u3Expected = { 0xbb, 0x03, 0x00, 0x00, 0x00 };
    const std::vector<uint8_t> u3Replace = { 0xbb, frameByte, 0x00, 0x00, 0x00 };
    uint8_t* u3Addr = ResolvePatchSite(baseAddress, imageSize, kRvaU3, kPatternU3, u3Expected);
    if (!u3Addr)
    {
        LOG_WARN("XeMFG unlock: U3/default-ceiling site not matched");
        return false;
    }
    patches.push_back({ "U3/default-ceiling", u3Addr, u3Expected, u3Replace });

    // U4: Context override clamp rewrite (10 bytes; supports 0x16c in v1.3.1.78 and 0x18c in igxess_fg v1.3.3.93)
    const std::vector<uint8_t> u4Expected = { 0xc7, 0x87, 0x6c, 0x01, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00 };
    const std::vector<uint8_t> u4Replace = { 0xc7, 0x87, 0x6c, 0x01, 0x00, 0x00, frameByte, 0x00, 0x00, 0x00 };
    uint8_t* u4Addr = ResolvePatchSite(baseAddress, imageSize, kRvaU4, kPatternU4, u4Expected);
    if (u4Addr)
    {
        patches.push_back({ "U4/override-clamp", u4Addr, u4Expected, u4Replace });
    }
    else
    {
        const std::vector<uint8_t> u4IgExpected = { 0xc7, 0x87, 0x8c, 0x01, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00 };
        const std::vector<uint8_t> u4IgReplace = { 0xc7, 0x87, 0x8c, 0x01, 0x00, 0x00, frameByte, 0x00, 0x00, 0x00 };
        u4Addr = ResolvePatchSite(baseAddress, imageSize, kRvaU4_Ig, kPatternU4_Ig, u4IgExpected);
        if (!u4Addr)
        {
            LOG_WARN("XeMFG unlock: U4/override-clamp site not matched");
            return false;
        }
        patches.push_back({ "U4/override-clamp", u4Addr, u4IgExpected, u4IgReplace });
    }

    // U5: Reported maximum rewrite (5 bytes)
    const std::vector<uint8_t> u5Expected = { 0xb8, 0x01, 0x00, 0x00, 0x00 };
    const std::vector<uint8_t> u5Replace = { 0xb8, frameByte, 0x00, 0x00, 0x00 };
    uint8_t* u5Addr = ResolvePatchSite(baseAddress, imageSize, kRvaU5, kPatternU5, u5Expected);
    if (!u5Addr)
    {
        LOG_WARN("XeMFG unlock: U5/reported-maximum site not matched");
        return false;
    }
    patches.push_back({ "U5/reported-maximum", u5Addr, u5Expected, u5Replace });

    // U6: Non-Intel / DXGI-spoofed init maxInterpolatedFrames validation (5 bytes: cmp esi,1; je -> cmp esi,N; jbe)
    const std::vector<uint8_t> u6Expected = { 0x83, 0xfe, 0x01, 0x74, 0x66 };
    const std::vector<uint8_t> u6Replace = { 0x83, 0xfe, frameByte, 0x76, 0x66 };
    uint8_t* u6Addr = ResolvePatchSite(baseAddress, imageSize, kRvaU6, kPatternU6, u6Expected);
    if (!u6Addr)
    {
        LOG_WARN("XeMFG unlock: U6/init-param-validation site not matched");
        return false;
    }
    patches.push_back({ "U6/init-param-validation", u6Addr, u6Expected, u6Replace });

    // U7: Intel Arc driver init ceiling bypass (2 bytes: jz +0x67 (driver max=3) -> jz +0x54 (call U3=frameByte))
    const std::vector<uint8_t> u7Expected = { 0x74, 0x67 };
    const std::vector<uint8_t> u7Replace = { 0x74, 0x54 };
    uint8_t* u7Addr = ResolvePatchSite(baseAddress, imageSize, kRvaU7, kPatternU7, u7Expected);
    if (!u7Addr)
    {
        LOG_WARN("XeMFG unlock: U7/intel-init-ceiling site not matched");
        return false;
    }
    patches.push_back({ "U7/intel-init-ceiling", u7Addr, u7Expected, u7Replace });

    // U8: Intel Arc driver GetProperties reported max bypass (2 bytes: jz +0x07 -> jmp +0x07 to call U3=frameByte)
    const std::vector<uint8_t> u8Expected = { 0x74, 0x07 };
    const std::vector<uint8_t> u8Replace = { 0xeb, 0x07 };
    uint8_t* u8Addr = ResolvePatchSite(baseAddress, imageSize, kRvaU8, kPatternU8, u8Expected);
    if (!u8Addr)
    {
        LOG_WARN("XeMFG unlock: U8/intel-reported-max site not matched");
        return false;
    }
    patches.push_back({ "U8/intel-reported-max", u8Addr, u8Expected, u8Replace });

    // Apply all patches atomically
    if (!TransactionalWrite(patches, outStatus))
    {
        LOG_ERROR("XeMFG unlock: transactional write failed, initiating complete rollback");
        outStatus.ErrorMessage = "Memory protection or write failed";
        TransactionalRollback(patches, outStatus);
        if (outStatus.RollbackFailed)
            outStatus.ErrorMessage = "Rollback failed";
        return false;
    }

    outStatus.Patched = (outStatus.PatchesApplied == 8);
    if (outStatus.Patched)
        g_appliedRecords.insert(g_appliedRecords.end(), patches.begin(), patches.end());

    if (outStatus.Patched && enablePacing)
    {
        if (XeFGPacing::Install(baseAddress))
        {
            outStatus.PacingDetours = XeFGPacing::InstalledDetourCount();
            outStatus.PacingInstalled = true;
            outStatus.VerifiedPacing = true;
            LOG_INFO("XeMFG unlock: native presentation pacing detours installed ({} thunks hooked)",
                     outStatus.PacingDetours);
        }
        else
        {
            // Expected on Intel driver igxess_fg.dll (uses native hardware flip queue pacing)
            LOG_INFO("XeMFG unlock: provider uses native pacing (extra thunks skipped)");
        }
    }

    return outStatus.Patched;
}

void RollbackMemory(uint8_t* baseAddress, Status& outStatus)
{
    if (g_appliedRecords.empty())
        return;

    TransactionalRollback(g_appliedRecords, outStatus);
    outStatus.Patched = false;
    outStatus.Applied = false;
    outStatus.PatchesApplied = 0;
    g_appliedRecords.clear();
}

void SetMaxGeneratedFrames(unsigned int maxFrames)
{
    std::scoped_lock lock(g_mutex);
    uint32_t clamped = std::clamp(maxFrames, 1u, kMaxSupportedFrames);
    g_status.ConfiguredCeiling = clamped;
    // Note: Do NOT VirtualProtect live executing .text pages mid-game from the ImGui render thread;
    // the new ceiling takes effect safely on next swapchain/game initialization.
}

struct PatchedModuleEntry
{
    HMODULE module = nullptr;
    uint8_t* u1Addr = nullptr;
};
static std::vector<PatchedModuleEntry> g_patchedModules {};

static bool ReadByteSafe(const uint8_t* ptr, uint8_t& out)
{
    __try
    {
        out = ptr[0];
        return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return false;
    }
}

static bool IsModuleStillPatched(HMODULE module)
{
    for (const auto& e : g_patchedModules)
    {
        if (e.module == module && e.u1Addr != nullptr)
        {
            uint8_t b = 0;
            // Verify live code byte at U1 (0xE9 = patched JMP; 0x0F = fresh unloaded/reloaded DLL at same ASLR base!)
            return ReadByteSafe(e.u1Addr, b) && b == 0xe9;
        }
    }
    return false;
}

static void RemoveStaleModuleRecords(HMODULE module, uint8_t* base, size_t imageSize)
{
    g_patchedModules.erase(
        std::remove_if(g_patchedModules.begin(), g_patchedModules.end(),
                       [module](const PatchedModuleEntry& e) { return e.module == module; }),
        g_patchedModules.end());

    g_appliedRecords.erase(
        std::remove_if(g_appliedRecords.begin(), g_appliedRecords.end(),
                       [base, imageSize](const PatchRecord& r) {
                           return r.address >= base && r.address < base + imageSize;
                       }),
        g_appliedRecords.end());
}

static void TryApplyOneModule(HMODULE module)
{
    if (!module)
        return;

    if (IsModuleStillPatched(module))
        return;

    auto dosHeader = reinterpret_cast<const IMAGE_DOS_HEADER*>(module);
    if (dosHeader->e_magic != IMAGE_DOS_SIGNATURE)
        return;

    auto ntHeaders =
        reinterpret_cast<const IMAGE_NT_HEADERS*>(reinterpret_cast<const uint8_t*>(module) + dosHeader->e_lfanew);
    if (ntHeaders->Signature != IMAGE_NT_SIGNATURE)
        return;

    size_t imageSize = ntHeaders->OptionalHeader.SizeOfImage;
    uint8_t* baseAddress = reinterpret_cast<uint8_t*>(module);

    // Clear any stale entries if Windows unloaded and reloaded this DLL at the same ASLR address
    RemoveStaleModuleRecords(module, baseAddress, imageSize);

    std::string verStr;
    std::string fileNameStr;
    std::wstring modulePath;
    modulePath.resize(MAX_PATH);
    DWORD pathLen = GetModuleFileNameW(module, modulePath.data(), MAX_PATH);
    if (pathLen > 0)
    {
        modulePath.resize(pathLen);
        fileNameStr = wstring_to_string(std::filesystem::path(modulePath).filename().wstring());
        version_t v {};
        if (Util::GetFileVersion(modulePath, &v))
        {
            verStr = std::format("{}.{}.{}.{}", v.major, v.minor, v.patch, v.reserved);
            LOG_INFO("XeMFG unlock: targeting provider {} (version {}, base={:p})", fileNameStr, verStr, (void*) module);
        }
    }

    auto cfg = Config::Instance();
    // Always unlock provider capacity up to configured ceiling (default 5 = 6X) so runtime SetNumInterpolatedFrames
    // can switch freely across 2X..6X without ever needing unsafe mid-game VirtualProtect code rewrites.
    unsigned int targetCeiling =
        cfg ? static_cast<unsigned int>(std::clamp(cfg->XeMfgMaxFrames.value_or_default(), 1, int(kMaxSupportedFrames)))
            : kMaxSupportedFrames;
    const bool isDriverIgxess = (fileNameStr.find("igxess") != std::string::npos ||
                                 fileNameStr.find("IGXESS") != std::string::npos);
    bool wantPacing = (!isDriverIgxess) && (cfg ? cfg->XeMfgExtraPacing.value_or_default() : true);

    const size_t recStart = g_appliedRecords.size();
    Status modStatus {};
    bool result = ApplyToMemory(baseAddress, imageSize, targetCeiling, wantPacing, modStatus);
    if (result)
    {
        uint8_t* u1Ptr = (recStart < g_appliedRecords.size()) ? g_appliedRecords[recStart].address : nullptr;
        g_patchedModules.push_back({ module, u1Ptr });
        g_applied = true;
        g_status.ModuleFound = true;
        g_status.Applied = true;
        g_status.Patched = true;
        g_status.PatchFailed = false;
        g_status.PatchesApplied = modStatus.PatchesApplied;
        g_status.ConfiguredCeiling = modStatus.ConfiguredCeiling;
        if (!verStr.empty())
            g_status.ModuleVersion = verStr;
        if (modStatus.PacingInstalled)
        {
            g_status.PacingDetours = modStatus.PacingDetours;
            g_status.PacingInstalled = true;
            g_status.VerifiedPacing = true;
        }
        LOG_INFO("XeMFG unlock: successfully unlocked {} ({}) up to {}X (ceiling: {}, patches: {}/8)",
                 fileNameStr.empty() ? "provider" : fileNameStr, verStr, g_status.ConfiguredCeiling + 1,
                 g_status.ConfiguredCeiling, modStatus.PatchesApplied);
    }
    else
    {
        if (!g_status.Patched)
            g_status.PatchFailed = true;
        LOG_WARN("XeMFG unlock: patch application failed or signature mismatch on {} ({})", fileNameStr, verStr);
    }
}

void TryApply(HMODULE module)
{
    static thread_local bool s_inTryApply = false;
    if (s_inTryApply)
        return;

    struct ReentrancyGuard
    {
        bool& flag;
        ~ReentrancyGuard() { flag = false; }
    };
    s_inTryApply = true;
    ReentrancyGuard guard { s_inTryApply };

    std::scoped_lock lock(g_mutex);

    if (!AnyEnabledForSession())
    {
        LOG_DEBUG("XeMFG unlock: disabled in configuration");
        return;
    }

    if (module)
    {
        TryApplyOneModule(module);
        // Also patch Intel driver backend igxess_fg.dll if already loaded alongside libxess_fg.dll
        if (HMODULE ig = GetModuleHandleW(L"igxess_fg.dll"); ig != nullptr && ig != module)
            TryApplyOneModule(ig);
        return;
    }

    if (HMODULE lib = GetModuleHandleW(L"libxess_fg.dll"))
        TryApplyOneModule(lib);
    if (HMODULE ig = GetModuleHandleW(L"igxess_fg.dll"))
        TryApplyOneModule(ig);
}

void ResetPacingContext() {}

void Shutdown()
{
    std::scoped_lock lock(g_mutex);

    XeFGPacing::Uninstall();

    if (!g_appliedRecords.empty())
    {
        LOG_INFO("XeMfgLoader: Shutting down, rolling back all memory patches");
        TransactionalRollback(g_appliedRecords, g_status);
        g_appliedRecords.clear();
    }

    g_applied = false;
    g_status.Patched = false;
    g_status.Applied = false;
    g_status.PatchesApplied = 0;
    g_status.PacingDetours = 0;
    g_status.PacingInstalled = false;
    g_status.VerifiedPacing = false;
    g_status.LastFramesPresented = 0;
    g_status.LastFrameGenResult = 0;
    g_status.IsFrameGenEnabled = false;
    g_status.HasPresentTelemetry = false;
}

void RecordPresentStatus(unsigned int framesPresented, int frameGenResult, bool isFrameGenEnabled)
{
    std::scoped_lock lock(g_mutex);
    g_status.LastFramesPresented = framesPresented;
    g_status.LastFrameGenResult = frameGenResult;
    g_status.IsFrameGenEnabled = isFrameGenEnabled;
    g_status.HasPresentTelemetry = true;
}

} // namespace XeMfgLoader
