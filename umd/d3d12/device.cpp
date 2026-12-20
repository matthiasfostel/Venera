// SPDX-License-Identifier: MIT
#include "device.h"
#include "ddi_slots.h"
#include "device_core.h"
#include "log.h"
#include "objects.h"
#include "stubs.h"


#include <cstddef>
#include <cstring>
#include <new>

namespace venera::umd {

namespace {

// The DDI builds we negotiate (GetSupportedVersions) and the table versions that belong to them: 0092 for the
// Windows 11 runtime, 0076 (R7 build 6) for Windows 10's, the newest that runtime knows.
constexpr UINT kBuildVersion = D3D12DDI_BUILD_VERSION_0092;
constexpr UINT kBuildVersion0076 = D3D12DDI_BUILD_VERSION_0076;

// DDI 0076's tables are prefixes of the ones we fill: 0075's device table lacks 0080's ImplicitShaderCacheControl
// at the end and takes an older resource description in three slots; 0074's command list table lacks Barrier and
// OmSetAlphaBlendFactor at the end. So they are filled as the newer table and cut short.
using DeviceCore = D3D12DDI_DEVICE_FUNCS_CORE_0088;
using DeviceCore0075 = D3D12DDI_DEVICE_FUNCS_CORE_0075;
using CommandList = D3D12DDI_COMMAND_LIST_FUNCS_3D_0092;
using CommandList0074 = D3D12DDI_COMMAND_LIST_FUNCS_3D_0074;
static_assert(sizeof(DeviceCore0075) == offsetof(DeviceCore, pfnImplicitShaderCacheControl));
static_assert(offsetof(DeviceCore0075, pfnCalcPrivateHeapAndResourceSizes) ==
              offsetof(DeviceCore, pfnCalcPrivateHeapAndResourceSizes));
static_assert(offsetof(DeviceCore0075, pfnCreateHeapAndResource) == offsetof(DeviceCore, pfnCreateHeapAndResource));
static_assert(offsetof(DeviceCore0075, pfnCheckResourceAllocationInfo) ==
              offsetof(DeviceCore, pfnCheckResourceAllocationInfo));
static_assert(sizeof(CommandList0074) == offsetof(CommandList, pfnBarrier));

void fill_device_core_table(DeviceCore& t)
{
    VENERA_FILL_STUBS(t, "device", VENERA_SLOTS_DEVICE_CORE_0088);
    fill_device_core(t);
    fill_present_ddi(t);
}

void fill_command_list_table(CommandList& t)
{
    VENERA_FILL_STUBS(t, "cmdlist", VENERA_SLOTS_COMMAND_LIST_3D_0092);
    fill_command_list_ddi(t);
    fill_query_list_ddi(t);
    fill_indirect_list_ddi(t);
    fill_present_list_ddi(t);
}

void record_command_list_table(UINT index, D3D12DDI_HRTTABLE rt_table, CommandListTables& tables)
{
    if (index < CommandListTables::kMax) {
        tables.rt[index] = rt_table;
        if (index >= tables.count)
            tables.count = index + 1;
    } else {
        VENERA_WARN("FillDDITable: command list table %u beyond the %u we keep", index, CommandListTables::kMax);
    }
}

template <class Table>
HRESULT check_table_size(D3D12DDI_TABLE_TYPE type, SIZE_T size)
{
    if (size == sizeof(Table))
        return S_OK;
    VENERA_WARN("FillDDITable type=%d: size %llu, expected %llu", static_cast<int>(type),
                static_cast<unsigned long long>(size), static_cast<unsigned long long>(sizeof(Table)));
    return E_INVALIDARG;
}

// --- Extended features: we offer none (no render-pass DDI, shader-cache callbacks, video, ...). -----------------

HRESULT APIENTRY get_supported_extended_features(D3D12DDI_HDEVICE, UINT32* count, D3D12DDI_FEATURE_0020*)
{
    if (!count)
        return E_INVALIDARG;
    *count = 0;
    return S_OK;
}

HRESULT APIENTRY get_supported_extended_feature_versions(D3D12DDI_HDEVICE, D3D12DDI_FEATURE_0020 feature,
                                                         UINT32* count, UINT32*)
{
    VENERA_WARN("GetSupportedExtendedFeatureVersions(%d): feature not offered", static_cast<int>(feature));
    if (count)
        *count = 0;
    return E_INVALIDARG;
}

HRESULT APIENTRY enable_extended_feature(D3D12DDI_HDEVICE, D3D12DDI_FEATURE_0020 feature, UINT32 version)
{
    VENERA_WARN("EnableExtendedFeature(%d, %u): feature not offered", static_cast<int>(feature), version);
    return E_INVALIDARG;
}

HRESULT APIENTRY set_extended_feature_callbacks(D3D12DDI_HDEVICE, D3D12DDI_TABLE_TYPE table, const void*, SIZE_T size)
{
    VENERA_TRACE("SetExtendedFeatureCallbacks table=%d size=%llu (ignored)", static_cast<int>(table),
                 static_cast<unsigned long long>(size));
    return S_OK;
}

} // namespace

SIZE_T device_private_size() { return sizeof(Device); }

HRESULT create_device(const D3D12DDIARG_CREATEDEVICE_0003& args, const CommandListTables& tables,
                      const viogpu::AdapterInfo& info, std::shared_ptr<Engine> engine)
{
    const UINT build = args.Version >> 16;
    // The runtime picks one of the versions GetSupportedVersions offered, so the build alone tells them apart.
    if (build != kBuildVersion && build != kBuildVersion0076) {
        VENERA_WARN("CreateDevice: runtime picked interface 0x%x build %u, we only fill tables for builds %u and %u",
                    args.Interface, build, kBuildVersion, kBuildVersion0076);
        return E_INVALIDARG;
    }
    auto* d = new (args.hDrvDevice.pDrvPrivate) Device;
    d->rt_device = args.hRTDevice;
    d->command_list_tables = &tables;
    d->kt_callbacks = args.pKTCallbacks;
    d->um_callbacks = args.p12UMCallbacks_0062;
    d->allocation_alias = info.Flags.supports_allocation_alias;
    d->adapter_luid = info.AdapterLuid;
    d->engine = std::move(engine);
    d->d3d = d->engine->device.get();
    d->d3d2 = d->engine->device.as<ID3D12Device2>();
    d->d3d4 = d->engine->device.as<ID3D12Device4>();
    d->d3d8 = d->engine->device.as<ID3D12Device8>();
    // GetTimestampFrequency comes from the KMD, which reports the performance counter's; resolved timestamps are
    // the Vulkan device's ticks (not rescaled yet).
    VENERA_TRACE("CreateDevice: ok on %s (flags 0x%x)", d->engine->name.c_str(), static_cast<unsigned>(args.Flags));
    return S_OK;
}

void destroy_device(D3D12DDI_HDEVICE h)
{
    if (Device* d = Device::from(h))
        d->~Device();
}

HRESULT fill_ddi_table(D3D12DDI_TABLE_TYPE type, void* table, SIZE_T size, UINT index, D3D12DDI_HRTTABLE rt_table,
                       CommandListTables& tables)
{
    HRESULT hr = E_NOTIMPL;
    switch (type) {
    case D3D12DDI_TABLE_TYPE_DEVICE_CORE: {
        if (size == sizeof(DeviceCore0075)) {
            DeviceCore full{};
            fill_device_core_table(full);
            auto& t = *static_cast<DeviceCore0075*>(table);
            std::memcpy(&t, &full, sizeof(t));
            fill_resource_ddi_0075(t);
            hr = S_OK;
            break;
        }
        if (FAILED(hr = check_table_size<DeviceCore>(type, size)))
            break;
        fill_device_core_table(*static_cast<DeviceCore*>(table));
        break;
    }
    case D3D12DDI_TABLE_TYPE_COMMAND_LIST_3D: {
        if (size == sizeof(CommandList0074)) {
            CommandList full{};
            fill_command_list_table(full);
            std::memcpy(table, &full, sizeof(CommandList0074));
            hr = S_OK;
        } else if (FAILED(hr = check_table_size<CommandList>(type, size))) {
            break;
        } else {
            fill_command_list_table(*static_cast<CommandList*>(table));
        }
        record_command_list_table(index, rt_table, tables);
        break;
    }
    case D3D12DDI_TABLE_TYPE_COMMAND_QUEUE_3D: {
        using T = D3D12DDI_COMMAND_QUEUE_FUNCS_CORE_0001;
        if (FAILED(hr = check_table_size<T>(type, size)))
            break;
        auto& t = *static_cast<T*>(table);
        VENERA_FILL_STUBS(t, "queue", VENERA_SLOTS_COMMAND_QUEUE_CORE_0001);
        fill_command_queue_ddi(t);
        fill_resource_queue_ddi(t);
        break;
    }
    case D3D12DDI_TABLE_TYPE_DXGI: {
        using T = DXGI1_4_DDI_BASE_FUNCTIONS;
        if (FAILED(hr = check_table_size<T>(type, size)))
            break;
        auto& t = *static_cast<T*>(table);
        VENERA_FILL_STUBS(t, "dxgi", VENERA_SLOTS_DXGI_1_4);
        fill_dxgi_ddi(t);
        break;
    }
    case D3D12DDI_TABLE_TYPE_0020_EXTENDED_FEATURES: {
        using T = D3D12DDI_EXTENDED_FEATURES_FUNCS_0021;
        if (FAILED(hr = check_table_size<T>(type, size)))
            break;
        auto& t = *static_cast<T*>(table);
        VENERA_FILL_STUBS(t, "extended", VENERA_SLOTS_EXTENDED_FEATURES_0021);
        t.pfnGetSupportedExtendedFeatures = get_supported_extended_features;
        t.pfnGetSupportedExtendedFeatureVersions = get_supported_extended_feature_versions;
        t.pfnEnableExtendedFeature = enable_extended_feature;
        t.pfnSetExtendedFeatureCallbacks = set_extended_feature_callbacks;
        break;
    }
    default:
        break;
    }
    VENERA_TRACE("FillDDITable type=%d size=%llu index=%u rt_table=%p -> 0x%08lx", static_cast<int>(type),
                 static_cast<unsigned long long>(size), index, rt_table.handle, hr);
    return hr;
}

} // namespace venera::umd
